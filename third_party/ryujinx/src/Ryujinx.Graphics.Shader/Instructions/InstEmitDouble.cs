using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    // Double add, multiply and fused multiply-add on hosts without FP64 (Adreno, Metal), for both architectures: the two binary64 words go through 32-bit integer
    // operations, so the result is the exact one in every rounding mode, with subnormals. A single fused multiply-add serves all three.
    static partial class InstEmit
    {
        // The exponent of a zero operand: far below every real one, so the other operand sets the unit of the sum
        private const int DoubleZeroExponent = -0x4000;

        private static (Operand Low, Operand High) DoubleModifiers(EmitterContext context, (Operand Low, Operand High) v, bool abs, bool neg)
        {
            Operand high = abs ? context.BitwiseAnd(v.High, Const(int.MaxValue)) : v.High;

            return (v.Low, neg ? context.BitwiseExclusiveOr(high, Const(int.MinValue)) : high);
        }

        // The words GetSrcReg, GetSrcCbuf and GetSrcImm packed into a double
        private static (Operand Low, Operand High) DoubleWords(EmitterContext context, Operand packed, bool abs, bool neg)
        {
            Operation pack = (Operation)packed.AsgOp;

            return DoubleModifiers(context, (pack.GetSource(0), pack.GetSource(1)), abs, neg);
        }

        private static void SetDoubleWords(EmitterContext context, (Operand Low, Operand High) res, int rd, bool writeCC)
        {
            context.Copy(GetDest(rd), res.Low);
            context.Copy(GetDest2(rd), res.High);

            if (writeCC)
            {
                Operand magnitude = context.BitwiseAnd(res.High, Const(int.MaxValue));
                Operand zero = context.ICompareEqual(context.BitwiseOr(magnitude, res.Low), Const(0));
                Operand nan = context.ICompareGreater(magnitude, Const(0x7ff00000));
                context.Copy(GetZF(), context.BitwiseOr(zero, nan));
                context.Copy(GetNF(), context.BitwiseOr(context.BitwiseAnd(context.ICompareLess(res.High, Const(0)), context.BitwiseNot(zero)), nan));
            }
        }

        // The Ampere conversions with a 64-bit side (F2F 0x110, F2I 0x111, I2F 0x112, FRND 0x113), in every operand form: a float source goes through its exact double.
        // Sizes: source at 84..86, result at 75..77; signed at 72 (F2I) or 74 (I2F); rounding at 78..80; flush a 32-bit source's subnormals at 80; NaN to zero at 77 (F2I);
        // the part of a narrow source at 60..62
        private static void AConvertWide(EmitterContext context, AmpereOp x, string refusal)
        {
            int op = x.Opcode & 0x1ff;
            int from = x.Bits(84, 86);
            int to = x.Bits(75, 77);
            bool fromInteger = op == 0x112;
            bool narrow = from < 2;
            bool flush = x.Bit(80);

            static bool Pair(int index, int zero) => index == zero || ((index & 1) == 0 && index + 1 < zero);

            bool operand = x.Form switch
            {
                1 => x.Bits(40, 60) == 0 && (from < 3 || Pair(x.Rb, RegisterConsts.RegisterZeroIndex)),
                4 => !narrow && !(fromInteger && from == 3),
                5 => x.Bits(32, 38) == 0 && (from < 3 || x.Bits(38, 41) == 0) && x.Bits(59, 60) == 0,
                6 => x.Bits(38, 60) == 0 && (from < 3 || Pair(x.Bits(32, 38), RegisterConsts.UniformZeroIndex)),
                _ => false,
            };
            int used = op switch { 0x111 => 1 | 1 << 5, 0x112 => 1 << 2, _ => 0 };   // of 72..78, the sizes aside
            bool sizes = op switch
            {
                0x110 => from is 1 or 2 && to == 3 || from == 3 && to == 2,
                0x111 => from > 0 && (from == 3 || to == 3),
                0x112 => to == 3 || (from == 3 && to == 2),
                _ => from == 3 && to == 3,
            };

            if (!operand || !sizes || x.Ra != 0 || x.Bit(91) != (x.Form == 6) || (!narrow && x.Form != 4 && x.Bits(60, 62) != 0) ||
                (fromInteger && x.Form != 4 && x.Bits(62, 64) != 0) || (flush && (from != 2 || fromInteger)) || (to == 3 && !Pair(x.Rd, RegisterConsts.RegisterZeroIndex)) ||
                x.Bits(64, 72) != 0 || (x.Bits(72, 78) & ~(used | 3 << 3)) != 0 || x.Bits(81, 84) != 0 || x.Bits(86, 91) != 0 || x.Bits(92, 105) != 0)
            {
                throw AFail(context, refusal);
            }

            int rounding = x.Bits(78, 80);
            ASrc s = AOne(context, x, neg: !fromInteger, abs: !fromInteger);
            Operand low = AGet(context, s);
            Operand high;
            int part = narrow ? x.Bits(60, 62) : 0;

            if (fromInteger)
            {
                bool signed = x.Bit(74);

                if (narrow)
                {
                    Operand offset = Const(from == 0 ? part * 8 : (part & 1) * 16);
                    low = signed ? context.BitfieldExtractS32(low, offset, Const(8 << from)) : context.BitfieldExtractU32(low, offset, Const(8 << from));
                }

                high = from == 3 ? AGetHigh(context, s) : signed ? context.ShiftRightS32(low, Const(31)) : Const(0);
                (Operand Low, Operand High) res = ConvertIntegerPair(context, low, high, signed, to == 2, rounding);

                if (to == 2)
                {
                    ASet(context, x, res.Low);
                }
                else
                {
                    SetDoubleWords(context, res, x.Rd, writeCC: false);
                }

                return;
            }

            if (from == 3)
            {
                (low, high) = DoubleModifiers(context, s.Kind == AKind.Imm ? (Const(0), low) : (low, AGetHigh(context, s)), s.Abs, s.Neg);
            }
            else
            {
                low = from == 2 ? low : (part & 1) != 0 ? context.UnpackHalf2x16High(low) : context.UnpackHalf2x16Low(low);

                if (flush)
                {
                    Operand tiny = context.ICompareLess(context.BitwiseAnd(low, Const(int.MaxValue)), Const(0x00800000));
                    low = context.ConditionalSelect(tiny, context.BitwiseAnd(low, Const(int.MinValue)), low);
                }

                (low, high) = HelperFunctionManager.WidenFloat32(context, low, s.Abs, s.Neg);
            }

            // Rd may be the source: read it before the first write
            low = context.Copy(low);
            high = context.Copy(high);

            switch (op)
            {
                case 0x110 when to == 3:
                    SetDoubleWords(context, (low, high), x.Rd, writeCC: false);
                    break;

                case 0x110:
                    AF2fNarrow(context, x, low, high, context.BitwiseAnd(high, Const(int.MinValue)));
                    break;

                case 0x113:
                    AFrndDouble(context, x, low, high);
                    break;

                default:
                    AF2iFromDouble(context, x, low, high);
                    ALimitInteger(context, x, DoubleIsNan(context, low, high), to);
                    break;
            }
        }

        // F2I to 8 or 16 bits: the 32-bit integer saturated to the smaller range. NaN gives 0 with .NTZ
        private static void ALimitInteger(EmitterContext context, AmpereOp x, Operand nan, int size)
        {
            if (x.Rd == RegisterConsts.RegisterZeroIndex)
            {
                return;
            }

            Operand rd = GetDest(x.Rd);

            if (size < 2)
            {
                int bits = 8 << size;
                context.Copy(rd, x.Bit(72)
                    ? context.IClampS32(rd, Const(-1 << (bits - 1)), Const((1 << (bits - 1)) - 1))
                    : context.ConditionalSelect(nan, Const(0), context.IMinimumU32(rd, Const((1 << bits) - 1))));
            }

            if (x.Bit(77))
            {
                context.Copy(rd, context.ConditionalSelect(nan, Const(0), rd));

                if (size == 3)
                {
                    context.Copy(GetDest2(x.Rd), context.ConditionalSelect(nan, Const(0), GetDest2(x.Rd)));
                }
            }
        }

        private static Operand DoubleIsNan(EmitterContext context, Operand low, Operand high)
        {
            Operand magnitude = context.BitwiseAnd(high, Const(int.MaxValue));
            Operand infinity = Const(0x7ff00000);

            return context.BitwiseOr(context.ICompareGreaterUnsigned(magnitude, infinity),
                context.BitwiseAnd(context.ICompareEqual(magnitude, infinity), context.ICompareNotEqual(low, Const(0))));
        }

        private static (Operand Low, Operand High) AddDouble(EmitterContext context, (Operand, Operand) a, (Operand, Operand) b, RoundMode mode)
        {
            return MultiplyAddDouble(context, a, (Const(0), Const(0x3ff00000)), b, mode);
        }

        private static (Operand Low, Operand High) MultiplyDouble(EmitterContext context, (Operand Low, Operand High) a, (Operand Low, Operand High) b, RoundMode mode)
        {
            // Adding a zero of the product's sign keeps the sign of a zero product
            Operand sign = context.BitwiseAnd(context.BitwiseExclusiveOr(a.High, b.High), Const(int.MinValue));

            return MultiplyAddDouble(context, a, b, (Const(0), sign), mode);
        }

        // a * b + c rounded once. NaN results are 0x7ff8000000000000.
        private static (Operand Low, Operand High) MultiplyAddDouble(
            EmitterContext context,
            (Operand Low, Operand High) a,
            (Operand Low, Operand High) b,
            (Operand Low, Operand High) c,
            RoundMode mode)
        {
            Operand Or(Operand x, Operand y) => context.BitwiseOr(x, y);
            Operand And(Operand x, Operand y) => context.BitwiseAnd(x, y);
            Operand Shl(Operand x, int n) => context.ShiftLeft(x, Const(n));
            Operand Shr(Operand x, int n) => context.ShiftRightU32(x, Const(n));
            Operand Select(Operand condition, Operand x, Operand y) => context.ConditionalSelect(condition, x, y);
            Operand IsZero(Operand x) => context.ICompareEqual(x, Const(0));
            Operand Bit(Operand condition) => Select(condition, Const(1), Const(0));
            Operand NonZero(Operand x) => Bit(context.ICompareNotEqual(x, Const(0)));

            Operand Add(Operand x, Operand y, ref Operand carry)
            {
                Operand sum = context.IAdd(x, y);
                Operand first = Bit(context.ICompareLessUnsigned(sum, x));
                Operand res = context.IAdd(sum, carry);
                carry = Or(first, Bit(context.ICompareLessUnsigned(res, sum)));
                return res;
            }

            // The significand with its leading bit at 62 of the pair (0 for a zero), and its biased exponent, which goes below 1 for a subnormal
            (Operand Low, Operand High, Operand Exponent, Operand Zero, Operand Infinite, Operand Nan) Unpack((Operand Low, Operand High) v)
            {
                Operand field = context.BitfieldExtractU32(v.High, Const(20), Const(11));
                Operand fraction = And(v.High, Const(0xfffff));
                Operand special = context.ICompareEqual(field, Const(0x7ff));
                Operand empty = IsZero(Or(fraction, v.Low));

                Operand high = Or(fraction, Select(IsZero(field), Const(0), Const(0x100000)));
                Operand skip = IsZero(high);
                high = Select(skip, v.Low, high);
                Operand low = Select(skip, Const(0), v.Low);
                Operand shift = And(context.ISubtract(Const(31), context.FindMSBU32(high)), Const(31));
                high = Or(context.ShiftLeft(high, shift), context.ShiftRightU32(Shr(low, 1), context.ISubtract(Const(31), shift)));
                low = context.ShiftLeft(low, shift);

                Operand zero = And(empty, IsZero(field));
                Operand moved = context.IAdd(context.ISubtract(shift, Const(11)), Select(skip, Const(32), Const(0)));
                Operand exponent = Select(zero, Const(DoubleZeroExponent), context.ISubtract(context.IMaximumS32(field, Const(1)), moved));

                return (Or(Shr(low, 1), Shl(high, 31)), Shr(high, 1), exponent, zero, And(special, empty), And(special, context.BitwiseNot(empty)));
            }

            // Four words, the lowest first, moved right by 0..127; what falls off the end is kept in bit 0
            Operand[] ShiftRightSticky(Operand[] w, Operand n)
            {
                Operand by64 = context.ICompareNotEqual(And(n, Const(64)), Const(0));
                Operand by32 = context.ICompareNotEqual(And(n, Const(32)), Const(0));
                Operand s = And(n, Const(31));
                Operand up = context.ISubtract(Const(31), s);
                Operand lost = Select(by64, Or(w[0], w[1]), Const(0));

                w = [Select(by64, w[2], w[0]), Select(by64, w[3], w[1]), Select(by64, Const(0), w[2]), Select(by64, Const(0), w[3])];
                lost = Or(lost, Select(by32, w[0], Const(0)));
                w = [Select(by32, w[1], w[0]), Select(by32, w[2], w[1]), Select(by32, w[3], w[2]), Select(by32, Const(0), w[3])];

                Operand From(Operand upper) => Shl(context.ShiftLeft(upper, up), 1);
                lost = Or(lost, From(w[0]));

                Operand[] moved = new Operand[4];

                for (int i = 0; i < 4; i++)
                {
                    Operand part = context.ShiftRightU32(w[i], s);
                    moved[i] = i == 3 ? part : Or(part, From(w[i + 1]));
                }

                moved[0] = Or(moved[0], NonZero(lost));
                return moved;
            }

            var ua = Unpack(a);
            var ub = Unpack(b);
            var uc = Unpack(c);
            Operand signBit = Const(int.MinValue);
            Operand signP = And(context.BitwiseExclusiveOr(a.High, b.High), signBit);
            Operand signC = And(c.High, signBit);
            Operand differ = context.ICompareNotEqual(signP, signC);
            Operand zeroP = Or(ua.Zero, ub.Zero);

            // The product of the significands, leading bit at 124 or 125 of four words; c's leading bit at 124. The units are 2^(exponent - 1023)
            Operand[] p = new Operand[4];
            {
                Operand crossLow = context.IMultiply(ua.Low, ub.High), crossHigh = context.MultiplyHighU32(ua.Low, ub.High);
                Operand otherLow = context.IMultiply(ua.High, ub.Low), otherHigh = context.MultiplyHighU32(ua.High, ub.Low);
                Operand carry = Const(0), carry2 = Const(0);

                p[0] = context.IMultiply(ua.Low, ub.Low);
                p[1] = Add(context.MultiplyHighU32(ua.Low, ub.Low), crossLow, ref carry);
                p[2] = Add(context.IMultiply(ua.High, ub.High), crossHigh, ref carry);
                p[3] = context.IAdd(context.MultiplyHighU32(ua.High, ub.High), carry);
                p[1] = Add(p[1], otherLow, ref carry2);
                p[2] = Add(p[2], otherHigh, ref carry2);
                p[3] = context.IAdd(p[3], carry2);
            }

            Operand[] q = [Const(0), Shl(uc.Low, 30), Or(Shr(uc.Low, 2), Shl(uc.High, 30)), Shr(uc.High, 2)];

            Operand unitP = Select(zeroP, Const(2 * DoubleZeroExponent), context.IAdd(context.IAdd(ua.Exponent, ub.Exponent), Const(-1023 - 124)));
            Operand unitC = context.IAdd(uc.Exponent, Const(-124));
            Operand unit = context.IMaximumS32(unitP, unitC);
            p = ShiftRightSticky(p, context.IMinimumS32(context.ISubtract(unit, unitP), Const(127)));
            q = ShiftRightSticky(q, context.IMinimumS32(context.ISubtract(unit, unitC), Const(127)));

            // p + q, or p - q; a negative difference is negated
            Operand flip = Select(differ, Const(-1), Const(0));
            Operand carrySum = And(flip, Const(1));
            Operand[] m = new Operand[4];

            for (int i = 0; i < 4; i++)
            {
                m[i] = Add(p[i], context.BitwiseExclusiveOr(q[i], flip), ref carrySum);
            }

            Operand negative = context.ShiftRightS32(m[3], Const(31));
            Operand carryNegate = And(negative, Const(1));

            for (int i = 0; i < 4; i++)
            {
                m[i] = Add(context.BitwiseExclusiveOr(m[i], negative), Const(0), ref carryNegate);
            }

            Operand sign = context.BitwiseExclusiveOr(signP, And(negative, signBit));
            Operand isZero = IsZero(Or(Or(m[0], m[1]), Or(m[2], m[3])));

            // The leading bit up to 127
            Operand skip64 = IsZero(Or(m[2], m[3]));
            m = [Select(skip64, Const(0), m[0]), Select(skip64, Const(0), m[1]), Select(skip64, m[0], m[2]), Select(skip64, m[1], m[3])];
            Operand skip32 = IsZero(m[3]);
            m = [Select(skip32, Const(0), m[0]), Select(skip32, m[0], m[1]), Select(skip32, m[1], m[2]), Select(skip32, m[2], m[3])];
            Operand left = And(context.ISubtract(Const(31), context.FindMSBU32(m[3])), Const(31));
            Operand right = context.ISubtract(Const(31), left);
            Operand Into(int i) => Or(context.ShiftLeft(m[i], left), Shr(context.ShiftRightU32(m[i - 1], right), 1));
            m = [context.ShiftLeft(m[0], left), Into(1), Into(2), Into(3)];

            Operand leading = context.ISubtract(context.ISubtract(Const(127), left), context.IAdd(Select(skip64, Const(64), Const(0)), Select(skip32, Const(32), Const(0))));
            Operand exponent = context.IAdd(unit, leading);

            // Below the normal range the significand moves down before it is rounded
            Operand biased = context.IMaximumS32(exponent, Const(1));
            m = ShiftRightSticky(m, context.IMinimumS32(context.ISubtract(biased, exponent), Const(127)));

            Operand resLow = Or(Shr(m[2], 11), Shl(m[3], 21));
            Operand resHigh = Shr(m[3], 11);
            Operand remainder = Or(Or(Shl(m[2], 21), Shr(m[1], 11)), NonZero(Or(Shl(m[1], 21), m[0])));
            Operand isNegative = context.ICompareNotEqual(sign, Const(0));
            Operand inexact = context.ICompareNotEqual(remainder, Const(0));
            Operand roundUp = mode switch
            {
                RoundMode.Rn => context.ICompareGreaterUnsigned(remainder, context.ISubtract(signBit, And(resLow, Const(1)))),
                RoundMode.Rm => And(inexact, isNegative),
                RoundMode.Rp => And(inexact, context.BitwiseNot(isNegative)),
                _ => null,
            };

            // The leading bit of a normal significand adds one to the exponent field
            resHigh = context.IAdd(resHigh, Shl(context.IAdd(biased, Const(-1)), 20));

            if (roundUp != null)
            {
                Operand carry = Bit(roundUp);
                resLow = Add(resLow, Const(0), ref carry);
                resHigh = context.IAdd(resHigh, carry);
            }

            Operand infinity = Const(0x7ff00000);
            Operand toInfinity = mode switch
            {
                RoundMode.Rn => Const(IrConsts.True),
                RoundMode.Rm => isNegative,
                RoundMode.Rp => context.BitwiseNot(isNegative),
                _ => Const(IrConsts.False),
            };
            Operand overflow = context.ICompareGreater(biased, Const(2046));
            resLow = Select(overflow, Select(toInfinity, Const(0), Const(-1)), resLow);
            resHigh = Select(overflow, Select(toInfinity, infinity, Const(0x7fefffff)), resHigh);

            // An exact zero from opposite signs is negative only when rounding down
            sign = Select(isZero, Select(differ, Const(mode == RoundMode.Rm ? int.MinValue : 0), signP), sign);
            resLow = Select(isZero, Const(0), resLow);
            resHigh = Or(Select(isZero, Const(0), resHigh), sign);

            Operand infiniteP = Or(ua.Infinite, ub.Infinite);
            Operand infinite = Or(infiniteP, uc.Infinite);
            resLow = Select(infinite, Const(0), resLow);
            resHigh = Select(infinite, Or(infinity, Select(infiniteP, signP, signC)), resHigh);

            Operand nan = Or(Or(ua.Nan, ub.Nan), uc.Nan);
            nan = Or(nan, And(infiniteP, Or(zeroP, And(uc.Infinite, differ))));

            return (Select(nan, Const(0), resLow), Select(nan, Const(0x7ff80000), resHigh));
        }
    }
}
