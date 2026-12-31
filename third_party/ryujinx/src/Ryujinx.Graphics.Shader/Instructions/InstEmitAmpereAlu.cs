using System;
using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    delegate void AmpereAluRegistrar(int op9, InstName name, InstEmitter emitter, bool uniform = false, bool writesRd = true);
    delegate void AmpereRegistrar(int opcode, InstName name, InstEmitter emitter, InstProps props, bool uniform = false, bool writesRd = true);

    // Ampere ALU, conversion, move and predicate instructions. Field positions: Mesa NAK sm70_encode.rs. The uniform-datapath forms (UIADD3, ULOP3, ...)
    // share the vector forms' code with uniform registers and predicates.
    static partial class InstEmit
    {
        public static void RegisterAmpereAlu(AmpereAluRegistrar alu, AmpereRegistrar x)
        {
            const InstProps N = InstProps.None;

            alu(0x021, InstName.Fadd, AFadd);
            alu(0x020, InstName.Fmul, AFmul);
            alu(0x023, InstName.Ffma, AFfma);
            alu(0x009, InstName.Fmnmx, AFmnmx);
            alu(0x00a, InstName.Fset, AFset);
            alu(0x00b, InstName.Fsetp, AFsetp, writesRd: false);
            alu(0x02a, InstName.Dsetp, ADsetp, writesRd: false);
            alu(0x028, InstName.Dmul, ADmul);
            alu(0x029, InstName.Dadd, ADadd);
            alu(0x02b, InstName.Dfma, ADfma);
            alu(0x008, InstName.Sel, AFsel);
            alu(0x108, InstName.Mufu, AMufu);
            alu(0x105, InstName.F2i, AF2i);
            alu(0x106, InstName.I2f, AI2f);
            alu(0x111, InstName.F2i, AF2i64);
            alu(0x112, InstName.I2f, AI2f64);
            alu(0x045, InstName.I2f, AI2fp);
            alu(0x043, InstName.F2i, AF2ip);
            alu(0x107, InstName.F2f, AFrnd);
            alu(0x113, InstName.F2f, AFrnd64);
            alu(0x104, InstName.F2f, AF2f);
            alu(0x110, InstName.F2f, AF2f64);
            alu(0x0ba, InstName.F2f, AF2fp, uniform: true);
            alu(0x03e, InstName.F2f, AF2fp);
            alu(0x030, InstName.Hadd2, AHadd2);
            alu(0x032, InstName.Hmul2, AHmul2);
            alu(0x031, InstName.Hfma2, AHfma2);
            alu(0x035, InstName.Hfma2, AHfma2);   // HFMA2.MMA: another unit, the same results (recorded on a Jetson Orin)
            alu(0x002, InstName.Mov, AMov);
            alu(0x007, InstName.Sel, ASel);
            alu(0x087, InstName.Sel, ASel, uniform: true);
            alu(0x00c, InstName.Isetp, AIsetp, writesRd: false);
            alu(0x08c, InstName.Isetp, AIsetp, uniform: true, writesRd: false);
            alu(0x010, InstName.Iadd3, AIadd3);
            alu(0x090, InstName.Iadd3, AIadd3, uniform: true);
            alu(0x024, InstName.Imad, AImad);
            alu(0x0a4, InstName.Imad, AImad, uniform: true);
            alu(0x025, InstName.Imad, AImadWide);
            x(0x215, InstName.Vabsdiff4, AVabsdiff4, N);
            x(0x226, InstName.Idp, AIdp, N);
            x(AmpereOpcodes.IdpC, InstName.Idp, AIdp, N);
            x(0xc26, InstName.Idp, AIdp, N);
            x(0x826, InstName.Idp, AIdp, N);
            alu(0x027, InstName.Imad, AImadHi);
            alu(0x0a5, InstName.Imad, AImadWide, uniform: true);
            alu(0x012, InstName.Lop3, ALop3);
            alu(0x092, InstName.Lop3, ALop3, uniform: true);
            alu(0x019, InstName.Shf, AShf);
            alu(0x099, InstName.Shf, AShf, uniform: true);
            alu(0x011, InstName.Lea, ALea);
            alu(0x091, InstName.Lea, ALea, uniform: true);
            alu(0x017, InstName.Imnmx, AImnmx);
            alu(0x085, InstName.Imnmx, AImnmx, uniform: true);
            alu(0x038, InstName.I2i, AI2i);
            alu(0x014, InstName.Vabsdiff, AVabsdiff);
            x(0x21f, InstName.Psetp, APlop3Sign, N, writesRd: false);
            alu(0x013, InstName.I2i, AIabs);
            alu(0x016, InstName.Prmt, APrmt);
            alu(0x096, InstName.Prmt, APrmt, uniform: true);
            alu(0x109, InstName.Popc, APopc);
            alu(0x0bf, InstName.Popc, APopc, uniform: true);
            alu(0x100, InstName.Flo, AFlo);
            alu(0x0bd, InstName.Flo, AFlo, uniform: true);
            alu(0x101, InstName.Flo, ABrev);
            alu(0x0be, InstName.Flo, ABrev, uniform: true);
            alu(0x01a, InstName.Bfe, ASgxt);
            alu(0x09a, InstName.Bfe, ASgxt, uniform: true);
            alu(0x01b, InstName.Bfe, ABmsk);
            alu(0x09b, InstName.Bfe, ABmsk, uniform: true);

            x(0x882, InstName.Mov, AUMov, N, uniform: true);
            x(0x883, InstName.P2r, AUp2ur, N, uniform: true);
            x(0xc82, InstName.Mov, AUMov, N, uniform: true);
            x(0x805, InstName.Cs2r, ACs2r, N);
            x(0x919, InstName.S2r, AS2r, N);
            x(0x925, InstName.Pixld, APixelCovered, N);
            x(0x9c3, InstName.S2r, AS2r, N, uniform: true);
            x(0x3c2, InstName.Mov, AR2ur, N);
            x(0xab9, InstName.Ldc, AUldc, N, uniform: true);
            x(0xabb, InstName.Ldc, AUldc, N, uniform: true);
            x(AmpereOpcodes.Ldc, InstName.Ldc, ALdc, N);
            x(0x582, InstName.Ldc, ALdcBindless, N);
            x(0x822, InstName.Fswzadd, AFswzadd, N);
            x(0x804, InstName.R2p, AR2p, N, writesRd: false);
            x(0x204, InstName.R2p, AR2p, N, writesRd: false);
            x(0x803, InstName.P2r, AP2r, N);
            x(0x203, InstName.P2r, AP2r, N);
            x(0x81c, InstName.Psetp, APlop3, N, writesRd: false);
            x(0x89c, InstName.Psetp, APlop3, N, uniform: true, writesRd: false);
            x(0x80d, InstName.Isetp, AGuardCull, N, writesRd: false);
            x(0x806, InstName.Vote, AVote, N);
            x(0x886, InstName.Vote, AVote, N);
            x(0x389, InstName.Shfl, AShfl, N);
            x(0x589, InstName.Shfl, AShfl, N);
            x(0x989, InstName.Shfl, AShfl, N);
            x(0xf89, InstName.Shfl, AShfl, N);
        }

        private static bool AUniform(EmitterContext context) => AmpereTable.HasUniformGuard(new AmpereOp(context.CurrOp).Opcode);

        // ---- float ----

        public static void AFadd(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            Operand res = context.FPAdd(AFloat(context, a), AFloat(context, b));

            ASet(context, x, context.FPSaturate(res, x.Bit(77)));
        }

        public static void AFmul(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            Operand fa = AFloat(context, a), fb = AFloat(context, b);
            Operand res = EmitFmz(context, x.Bit(76), fa, fb, context.FPMultiply(fa, fb), ConstF(0));

            // Bits 84..86: the product times 2^(v - 4) (4: no scale)
            int scale = x.Bits(84, 87);

            if (scale == 0)
            {
                throw AFail(context, "FMUL scale 0");
            }

            if (scale != 4)
            {
                res = context.FPMultiply(res, ConstF(scale > 4 ? (float)(1 << (scale - 4)) : 1f / (1 << (4 - scale))));
            }

            ASet(context, x, context.FPSaturate(res, x.Bit(77)));
        }

        public static void AFfma(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x);

            Operand fa = AFloat(context, a), fb = AFloat(context, b), fc = AFloat(context, c);
            Operand res = EmitFmz(context, x.Bit(76), fa, fb, context.FPFusedMultiplyAdd(fa, fb, fc), fc);

            ASet(context, x, context.FPSaturate(res, x.Bit(77)));
        }

        // .FMZ (Ampere: bit 76 of FMUL, FFMA, HMUL2 and HFMA2, NAK's dnz; Maxwell: value 2 of the FMZ field): a product with a zero factor is zero, whatever the other factor (Direct3D 9's rule; Inf or NaN times 0 is 0, not NaN)
        private static Operand EmitFmz(EmitterContext context, bool fmz, Operand a, Operand b, Operand res, Operand zeroProduct)
        {
            if (!fmz)
            {
                return res;
            }

            Operand zero = context.BitwiseOr(context.FPCompareEqual(a, ConstF(0)), context.FPCompareEqual(b, ConstF(0)));

            return context.ConditionalSelect(zero, zeroProduct, res);
        }

        public static void AFmnmx(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            // max.ftz(+0, x) returns x only for positive normals and +infinity.
            // Subtract the lower bound then use one unsigned comparison to reject
            // zeros, subnormals, negative values and NaNs of either sign.
            if (x.Opcode == 0x209 && x.Bits(80, 91) == 0x781 && x.Bits(40, 62) == 0 &&
                x.Bits(62, 80) == 0 && x.Bits(91, 105) == 0 &&
                (x.Ra == RegisterConsts.RegisterZeroIndex || x.Rb == RegisterConsts.RegisterZeroIndex))
            {
                Operand value = AGet(context, x.Ra == RegisterConsts.RegisterZeroIndex ? b : a);
                Operand offset = context.ISubtract(value, Const(0x00800000));
                Operand keep = context.ICompareLessUnsigned(offset, Const(0x7f000001));
                ASet(context, x, context.ConditionalSelect(keep, value, Const(0)));
                return;
            }

            Operand srcA = AFloat(context, a);
            Operand srcB = AFloat(context, b);

            // The predicate (87..90) picks the minimum where it holds
            Operand res = context.ConditionalSelect(APred(context, x, 87, 90), context.FPMinimum(srcA, srcB), context.FPMaximum(srcA, srcB));

            ASet(context, x, AMinMaxModes(context, x, res, srcA, srcB, () => context.BitwiseExclusiveOr(AGet(context, a), AGet(context, b))));
        }

        // FMNMX and HMNMX2 .NAN (81): the canonical NaN where either source is one, not the other source. .XORSIGN (82): the result takes the exclusive or of the sources' signs, read
        // before their modifiers (clamping x to -b..b is min.xorsign(|x|, b)); a NaN from two NaNs, or from .NAN, stays canonical. signs: a word with that exclusive or in its top bit
        private static Operand AMinMaxModes(EmitterContext context, AmpereOp x, Operand res, Operand a, Operand b, Func<Operand> signs)
        {
            if (!x.Bit(81) && !x.Bit(82))
            {
                return res;
            }

            Operand nanA = context.IsNan(a, Instruction.FP32);
            Operand nanB = context.IsNan(b, Instruction.FP32);
            Operand nan = x.Bit(81) ? context.BitwiseOr(nanA, nanB) : context.BitwiseAnd(nanA, nanB);

            if (x.Bit(82))
            {
                res = context.BitwiseOr(context.BitwiseAnd(res, Const(int.MaxValue)), context.BitwiseAnd(signs(), Const(int.MinValue)));
            }

            return context.ConditionalSelect(nan, Const(int.MaxValue), res);
        }

        private static Operand AFloatSetComparison(EmitterContext context, AmpereOp x, ASrc a, ASrc b)
        {
            FComp op = (FComp)x.Bits(76, 80);
            Operand left = AFloat(context, a);
            Operand right = AFloat(context, b);

            // Only the two-source SM86 layouts. Uniform ALU instructions have separate opcodes.
            bool KnownForm() => x.Form switch
            {
                1 => x.Bits(40, 62) == 0 && !x.Bit(91),
                4 => !x.Bit(91),
                // Bit 91 names the buffer by a handle, whose uniform register is at 32..37.
                5 => x.Bits(x.Bit(91) ? 38 : 32, 40) == 0 && x.Bits(59, 62) == 0 && (!x.Bit(91) || x.Bits(54, 59) == 0),
                6 => x.Bits(38, 62) == 0 && x.Bit(91),
                _ => false,
            };

            const int Exponent = 0x7f800000;

            if (!x.Bit(80) || op is FComp.F or FComp.T or FComp.Num or FComp.Nan ||
                (b.Kind == AKind.Imm && (b.Value & Exponent) != 0) ||
                x.Rc != 0 || x.Bits(92, 105) != 0 || x.Bits(74, 76) == 3 ||
                (x.Bits(0, 9) == 0x00a ? x.Bits(81, 87) != 0 : x.Rd != 0) || !KnownForm())
            {
                return GetFPComparison(context, op, left, right);
            }

            // Flushing preserves every ordering except between two zeros or subnormals.
            // If both exponents are zero, both inputs compare equal regardless of sign.
            bool leftZero = a.IsZeroReg;
            // The early return excluded immediates with a nonzero exponent.
            bool rightZero = b.IsZeroReg || b.Kind == AKind.Imm;
            Operand bits = leftZero ? right : rightZero ? left : context.BitwiseOr(left, right);
            Operand exponent = context.BitwiseAnd(bits, Const(Exponent));
            if ((leftZero || rightZero) && op is FComp.Eq or FComp.Neu)
            {
                return op == FComp.Eq ? context.ICompareEqual(exponent, Const(0)) : context.ICompareNotEqual(exponent, Const(0));
            }

            // Each unordered relation is the complement of the inverse ordered one.
            bool unordered = (op & FComp.Nan) != 0;
            FComp ordered = unordered ? op ^ FComp.T : op;
            Operand compare = GetFPComparison(context, ordered, left, right);
            Operand result = (ordered & FComp.Eq) != 0
                ? context.BitwiseOr(compare, context.ICompareEqual(exponent, Const(0)))
                : context.BitwiseAnd(compare, context.ICompareNotEqual(exponent, Const(0)));

            return unordered ? context.BitwiseNot(result) : result;
        }

        // FSET Rd, a, b: 1.0 where (a cmp b) bop P (87..90) holds, else 0.0
        public static void AFset(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            Operand res = AFloatSetComparison(context, x, a, b);
            res = GetPredLogicalOp(context, (BoolOp)x.Bits(74, 76), res, APred(context, x, 87, 90));

            ASet(context, x, context.ConditionalSelect(res, ConstF(1), Const(0)));
        }

        // FSETP Pd0, Pd1, a, b, P: Pd0 = (a cmp b) bop P, Pd1 = !(a cmp b) bop P
        public static void AFsetp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            Operand cmp = AFloatSetComparison(context, x, a, b);
            Operand p = APred(context, x, 87, 90);
            BoolOp bop = (BoolOp)x.Bits(74, 76);

            ASetPredPair(context, x, GetPredLogicalOp(context, bop, cmp, p), GetPredLogicalOp(context, bop, context.BitwiseNot(cmp), p));
        }

        // DADD Rd, a, c / DMUL Rd, a, b / DFMA Rd, a, b, c: word pairs, an immediate being the high word, rounded as 78..79 say. MultiplyAddDouble gives the exact result
        // from 32-bit integers, with or without FP64 on the host
        public static void ADadd(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, _, ASrc c) = AAluSrcs(context, x);

            ASetDouble(context, x, AddDouble(context, ADouble(context, a), ADouble(context, c), (RoundMode)x.Bits(78, 80)));
        }

        public static void ADmul(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b, _) = AAluSrcs(context, x);

            ASetDouble(context, x, MultiplyDouble(context, ADouble(context, a), ADouble(context, b), (RoundMode)x.Bits(78, 80)));
        }

        public static void ADfma(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x);

            ASetDouble(context, x, MultiplyAddDouble(context, ADouble(context, a), ADouble(context, b), ADouble(context, c), (RoundMode)x.Bits(78, 80)));
        }

        private static (Operand Low, Operand High) ADouble(EmitterContext context, ASrc s)
        {
            return DoubleModifiers(context, s.Kind == AKind.Imm ? (Const(0), Const(s.Value)) : (AGet(context, s), AGetHigh(context, s)), s.Abs, s.Neg);
        }

        private static void ASetDouble(EmitterContext context, AmpereOp x, (Operand Low, Operand High) res)
        {
            if (x.Rd != RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), res.Low);
                context.Copy(Register(x.Rd + 1, RegisterType.Gpr), res.High);
            }
        }

        // SM86 DSETP compares binary64 values from word pairs, even on a host without FP64.
        public static void ADsetp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            FComp cmp = (FComp)x.Bits(76, 80);
            BoolOp logic = (BoolOp)x.Bits(74, 76);

            static bool Pair(int index, int zero) => index == zero || ((index & 1) == 0 && index + 1 < zero);

            bool validB = x.Form switch
            {
                1 => Pair(x.Rb, RegisterConsts.RegisterZeroIndex) && x.Bits(40, 62) == 0,
                2 => true, // The immediate supplies the high word. Bits 62 and 63 are data.
                3 => x.Bits(32, 41) == 0 && x.Bits(59, 62) == 0,
                7 => Pair(x.Bits(32, 38), RegisterConsts.UniformZeroIndex) && x.Bits(38, 62) == 0,
                _ => false,
            };

            // Only the ordinary, single-predicate comparisons. MIN and MAX use different rules.
            if (!validB || !Pair(x.Ra, RegisterConsts.RegisterZeroIndex) || x.Bit(91) != (x.Form == 7) ||
                x.Rd != 0 || x.Rc != 0 || x.Bit(80) || x.Bits(92, 105) != 0 ||
                cmp is FComp.F or FComp.T || logic > BoolOp.Xor || x.Bits(84, 87) != RegisterConsts.PredicateTrueIndex)
            {
                throw AFail(context, "DSETP operand");
            }

            (ASrc a, ASrc b) = ASecond(context, x);

            (Operand Low, Operand High, Operand Magnitude, Operand Nan) Read(ASrc src)
            {
                Operand lo = src.Kind == AKind.Imm ? Const(0) : AGet(context, src);
                Operand hi = src.Kind == AKind.Imm ? Const(src.Value) : AGetHigh(context, src);
                Operand mag = context.BitwiseAnd(hi, Const(int.MaxValue));
                hi = src.Abs ? mag : hi;
                hi = src.Neg ? context.BitwiseExclusiveOr(hi, Const(int.MinValue)) : hi;

                Operand inf = Const(0x7ff00000);
                Operand nan = context.BitwiseOr(context.ICompareGreaterUnsigned(mag, inf),
                    context.BitwiseAnd(context.ICompareEqual(mag, inf), context.ICompareNotEqual(lo, Const(0))));

                return (lo, hi, mag, nan);
            }

            var left = Read(a);
            var right = Read(b);
            Operand nan = context.BitwiseOr(left.Nan, right.Nan);
            Operand result;

            if (cmp is FComp.Num or FComp.Nan)
            {
                result = cmp == FComp.Nan ? nan : context.BitwiseNot(nan);
            }
            else
            {
                // Reduce GT to LT and LE to !LT with the operands reversed.
                FComp relation = (FComp)((int)cmp & 7);
                if (relation is FComp.Le or FComp.Gt)
                {
                    (left, right) = (right, left);
                }

                Operand hiEqual = context.ICompareEqual(left.High, right.High);
                Operand same = context.BitwiseAnd(hiEqual, context.ICompareEqual(left.Low, right.Low));
                Operand magnitudes = context.BitwiseOr(left.Magnitude, right.Magnitude);
                Operand lows = context.BitwiseOr(left.Low, right.Low);
                Operand zeros = context.ICompareEqual(context.BitwiseOr(magnitudes, lows), Const(0));
                result = context.BitwiseOr(same, zeros);

                if (relation is not (FComp.Eq or FComp.Ne))
                {
                    // Opposite signs order by sign. Two negatives reverse unsigned order.
                    Operand negative = context.ICompareLess(left.High, Const(0));
                    Operand signsDiffer = context.ICompareLess(context.BitwiseExclusiveOr(left.High, right.High), Const(0));
                    Operand rawLess = context.BitwiseOr(context.ICompareLessUnsigned(left.High, right.High),
                        context.BitwiseAnd(hiEqual, context.ICompareLessUnsigned(left.Low, right.Low)));
                    Operand less = context.ConditionalSelect(signsDiffer, negative, context.BitwiseExclusiveOr(negative, rawLess));
                    result = context.BitwiseAnd(context.BitwiseNot(result), less);
                }

                if (relation is FComp.Le or FComp.Ne or FComp.Ge)
                {
                    result = context.BitwiseNot(result);
                }

                result = cmp >= FComp.Nan ? context.BitwiseOr(nan, result) : context.BitwiseAnd(context.BitwiseNot(nan), result);
            }

            Operand accum = APred(context, x, 87, 90);
            ASetPred(context, x.Bits(81, 84), GetPredLogicalOp(context, logic, result, accum));
        }

        public static void AFsel(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b) = ASecond(context, x);

            ASet(context, x, context.ConditionalSelect(APred(context, x, 87, 90), AFloat(context, a), AFloat(context, b)));
        }

        public static void AMufu(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            // .F16 (73): the source is the half 60..62 selects, and the result lands in the low 16 bits, as F2F's (the operation itself is computed in 32 bits, and the pack rounds it).
            // Splatoon Raiders' upscaler network (agl_ndsr.pck) takes powers of its packed halves with LOG2 and EXP2, then joins the results with PRMT 0x5410
            bool half = x.Bit(73);
            ASrc s = AOne(context, x);
            // MUFU.F16's bits 60..61 pick one half (nvdisasm: 0 .H0, 1 .H1), not a pair's swizzle (where 1 is .F32): the odd values read the high half, as they did
            Operand res = half ? AHalfLanes(context, s, (x.Bits(60, 62) & 1) != 0 ? 3 : 2)[0] : AFloat(context, s);

            if (half && x.Bits(74, 80) is 6 or 7)
            {
                throw AFail(context, "MUFU.F16 RCP64H / RSQ64H");
            }

            res = x.Bits(74, 80) switch
            {
                0 => context.FPCosine(ATurnsToRadians(context, res)),   // Volta and later: the argument is in turns (the compiler multiplies by 1 / 2pi first,
                1 => context.FPSine(ATurnsToRadians(context, res)),     // NAK lowers fsin / fcos the same way); Maxwell's came through RRO instead
                2 => context.FPExponentB2(res),
                3 => context.FPLogarithmB2(res),
                4 => context.FPReciprocal(res),
                5 => context.FPReciprocalSquareRoot(res),
                6 => context.UnpackDouble2x32High(context.FPReciprocal(context.PackDouble2x32(Const(0), res), Instruction.FP64)),
                7 => context.UnpackDouble2x32High(context.FPReciprocalSquareRoot(context.PackDouble2x32(Const(0), res), Instruction.FP64)),
                8 => context.FPSquareRoot(res),
                9 => AHyperbolicTangent(context, res),
                int op => throw AFail(context, $"MUFU op {op}"),
            };

            ASet(context, x, half ? context.PackHalf2x16(res, ConstF(0f)) : res);
        }

        // MUFU.TANH. Near zero the first form cancels, so the first three terms of the series replace it there: at the change both are within 2e-6 of the value
        private static Operand AHyperbolicTangent(EmitterContext context, Operand x)
        {
            Operand far = context.FPSubtract(ConstF(1f), context.FPDivide(ConstF(2f),
                context.FPAdd(context.FPExponentB2(context.FPMultiply(x, ConstF(2f / 0.6931472f))), ConstF(1f))));
            Operand square = context.FPMultiply(x, x);
            Operand series = context.FPAdd(context.FPMultiply(square, ConstF(2f / 15f)), ConstF(-1f / 3f));
            Operand near = context.FPMultiply(x, context.FPAdd(context.FPMultiply(square, series), ConstF(1f)));

            return context.ConditionalSelect(context.FPCompareLess(context.FPAbsNeg(x, true, false), ConstF(0.125f)), near, far);
        }

        // MUFU.SIN / COS take turns and use only their fraction, so a large argument keeps an exact angle. t * 2pi in float rounds away that fraction (at 2^20 turns a step of 0.4 rad), and
        // Metal's fast sin / cos return 0 from about 2^20 turns on (both, so a rotation (cos, sin) collapses to the origin): Donkey Kong Bananza's SSAO (a6f04605183d9915) rotates its kernel by
        // 10 (3 (x mod y) + x y) / 2pi turns, past 2^20 where x y > 659,000, which at its full-size effects is a corner of the screen with no ambient occlusion. t - rint(t) is exact for
        // every float (|t| < 2^23 has the same exponent or a smaller one; at and past 2^23 every float is an integer and the fraction is 0) and lies in [-0.5, 0.5]: the angle is in [-pi, pi],
        // where fast sin / cos are accurate, and a small t stays itself (sin of a small angle is not moved to near 2pi). Infinity and NaN give NaN, as the hardware
        private static Operand ATurnsToRadians(EmitterContext context, Operand turns)
        {
            return context.FPMultiply(context.FPSubtract(turns, context.FPRound(turns)), ConstF(2f * MathF.PI));
        }

        // F2I: destination signed (72) and size (75..77, log2 bytes), rounding (78..80), source size (84..86); a half source is the half 60..62 selects, as F2F's (Pokemon Pokopia: 1,067 shaders)
        public static void AF2i(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            ASrc s = AOne(context, x);

            int srcSize = x.Bits(84, 86);

            if (srcSize is not (1 or 2))
            {
                throw AFail(context, "F2I from a float that is neither 16-bit nor 32-bit");
            }

            int size = x.Bits(75, 77);
            bool signed = x.Bit(72);

            if (size > 2)
            {
                throw AFail(context, $"F2I to a {8 << size}-bit integer");
            }

            IDstFmt dst = (IDstFmt)((signed ? 4 : 0) | System.Math.Max(size, 1));

            Operand src = AGet(context, s);

            // Scalar F32 NTZ. Bound the float before conversion, since a later integer clamp
            // cannot repair an out-of-range cast. Unsigned floor equals truncation after clamping.
            int round = x.Bits(78, 80);
            bool narrow = signed ? size == 0 && round == 3 : size < 2 && (round is 1 or 3 || (size == 0 && round == 0));
            if (narrow && x.Form == 1 && x.Ra == 0 && x.Field(40, 72) == 0 &&
                x.Bits(73, 75) == 0 && x.Bit(77) && x.Field(80, 105) == 2ul << 4)
            {
                Operand clean = context.ConditionalSelect(context.IsNan(src), Const(0), src);
                Operand value = context.Add(Instruction.FP32 | Instruction.Clamp, Local(), clean,
                    ConstF(signed ? -128 : 0), ConstF(signed ? 127 : size == 0 ? 255 : 65535));
                if (round == 0)
                {
                    value = context.FPRound(value);
                }

                ASet(context, x, signed ? context.FP32ConvertToS32(value) : context.FP32ConvertToU32(value));
                return;
            }

            if (srcSize == 1)
            {
                src = x.Bits(60, 62) is 1 or 3 ? context.UnpackHalf2x16High(src) : context.UnpackHalf2x16Low(src);

                // Unsigned NTZ, H0/H1. After clamping to nonnegative values the
                // cast implements both floor and truncation. Byte nearest also fits.
                RoundMode2 rounding = (RoundMode2)x.Bits(78, 80);
                if (!signed && size < 2 && x.Form == 1 && x.Ra == 0 &&
                    x.Bits(40, 60) == 0 && x.Bits(61, 72) == 0 && x.Bits(73, 75) == 0 &&
                    x.Bit(77) && x.Bits(80, 105) == 1 << 4 &&
                    (rounding is RoundMode2.Floor or RoundMode2.Trunc || (size == 0 && rounding == RoundMode2.Round)))
                {
                    // Translate +infinity to INT_MAX. Positive NaNs then wrap below
                    // the lower bound, alongside negative values and negative NaNs.
                    const int bias = 0x007fffff;
                    int upper = size == 0 ? 0x437f0000 : 0x477fff00;
                    Operand biased = context.IAdd(src, Const(bias));
                    Operand bounded = context.IClampS32(biased, Const(bias), Const(upper + bias));
                    Operand value = context.ISubtract(bounded, Const(bias));
                    if (rounding == RoundMode2.Round)
                    {
                        value = context.FPRound(value);
                    }

                    ASet(context, x, context.FP32ConvertToU32(value));
                    return;
                }
            }

            EmitF2I(context, DstFmt.F32, dst, (RoundMode2)x.Bits(78, 80), src, x.Rd, s.Abs, s.Neg);

            if (size == 0 && x.Rd != RegisterConsts.RegisterZeroIndex)
            {
                // 8 bits: the 16-bit conversion's result saturated to the byte's range
                Operand r = Register(x.Rd, RegisterType.Gpr);
                context.Copy(r, signed ? context.IClampS32(r, Const(-128), Const(127)) : context.IClampU32(r, Const(0), Const(255)));
            }
        }

        // I2F: source signed (74) and size (84..86), destination size (75..77), byte / half select of a narrow source (60..62)
        public static void AI2f(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int srcSize = x.Bits(84, 86);
            int dstSize = x.Bits(75, 77);

            if (srcSize > 2 || dstSize is not 1 and not 2)
            {
                throw AFail(context, "I2F size");
            }

            // An immediate (form 4) fills 32..63, so it has no select: I2F.F16.S32 of -2 read the immediate's top bits as one (PRAGMATA: 3 compute shaders)
            int select = x.Form == 4 ? 0 : x.Bits(60, 62);

            if (select != 0 && srcSize == 2)
            {
                throw AFail(context, "I2F byte select of a 32-bit source");
            }

            ISrcFmt src = (ISrcFmt)((x.Bit(74) ? 4 : 0) | srcSize);
            int rnd = x.Bits(78, 80);

            // A 32-bit integer to a float with .RM / .RP / .RZ (78..79): the compiler's 32-bit division starts with I2F.U32.RP, so that its reciprocal estimate stays on
            // the side its correction step expects. Rounded to nearest, a value above 2^24 came out one ulp off in about half the cases
            if (srcSize == 2 && dstSize == 2 && rnd != 0)
            {
                bool signed = x.Bit(74);
                Operand v = AGet(context, AOne(context, x, neg: false, abs: false));
                // Cap the initial conversion at the last in-range float. The next float (2^31 or 2^32)
                // cannot convert back. Compare against the original integer so only .RP takes that last step.
                Operand bounded = signed ? context.IMinimumS32(v, Const(0x7fffff80)) : context.IMinimumU32(v, Const(-256));
                Operand f = signed ? context.IConvertS32ToFP32(bounded) : context.IConvertU32ToFP32(bounded);
                Operand back = signed ? context.FP32ConvertToS32(f) : context.FP32ConvertToU32(f);
                Operand gt = signed ? context.ICompareGreater(back, v) : context.ICompareGreaterUnsigned(back, v);
                Operand lt = signed ? context.ICompareLess(back, v) : context.ICompareLessUnsigned(back, v);
                ASet(context, x, ADirected(context, rnd, f, gt, lt, signed ? context.ICompareLess(v, Const(0)) : null));
                return;
            }

            // To a half with .RM / .RP / .RZ. A byte is exact
            if (srcSize != 0 && dstSize == 1 && rnd != 0)
            {
                bool signed = x.Bit(74);
                Operand v = AGet(context, AOne(context, x, neg: false, abs: false));

                if (srcSize == 1)
                {
                    v = signed ? context.BitfieldExtractS32(v, Const(select * 16), Const(16)) : context.BitfieldExtractU32(v, Const(select * 16), Const(16));
                }

                ASet(context, x, DirectedIntegerHalf(context, v, signed, (RoundMode)rnd, srcSize == 1));
                return;
            }

            EmitI2F(context, src, (DstFmt)dstSize, AGet(context, AOne(context, x, neg: false, abs: false)), (ByteSel)(select * (srcSize == 1 ? 2 : 1)), x.Rd, false, false);
        }

        // A result r rounded to nearest, moved to the directed rounding .RM (1), .RP (2) or .RZ (3) asks for, from how it compares with the exact value: gt (r is above it),
        // lt (r is below it), neg (the value is negative; null: never). One step of a float's bits moves it to its neighbour of the same sign: + 1 away from zero, - 1 toward it.
        // An overflow rounded to infinity steps back to the largest finite value (NAK's hardware test: F2F.F16.F32.RZ of 65536 is 0x7bff)
        private static Operand ADirected(EmitterContext context, int rnd, Operand r, Operand gt, Operand lt, Operand neg)
        {
            Operand pos = neg == null ? null : context.BitwiseNot(neg);
            Operand And(Operand a, Operand b) => a == null || b == null ? null : context.BitwiseAnd(a, b);
            Operand away, toward;

            switch (rnd)
            {
                case 2: away = neg == null ? lt : And(lt, pos); toward = And(lt, neg); break;   // RP: below the value, step up
                case 1: away = And(gt, neg); toward = neg == null ? gt : And(gt, pos); break;   // RM: above the value, step down
                default: away = null; toward = neg == null ? gt : context.BitwiseOr(And(gt, pos), And(lt, neg)); break;   // RZ: larger in magnitude, step toward zero
            }

            if (away != null)
            {
                r = context.ConditionalSelect(away, context.IAdd(r, Const(1)), r);
            }

            if (toward != null)
            {
                r = context.ConditionalSelect(toward, context.IAdd(r, Const(-1)), r);
            }

            return r;
        }

        // SM86 F2I from F64 to S64 or U64. Keep both result words until rounding and sign adjustment.
        private static void AF2iDoubleToPair(EmitterContext context, AmpereOp x, Operand low, Operand high,
            Operand exponent, Operand fraction, Operand negative, int rounding)
        {
            bool signed = x.Bit(72);
            bool nearest = rounding == 0;
            Operand upper = context.BitwiseOr(context.ShiftLeft(fraction, Const(11)), context.ShiftRightU32(low, Const(21)));
            upper = context.BitwiseOr(upper, Const(int.MinValue));
            Operand lower = context.ShiftLeft(low, Const(11));

            // Shift the aligned significand by 0..63, retaining an extra guard bit for nearest even.
            // Exponents outside that window are handled by the range checks below.
            Operand distance = context.ISubtract(Const(nearest ? 1085 : 1086), exponent);
            Operand whole = context.ICompareGreater(distance, Const(31));
            Operand shift = context.BitwiseAnd(distance, Const(31));
            Operand head = context.ConditionalSelect(whole, Const(0), upper);
            Operand tail = context.ConditionalSelect(whole, upper, lower);
            Operand cross = context.ShiftLeft(head, context.ISubtract(Const(31), shift));
            Operand lo = context.BitwiseOr(context.ShiftRightU32(tail, shift), context.ShiftLeft(cross, Const(1)));
            Operand hi = context.ShiftRightU32(head, shift);

            // Unsigned floor already truncates after negative inputs clamp to zero.
            bool directed = rounding == 2 || (signed && rounding == 1);
            Operand tinyLow = Const(0);
            Operand tinyHigh = Const(0);
            if (nearest || directed)
            {
                Operand mask = context.ISubtract(context.ShiftLeft(Const(1), shift), Const(1));
                Operand sticky = context.BitwiseOr(context.BitwiseAnd(tail, mask), context.ConditionalSelect(whole, lower, Const(0)));
                Operand inc;
                if (nearest)
                {
                    Operand oddOrSticky = context.BitwiseOr(context.BitwiseAnd(lo, Const(2)), sticky);
                    Operand guard = context.BitwiseAnd(lo, Const(1));
                    inc = context.ConditionalSelect(context.ICompareNotEqual(oddOrSticky, Const(0)), guard, Const(0));
                    lo = context.BitwiseOr(context.ShiftRightU32(lo, Const(1)), context.ShiftLeft(hi, Const(31)));
                    hi = context.ShiftRightU32(hi, Const(1));
                }
                else
                {
                    // Increment the magnitude only for a nonzero fraction directed away from zero.
                    Operand step = rounding == 1
                        ? context.ConditionalSelect(negative, Const(1), Const(0))
                        : context.ConditionalSelect(negative, Const(0), Const(1));
                    inc = context.ConditionalSelect(context.ICompareNotEqual(sticky, Const(0)), step, Const(0));

                    // Below one the significand shift is out of range. Test both words
                    // to distinguish signed zero from a subnormal before returning ±1.
                    Operand bits = context.BitwiseOr(context.BitwiseAnd(high, Const(int.MaxValue)), low);
                    Operand unit = context.ConditionalSelect(context.ICompareNotEqual(bits, Const(0)), step, Const(0));
                    tinyLow = rounding == 1 ? context.ISubtract(Const(0), unit) : unit;
                    tinyHigh = rounding == 1 ? tinyLow : Const(0);
                }

                Operand rounded = context.IAdd(lo, inc);
                Operand carry = context.ICompareLessUnsigned(rounded, lo);
                hi = context.IAdd(hi, context.ConditionalSelect(carry, Const(1), Const(0)));
                lo = rounded;

                if (nearest && !signed)
                {
                    // In [2^63, 2^64) the significand already fills both words and has no fractional bits.
                    Operand fullWidth = context.ICompareEqual(exponent, Const(1086));
                    lo = context.ConditionalSelect(fullWidth, lower, lo);
                    hi = context.ConditionalSelect(fullWidth, upper, hi);
                }
            }

            Operand overflow = context.ICompareGreater(exponent, Const(signed ? 1085 : 1086));
            Operand tiny = context.ICompareLess(exponent, Const(nearest ? 1022 : 1023));
            if (signed)
            {
                // Negating a pair borrows from its high word only when the low word is nonzero.
                Operand sign = context.ShiftRightS32(high, Const(31));
                Operand carry = context.ConditionalSelect(context.ICompareEqual(lo, Const(0)), sign, Const(0));
                lo = context.ISubtract(context.BitwiseExclusiveOr(lo, sign), sign);
                hi = context.ISubtract(context.BitwiseExclusiveOr(hi, sign), carry);
                lo = context.ConditionalSelect(overflow, context.BitwiseNot(sign), lo);
                hi = context.ConditionalSelect(overflow, context.BitwiseExclusiveOr(sign, Const(int.MaxValue)), hi);
            }
            else
            {
                tiny = context.BitwiseOr(tiny, negative);
                lo = context.ConditionalSelect(overflow, Const(-1), lo);
                hi = context.ConditionalSelect(overflow, Const(-1), hi);
            }

            Operand payload = context.ICompareNotEqual(context.BitwiseOr(fraction, low), Const(0));
            Operand nan = context.BitwiseAnd(context.ICompareEqual(exponent, Const(2047)), payload);
            lo = directed
                ? context.ConditionalSelect(nan, Const(0), context.ConditionalSelect(tiny, tinyLow, lo))
                : context.ConditionalSelect(context.BitwiseOr(tiny, nan), Const(0), lo);
            hi = context.ConditionalSelect(nan, Const(int.MinValue), context.ConditionalSelect(tiny, tinyHigh, hi));
            context.Copy(Register(x.Rd, RegisterType.Gpr), lo);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), hi);
        }

        // SM86 F2I from a binary64 register pair. Keep all input bits until rounding.
        private static void AF2iFromDouble(EmitterContext context, AmpereOp x)
        {
            bool signed = x.Bit(72);
            int rounding = x.Bits(78, 80);
            bool pair = x.Bits(75, 77) == 3;
            if (x.Form != 1 || x.Ra != 0 || (x.Rb != RegisterConsts.RegisterZeroIndex && ((x.Rb & 1) != 0 || x.Rb > 252)) ||
                x.Bits(40, 64) != 0 || x.Bits(64, 72) != 0 || x.Bits(73, 75) != 0 || x.Bit(77) ||
                (pair && ((x.Rd & 1) != 0 || x.Rd > 252)) || x.Bits(80, 84) != 0 || x.Bits(86, 105) != 0)
            {
                AConvertWide(context, x, "F2I from F64 operand");
                return;
            }

            ASrc b = AOne(context, x);
            AF2iFromDouble(context, x, AGet(context, b), AGetHigh(context, b));
        }

        private static void AF2iFromDouble(EmitterContext context, AmpereOp x, Operand low, Operand high)
        {
            bool signed = x.Bit(72);
            int rounding = x.Bits(78, 80);
            Operand exponent = context.BitfieldExtractU32(high, Const(20), Const(11));
            Operand fraction = context.BitwiseAnd(high, Const(0xfffff));
            Operand negative = context.ICompareLess(high, Const(0));
            if (x.Bits(75, 77) == 3)
            {
                AF2iDoubleToPair(context, x, low, high, exponent, fraction, negative, rounding);
                return;
            }

            Operand window = context.BitwiseOr(context.ShiftLeft(fraction, Const(11)), context.ShiftRightU32(low, Const(21)));
            window = context.BitwiseOr(window, Const(int.MinValue));

            // The leading one is at bit 31. Nearest-even keeps one extra guard bit.
            // Values outside the active exponent range are selected separately below.
            bool nearest = rounding == 0;
            Operand shift = context.BitwiseAnd(context.ISubtract(Const(nearest ? 1053 : 1054), exponent), Const(31));
            Operand magnitude = context.ShiftRightU32(window, shift);
            if (nearest)
            {
                Operand guard = context.BitwiseAnd(magnitude, Const(1));
                magnitude = context.ShiftRightU32(magnitude, Const(1));
                Operand mask = context.ISubtract(context.ShiftLeft(Const(1), shift), Const(1));
                Operand discarded = context.BitwiseAnd(window, mask);
                Operand tail = context.BitwiseAnd(low, Const(0x1fffff));
                Operand sticky = context.BitwiseOr(discarded, tail);
                Operand oddOrSticky = context.BitwiseOr(context.BitwiseAnd(magnitude, Const(1)), sticky);
                magnitude = context.IAdd(magnitude, context.ConditionalSelect(context.ICompareNotEqual(oddOrSticky, Const(0)), guard, Const(0)));

                if (!signed)
                {
                    // In [2^31, 2^32) the window holds the entire integer. The low 21 bits
                    // supply the fraction. Bias exact ties toward even and saturate on carry.
                    Operand bias = context.IAdd(Const(0xfffff), context.BitwiseAnd(window, Const(1)));
                    Operand rounded = context.IAdd(window, context.ShiftRightU32(context.IAdd(tail, bias), Const(21)));
                    Operand full = context.IMaximumU32(window, rounded);
                    magnitude = context.ConditionalSelect(context.ICompareEqual(exponent, Const(1054)), full, magnitude);
                }
            }

            Operand tiny = context.ICompareLess(exponent, Const(nearest ? 1022 : 1023));
            magnitude = context.ConditionalSelect(tiny, Const(0), magnitude);

            // Unsigned floor is truncation after negatives clamp to zero. Otherwise
            // increment the magnitude only when the direction is away from zero.
            if (rounding == 2 || (rounding == 1 && signed))
            {
                Operand discarded = context.BitwiseExclusiveOr(context.ShiftLeft(magnitude, shift), window);
                Operand tail = context.BitwiseAnd(low, Const(0x1fffff));
                Operand fractionBits = context.BitwiseOr(discarded, tail);
                // Below one, every nonzero bit except the sign contributes to the fraction.
                Operand absoluteBits = context.BitwiseOr(context.BitwiseAnd(high, Const(int.MaxValue)), low);
                Operand remainder = context.ConditionalSelect(tiny, absoluteBits, fractionBits);
                Operand increment = context.ConditionalSelect(context.ICompareNotEqual(remainder, Const(0)), Const(1), Const(0));
                if (signed)
                {
                    increment = rounding == 1
                        ? context.ConditionalSelect(negative, increment, Const(0))
                        : context.ConditionalSelect(negative, Const(0), increment);
                }

                Operand rounded = context.IAdd(magnitude, increment);
                magnitude = signed ? rounded : context.IMaximumU32(magnitude, rounded);
            }

            Operand overflow = context.ICompareGreater(exponent, Const(signed ? 1053 : 1054));
            Operand result;
            if (signed)
            {
                if (nearest || rounding == 2)
                {
                    // The last rounding step can carry into bit 31.
                    overflow = context.BitwiseOr(overflow, context.ICompareLess(magnitude, Const(0)));
                }

                Operand limit = context.ConditionalSelect(negative, Const(int.MinValue), Const(int.MaxValue));
                result = context.ConditionalSelect(negative, context.ISubtract(Const(0), magnitude), magnitude);
                result = context.ConditionalSelect(overflow, limit, result);
            }
            else
            {
                result = context.ConditionalSelect(overflow, Const(-1), magnitude);
                result = context.ConditionalSelect(negative, Const(0), result);
            }

            // For a binary64 source, both integer destinations return the top bit on NaN.
            Operand payload = context.ICompareNotEqual(context.BitwiseOr(fraction, low), Const(0));
            Operand nan = context.BitwiseAnd(context.ICompareEqual(exponent, Const(2047)), payload);
            ASet(context, x, context.ConditionalSelect(nan, Const(int.MinValue), result));
        }

        // F2I.U64 Rd:Rd+1, b (F32): the layout of F2I. The compiler's 32-bit division takes its reciprocal this way: I2F, RCP, IADD 0x1ffffffe (2^64 and two ulps down), F2I.U64, then the high word
        // (Fire Emblem Fortune's Weave's Lighting compute shaders). The translator has 32-bit integers, so the two words are taken apart in float: a float's value has at most 24 significant
        // bits, so the high word and the rest are exact, and the result is exact for every value in range
        public static void AF2i64(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            if (x.Bits(84, 86) == 3 && x.Bits(75, 77) is 2 or 3)
            {
                AF2iFromDouble(context, x);
                return;
            }

            if (x.Bits(84, 86) != 2 || x.Bits(75, 77) != 3 || x.Bit(72) || x.Bits(78, 80) != 3)
            {
                AConvertWide(context, x, "F2I to 64 bits other than an unsigned truncation of an F32");
                return;
            }

            ASrc s = AOne(context, x);

            Operand f = AFloat(context, s);
            Operand hi = context.FP32ConvertToU32(context.FPMultiply(f, ConstF(1.0f / 4294967296.0f)));
            Operand lo = context.FP32ConvertToU32(context.FPSubtract(f, context.FPMultiply(context.IConvertU32ToFP32(hi), ConstF(4294967296.0f))));

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), lo);
            }

            if (x.Rd + 1 < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd + 1, RegisterType.Gpr), hi);
            }
        }

        // SM86 I2F.F64 preserves all 32 integer bits or a selected uniform halfword.
        private static void AI2fWiden(EmitterContext context, AmpereOp x, bool halfword)
        {
            bool valid = x.Form switch
            {
                1 => x.Bits(40, 64) == 0,
                4 => x.Bits(60, 62) == 0,
                5 => x.Bits(32, 40) == 0 && x.Bits(59, 64) == 0,
                6 => x.Bits(38, 60) == 0 && x.Bits(halfword ? 61 : 60, 64) == 0,
                _ => false,
            };

            if (!valid || x.Ra != 0 || (x.Rd & 1) != 0 || x.Rd > 252 ||
                x.Bits(64, 74) != 0 || x.Bits(77, 84) != 0 || x.Bits(86, 91) != 0 ||
                x.Bit(91) != (x.Form == 6) || x.Bits(92, 105) != 0)
            {
                AConvertWide(context, x, "I2F.F64 operand");
                return;
            }

            Operand value = AGet(context, AOne(context, x, neg: false, abs: false));
            if (halfword)
            {
                Operand offset = Const(x.Bit(60) ? 16 : 0);
                value = x.Bit(74) ? context.BitfieldExtractS32(value, offset, Const(16))
                                  : context.BitfieldExtractU32(value, offset, Const(16));
            }

            Operand sign = Const(0);
            Operand magnitude = value;
            if (x.Bit(74))
            {
                // Unsigned magnitude also represents the signed minimum exactly.
                Operand mask = context.ShiftRightS32(value, Const(31));
                sign = context.BitwiseAnd(value, Const(int.MinValue));
                magnitude = context.ISubtract(context.BitwiseExclusiveOr(value, mask), mask);
            }

            // Normalize to bit 31. The leading one adds one to the biased exponent.
            Operand top = context.IMaximumS32(context.FindMSBU32(magnitude), Const(0));
            Operand normalized = context.ShiftLeft(magnitude, context.ISubtract(Const(31), top));
            // A halfword always fits in the upper 20 fraction bits.
            Operand low = halfword ? Const(0) : context.ShiftLeft(normalized, Const(21));
            Operand bias = context.ShiftLeft(context.IAdd(top, Const(1022)), Const(20));
            Operand high = context.IAdd(context.ShiftRightU32(normalized, Const(11)), bias);
            high = context.ConditionalSelect(context.ICompareEqual(magnitude, Const(0)), Const(0), context.BitwiseOr(sign, high));
            context.Copy(Register(x.Rd, RegisterType.Gpr), low);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), high);
        }

        // SM86 lane I2F from a 64-bit integer. Normalize both words before any rounding.
        private static void AI2fPair(EmitterContext context, AmpereOp x, bool single)
        {
            bool signed = x.Bit(74);
            int mode = x.Bits(78, 80);
            bool valid = x.Form switch
            {
                1 => (x.Rb == RegisterConsts.RegisterZeroIndex || ((x.Rb & 1) == 0 && x.Rb <= 252)) &&
                     x.Bits(40, 64) == 0,
                5 => (!single || (signed && mode == 0)) && x.Bits(32, 41) == 0 && x.Bits(59, 64) == 0,
                6 => single && mode == (signed ? 0 : 2) && x.Bits(38, 64) == 0 &&
                     (x.Rb == RegisterConsts.UniformZeroIndex || ((x.Rb & 1) == 0 && x.Rb <= 60)),
                _ => false,
            };

            if (!valid || x.Ra != 0 || (!single && ((x.Rd & 1) != 0 || x.Rd > 252 || mode != 0)) ||
                x.Bits(64, 74) != 0 || x.Bit(77) || x.Bits(80, 84) != 0 || x.Bits(86, 91) != 0 ||
                x.Bit(91) != (x.Form == 6) || x.Bits(92, 105) != 0)
            {
                AConvertWide(context, x, single ? "I2F from 64 bits to F32 operand" : "I2F.F64 from integer pair");
                return;
            }

            ASrc b = AOne(context, x, neg: false, abs: false);
            Operand lo = AGet(context, b);
            Operand hi = AGetHigh(context, b);
            var result = ConvertIntegerPair(context, lo, hi, signed, single, mode);
            if (single)
            {
                ASet(context, x, result.Low);
                return;
            }

            context.Copy(Register(x.Rd, RegisterType.Gpr), result.Low);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), result.High);
        }

        private static (Operand Low, Operand High) ConvertIntegerPair(
            EmitterContext context, Operand lo, Operand hi, bool signed, bool single, int mode)
        {
            Operand sign = Const(0);
            if (signed)
            {
                // Negating the low word carries only when it was zero.
                sign = context.BitwiseAnd(hi, Const(int.MinValue));
                Operand mask = context.ShiftRightS32(hi, Const(31));
                Operand carry = context.ConditionalSelect(context.ICompareEqual(lo, Const(0)), mask, Const(0));
                lo = context.ISubtract(context.BitwiseExclusiveOr(lo, mask), mask);
                hi = context.ISubtract(context.BitwiseExclusiveOr(hi, mask), carry);
            }

            // Align the leading one to bit 63. Splitting the cross-word shift keeps both counts below 32.
            Operand small = context.ICompareEqual(hi, Const(0));
            Operand head = context.ConditionalSelect(small, lo, hi);
            Operand tail = context.ConditionalSelect(small, Const(0), lo);
            Operand top = context.IMaximumS32(context.FindMSBU32(head), Const(0));
            Operand shift = context.ISubtract(Const(31), top);
            Operand cross = context.ShiftRightU32(context.ShiftRightU32(tail, Const(1)), top);
            Operand upper = context.BitwiseOr(context.ShiftLeft(head, shift), cross);
            Operand lower = context.ShiftLeft(tail, shift);

            if (single)
            {
                // The normalized upper word is negative as an S32 for nonzero inputs.
                // Arithmetic shift by 8 subtracts 2^24, restored by two exponent units.
                Operand bump;
                if (mode == 0)
                {
                    // RN adds 127, or 128 for an odd significand or a nonzero low word.
                    Operand odd = context.BitfieldExtractU32(upper, Const(8), Const(1));
                    bump = context.BitwiseOr(context.IMinimumU32(lower, Const(1)), odd);
                }
                else
                {
                    // Unsigned RP adds 255 or 256, rounding up iff any discarded bit is set.
                    bump = context.IMinimumU32(lower, Const(1));
                }

                Operand adjusted = context.IAdd(context.IAdd(upper, Const(mode == 0 ? 127 : 255)), bump);
                if (mode == 3 || (mode != 0 && (signed || mode == 1)))
                {
                    // Every other direction rounds up only a magnitude of the sign it points to
                    adjusted = context.ConditionalSelect(Away(), adjusted, upper);
                }

                Operand retained = context.ShiftRightS32(adjusted, Const(8));
                Operand offset = context.ConditionalSelect(small, Const(128), Const(160));
                Operand scale = context.ShiftLeft(context.IAdd(offset, top), Const(23));
                Operand bits = context.BitwiseOr(sign, context.IAdd(scale, retained));
                return (context.ConditionalSelect(context.ICompareEqual(head, Const(0)), Const(0), bits), default);
            }

            // Keep 53 bits. At an exact midpoint, an odd retained bit breaks the tie upward.
            Operand low = context.BitwiseOr(context.ShiftLeft(upper, Const(21)), context.ShiftRightU32(lower, Const(11)));
            Operand discarded = context.BitwiseOr(context.BitwiseAnd(lower, Const(0x7ff)), context.BitwiseAnd(low, Const(1)));
            Operand increment = mode == 0
                ? context.ICompareGreater(discarded, Const(0x400))
                : context.BitwiseAnd(context.ICompareNotEqual(context.BitwiseAnd(lower, Const(0x7ff)), Const(0)), Away());
            Operand rounded = context.IAdd(low, context.ConditionalSelect(increment, Const(1), Const(0)));
            Operand overflow = context.ICompareLessUnsigned(rounded, low);

            // The leading one contributes one to the biased exponent. Carry can advance it again.
            Operand bias = context.ConditionalSelect(small, Const(1022), Const(1054));
            Operand exponent = context.ShiftLeft(context.IAdd(bias, top), Const(20));
            Operand high = context.IAdd(exponent, context.ShiftRightU32(upper, Const(11)));
            high = context.IAdd(high, context.ConditionalSelect(overflow, Const(1), Const(0)));
            high = context.ConditionalSelect(context.ICompareEqual(head, Const(0)), Const(0), context.BitwiseOr(sign, high));
            return (rounded, high);

            Operand Away() => mode switch
            {
                1 => context.ICompareNotEqual(sign, Const(0)),
                2 => context.ICompareEqual(sign, Const(0)),
                _ => Const(IrConsts.False),
            };
        }

        public static void AI2f64(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            bool halfword = x.Opcode == 0xd12 && x.Bits(84, 86) == 1;
            if ((halfword || x.Bits(84, 86) == 2) && x.Bits(75, 77) == 3)
            {
                AI2fWiden(context, x, halfword);
                return;
            }

            bool single = x.Bits(75, 77) == 2 && x.Form is 5 or 6;
            if (x.Bits(84, 86) == 3 && (single || x.Bits(75, 77) == 3))
            {
                AI2fPair(context, x, single);
                return;
            }

            AConvertWide(context, x, "I2F from 64 bits to F32 operand");
        }

        // I2FP.F32.S32 / .U32: signed at 74
        public static void AI2fp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            Operand src = AGet(context, AOne(context, x, neg: false, abs: false));

            ASet(context, x, x.Bit(74) ? context.IConvertS32ToFP32(src) : context.IConvertU32ToFP32(src));
        }

        // F2IP.U8.F32.NTZ Rd, a, b, RZ (sm_86's float to integer convert and pack): a and b each rounded to an integer by F2I's mode (78..79: nearest even, floor, ceiling,
        // truncation) and saturated to 0..255, NaN to 0, b in byte 0 and a in byte 1, the upper half zero; a = RZ leaves b alone in byte 0. The recorded NTZ forms have bit 74 set.
        // Bit 76 distinguishes S8 from U8. The Legend of Zelda: Ocarina of Time's colour converters
        // (99951da6e5cd38f5 +0x530 and nine others) quantize a block of BT.709 Y and CbCr values times 255 to the nearest, then join two results into four bytes with
        // PRMT 0x5410 and store them: the pixels' bytes come out in x order only with b low. Its foliage mesh shaders (740e2b04db624fb1 +0x370 and seven others) convert one
        // colour channel times 255 at a time with a = RZ and truncation (.TRUNC, 78..79 = 3), then shift the result by 16 or 24 into an RGBA8 word: b is in byte 0 there too.
        public static void AF2ip(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Form is not (1 or 4 or 5 or 6) || AStraySourceBits(x) || x.Bit(91) != (x.Form == 6))
            {
                throw AFail(context, "F2IP source form");
            }

            Operand srcA = AGpr(x.Ra);
            Operand srcB = x.Form == 1 ? AGpr(x.Rb) : AGet(context, AOne(context, x, neg: false, abs: false));
            int round = x.Bits(78, 80);

            // SM86 F2IP.S8.F32.NTZ, C = RZ. The upper two bytes are zero.
            if (x.Rc == RegisterConsts.RegisterZeroIndex &&
                (x.Field(72, 91) & ~(3ul << 6)) == ((1ul << 2) | (1ul << 4)) && x.Bits(92, 105) == 0)
            {
                Operand SignedByte(Operand bits)
                {
                    Operand magnitude = context.BitwiseAnd(bits, Const(int.MaxValue));
                    Operand nan = context.ICompareGreater(magnitude, Const(0x7f800000));
                    bits = context.ConditionalSelect(nan, Const(0), bits);

                    // Unsigned min caps negative magnitudes at -128. Signed min then caps positives
                    // at 127, leaving negative encodings intact. Only finite values reach rounding.
                    bits = context.IMinimumU32(bits, Const(unchecked((int)0xc3000000)));
                    bits = context.IMinimumS32(bits, Const(0x42fe0000));
                    Operand value = context.FP32ConvertToS32(round switch
                    {
                        0 => context.FPRound(bits),
                        1 => context.FPFloor(bits),
                        2 => context.FPCeiling(bits),
                        _ => context.FPTruncate(bits),
                    });
                    return context.BitwiseAnd(value, Const(0xff));
                }

                Operand upper = context.ShiftLeft(SignedByte(srcA), Const(8));
                ASet(context, x, context.BitwiseOr(upper, SignedByte(srcB)));
                return;
            }

            if (x.Rc != RegisterConsts.RegisterZeroIndex || ((x.Field(72, 96) & ~(1ul << 19)) & ~(3ul << 6)) != 1 << 2)
            {
                throw AFail(context, "F2IP other than .U8 or .S8 of .F32.NTZ with RZ");
            }

            Operand Byte(Operand f)
            {
                if (round != 2 && x.Bits(96, 105) == 0)
                {
                    // Apply NTZ before the cast. Min and max can propagate NaN. Once
                    // clamped to a byte, floor and truncation both use the cast directly.
                    Operand clean = context.ConditionalSelect(context.IsNan(f), Const(0), f);
                    Operand value = context.Add(Instruction.FP32 | Instruction.Clamp, Local(), clean, ConstF(0f), ConstF(255f));
                    return context.FP32ConvertToU32(round == 0 ? context.FPRound(value) : value);
                }

                Operand r = round switch
                {
                    0 => context.FPRound(f),
                    1 => context.FPFloor(f),
                    2 => context.FPCeiling(f),
                    _ => context.FPTruncate(f),
                };
                Operand v = context.FPMinimum(context.FPMaximum(r, ConstF(0f)), ConstF(255f));

                return context.ConditionalSelect(context.IsNan(f), Const(0), context.FP32ConvertToU32(v));
            }

            ASet(context, x, x.Ra == RegisterConsts.RegisterZeroIndex ? Byte(srcB) : context.BitwiseOr(context.ShiftLeft(Byte(srcA), Const(8)), Byte(srcB)));
        }

        // SM86 FRND.F64. Keep the two binary64 words intact on hosts without FP64.
        public static void AFrnd64(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int mode = x.Bits(78, 80);
            static bool Pair(int r) => (r & 1) == 0 && r + 1 < RegisterConsts.RegisterZeroIndex;

            bool valid = x.Form switch
            {
                1 => (Pair(x.Rb) || x.Rb == RegisterConsts.RegisterZeroIndex) && x.Bits(40, 64) == 0,
                5 => x.Bits(32, 41) == 0 && x.Bits(59, 64) == 0,
                _ => false,
            };

            if (!valid || !Pair(x.Rd) || x.Ra != 0 || x.Bits(64, 78) != 3 << 11 || x.Bits(80, 105) != 3 << 4)
            {
                AConvertWide(context, x, "FRND.F64 operand");
                return;
            }

            ASrc src = AOne(context, x, neg: false, abs: false);
            AFrndDouble(context, x, AGet(context, src), AGetHigh(context, src));
        }

        private static void AFrndDouble(EmitterContext context, AmpereOp x, Operand lo, Operand hi)
        {
            int mode = x.Bits(78, 80);
            Operand sign = context.BitwiseAnd(hi, Const(int.MinValue));
            Operand mag = context.BitwiseAnd(hi, Const(int.MaxValue));
            Operand exponent = context.ShiftRightU32(mag, Const(20));

            // For 1 <= |x| < 2^52 the guard bit is in position 0..51 of the fraction.
            // Work in its word and clear every less significant bit, including the guard.
            Operand index = context.ISubtract(Const(1074), exponent);
            Operand upper = context.ICompareGreater(index, Const(31));
            Operand word = context.ConditionalSelect(upper, hi, lo);
            Operand guard = context.ShiftLeft(Const(1), context.BitwiseAnd(index, Const(31)));
            Operand unit = context.ShiftLeft(guard, Const(1));
            Operand mask = context.ISubtract(unit, Const(1));
            Operand sum = word;
            Operand small = sign;

            if (mode == 0)
            {
                // Add just below half a unit, plus one if the retained integer is odd
                // or the lower word breaks a tie. At index 31 the odd bit is in hi.
                Operand odd = context.BitwiseAnd(word, unit);
                Operand crossing = context.ConditionalSelect(context.ICompareEqual(index, Const(31)),
                    context.BitwiseAnd(hi, Const(1)), Const(0));
                Operand sticky = context.BitwiseOr(odd, context.ConditionalSelect(upper, lo, crossing));
                Operand bias = context.ConditionalSelect(context.ICompareEqual(sticky, Const(0)), Const(-1), Const(0));
                sum = context.IAdd(word, context.IAdd(guard, bias));

                Operand aboveHalf = context.BitwiseOr(context.ICompareGreater(mag, Const(0x3fe00000)),
                    context.BitwiseAnd(context.ICompareEqual(mag, Const(0x3fe00000)), context.ICompareNotEqual(lo, Const(0))));
                small = context.BitwiseOr(sign, context.ConditionalSelect(aboveHalf, Const(0x3ff00000), Const(0)));
            }
            else if (mode is 1 or 2)
            {
                // Floor increases the magnitude of negative fractions, ceiling of positive ones.
                Operand increase = mode == 1 ? context.ICompareLess(hi, Const(0)) : context.ICompareGreater(hi, Const(-1));
                Operand sticky = context.BitwiseAnd(upper, context.ICompareNotEqual(lo, Const(0)));
                Operand bias = context.ConditionalSelect(sticky, unit, mask);
                sum = context.IAdd(word, context.ConditionalSelect(increase, bias, Const(0)));

                Operand nonzero = context.ICompareNotEqual(context.BitwiseOr(mag, lo), Const(0));
                int one = mode == 1 ? unchecked((int)0xbff00000) : 0x3ff00000;
                small = context.ConditionalSelect(context.BitwiseAnd(increase, nonzero), Const(one), sign);
            }

            Operand rounded = context.BitwiseAnd(sum, context.BitwiseNot(mask));
            Operand carry = mode == 3 ? Const(0) : context.ConditionalSelect(context.ICompareLessUnsigned(sum, word), Const(1), Const(0));
            Operand low = context.ConditionalSelect(upper, Const(0), rounded);
            Operand high = context.ConditionalSelect(upper, rounded, context.IAdd(hi, carry));

            // Below one, preserve the sign even when rounding to zero. Already integral
            // values and infinities pass through. Quiet NaNs retain sign and payload.
            Operand tiny = context.ICompareLess(exponent, Const(1023));
            Operand large = context.ICompareGreater(exponent, Const(1074));
            Operand payload = context.BitwiseOr(context.BitwiseAnd(mag, Const(0xfffff)), lo);
            Operand nan = context.BitwiseAnd(context.ICompareEqual(exponent, Const(2047)), context.ICompareNotEqual(payload, Const(0)));
            Operand quiet = context.BitwiseOr(hi, context.ConditionalSelect(nan, Const(0x80000), Const(0)));
            low = context.ConditionalSelect(large, lo, low);
            high = context.ConditionalSelect(tiny, small, context.ConditionalSelect(large, quiet, high));

            context.Copy(Register(x.Rd, RegisterType.Gpr), low);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), high);
        }

        // FRND: a float rounded to an integer value (78..80: nearest even, floor, ceiling, truncation).
        // FRND.F16 (both sizes 1): the half 60..62 selects, as F2F's, and the result in the low 16 bits. The rounding is done in 32 bits and packed: an integer value of a half's
        // range is a half (every half from 2^10 up is an integer, and an integer below 2^11 has 11 significant bits), so the pack is exact (PRAGMATA: 65 shaders)
        public static void AFrnd(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int size = x.Bits(84, 86);

            if (size is not (1 or 2) || x.Bits(75, 77) != size)
            {
                throw AFail(context, "FRND of a float that is neither 16-bit nor 32-bit, or to another size");
            }

            ASrc s = AOne(context, x);
            Operand src;

            if (size == 1)
            {
                src = AGet(context, s);
                src = context.FPAbsNeg(x.Bits(60, 62) is 1 or 3 ? context.UnpackHalf2x16High(src) : context.UnpackHalf2x16Low(src), s.Abs, s.Neg);
            }
            else
            {
                src = AFloat(context, s);
            }

            int mode = x.Bits(78, 80);
            Operand res = mode switch
            {
                0 => context.FPRound(src),
                1 => context.FPFloor(src),
                2 => context.FPCeiling(src),
                _ => context.FPTruncate(src),
            };

            // Only negative subnormals under floor and positive ones under ceiling can
            // round away from zero. The host may flush even when the guest does not.
            if (size == 2 && mode is 1 or 2 &&
                x.Ra == 0 && x.Bits(64, 78) == 2 << 11 && x.Bits(81, 105) == 2 << 3 &&
                ((x.Form == 1 && !s.IsZeroReg && x.Bits(40, 64) == 0) ||
                 (x.Form == 5 && x.Bits(32, 40) == 0 && x.Bits(59, 64) == 0)))
            {
                if (x.Bit(80))
                {
                    Operand zero = Const(mode == 1 ? int.MinValue : 0);
                    Operand distance = mode == 1 ? context.BitwiseExclusiveOr(src, zero) : src;
                    res = context.ConditionalSelect(context.ICompareLessUnsigned(distance, Const(0x00800000)), zero, res);
                }
                else
                {
                    // Subtract the first subnormal of the required sign. Unsigned comparison
                    // excludes both signed zeros and stops before the smallest normal.
                    Operand distance = context.IAdd(src, Const(mode == 1 ? int.MaxValue : -1));
                    Operand subnormal = context.ICompareLessUnsigned(distance, Const(0x007fffff));
                    res = context.ConditionalSelect(subnormal, ConstF(mode == 1 ? -1f : 1f), res);
                }
            }

            ASet(context, x, size == 1 ? context.PackHalf2x16(res, ConstF(0f)) : res);
        }

        // Narrow the binary64 pair with 32-bit integer operations so tiny results survive host FTZ.
        private static void AF2fNarrow(EmitterContext context, AmpereOp x)
        {
            int rounding = x.Bits(78, 80);
            bool valid = x.Form switch
            {
                1 => (x.Rb == RegisterConsts.RegisterZeroIndex || ((x.Rb & 1) == 0 && x.Rb <= 252)) &&
                     x.Bits(40, 62) == 0,
                5 => x.Bits(32, 41) == 0 && x.Bits(59, 64) == 0,
                _ => false,
            };

            if (!valid || x.Ra != 0 || rounding is not (0 or 3) || x.Bits(64, 75) != 0 ||
                x.Bit(77) || x.Bits(80, 84) != 0 || x.Bits(86, 105) != 0)
            {
                AConvertWide(context, x, "F2F.F32.F64 operand");
                return;
            }

            ASrc b = AOne(context, x);
            Operand low = AGet(context, b);
            Operand high = AGetHigh(context, b);
            Operand sign = b.Abs ? Const(0) : context.BitwiseAnd(high, Const(int.MinValue));
            sign = b.Neg ? context.BitwiseExclusiveOr(sign, Const(int.MinValue)) : sign;
            AF2fNarrow(context, x, low, high, sign);
        }

        private static void AF2fNarrow(EmitterContext context, AmpereOp x, Operand low, Operand high, Operand sign)
        {
            int rounding = x.Bits(78, 80);
            Operand exponent = context.BitfieldExtractU32(high, Const(20), Const(11));
            Operand upper = context.BitwiseAnd(high, Const(0xfffff));
            Operand window = context.BitwiseOr(context.ShiftLeft(upper, Const(4)), context.ShiftRightU32(low, Const(28)));
            Operand fraction = context.ShiftRightU32(window, Const(1));

            // Keep the implicit leading one. For a subnormal result, shift it into the fraction.
            Operand shift = context.IClampS32(context.ISubtract(Const(897), exponent), Const(0), Const(25));
            Operand retained;
            if (rounding == 0)
            {
                // Keep one extra guard bit. All discarded bits and the retained LSB break ties.
                Operand extended = context.BitwiseOr(window, Const(0x1000000));
                Operand shifted = context.ShiftRightU32(extended, shift);
                Operand mask = context.ISubtract(context.ShiftLeft(Const(1), shift), Const(1));
                Operand sticky = context.BitwiseOr(context.BitwiseAnd(extended, mask), context.BitwiseAnd(low, Const(0x0fffffff)));
                retained = context.ShiftRightU32(shifted, Const(1));
                Operand oddOrSticky = context.BitwiseOr(context.BitwiseAnd(retained, Const(1)), sticky);
                Operand guard = context.BitwiseAnd(shifted, Const(1));
                retained = context.IAdd(retained, context.ConditionalSelect(context.ICompareNotEqual(oddOrSticky, Const(0)), guard, Const(0)));
            }
            else
            {
                retained = context.ShiftRightU32(context.BitwiseOr(fraction, Const(0x800000)), shift);
            }

            // Down and up: truncation, then one step away from zero when anything was dropped from a value of the sign they point to
            Operand away = rounding switch
            {
                1 => context.ICompareNotEqual(sign, Const(0)),
                2 => context.ICompareEqual(sign, Const(0)),
                _ => null,
            };

            if (away != null)
            {
                Operand full = context.BitwiseOr(window, Const(0x1000000));
                Operand below = context.BitwiseAnd(full, context.ISubtract(context.ShiftLeft(Const(2), shift), Const(1)));
                Operand some = context.ICompareNotEqual(context.BitwiseOr(context.BitwiseAnd(high, Const(int.MaxValue)), low), Const(0));
                Operand inexact = context.ICompareNotEqual(context.BitwiseOr(below, context.BitwiseAnd(low, Const(0x0fffffff))), Const(0));
                inexact = context.BitwiseAnd(context.BitwiseAnd(inexact, some), away);
                retained = context.IAdd(retained, context.ConditionalSelect(inexact, Const(1), Const(0)));
            }

            // The retained leading bit already contributes one to the biased exponent.
            Operand bias = context.IMaximumS32(context.ISubtract(exponent, Const(897)), Const(0));
            Operand result = context.IAdd(context.ShiftLeft(bias, Const(23)), retained);
            Operand infinity = Const(0x7f800000);
            Operand overflow = rounding == 0 ? infinity : away == null ? Const(0x7f7fffff) : context.ConditionalSelect(away, infinity, Const(0x7f7fffff));
            result = context.ConditionalSelect(context.ICompareGreater(exponent, Const(1150)), overflow, result);
            Operand special = context.ConditionalSelect(context.ICompareEqual(context.BitwiseOr(upper, low), Const(0)),
                infinity, context.BitwiseOr(fraction, Const(0x7fc00000)));
            result = context.ConditionalSelect(context.ICompareEqual(exponent, Const(2047)), special, result);
            ASet(context, x, context.BitwiseOr(sign, result));
        }

        // SM86 F2F.F64.F32 writes a low/high pair without requiring host FP64.
        public static void AF2f64(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            if (x.Bits(84, 86) == 3 && x.Bits(75, 77) == 2)
            {
                AF2fNarrow(context, x);
                return;
            }

            if ((x.Rd & 1) != 0 || x.Rd > 252 || x.Ra != 0 || x.Form is not (1 or 5) ||
                (x.Form == 1 ? x.Bits(40, 62) != 0 : x.Bits(32, 40) != 0 || x.Bits(59, 64) != 0) ||
                x.Bits(64, 91) != ((3 << 11) | (2 << 20)) || x.Bits(91, 105) != 0)
            {
                AConvertWide(context, x, "F2F.F64.F32 operand");
                return;
            }

            ASrc b = AOne(context, x);
            (Operand low, Operand high) = HelperFunctionManager.WidenFloat32(context, AGet(context, b), b.Abs, b.Neg);
            context.Copy(Register(x.Rd, RegisterType.Gpr), low);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), high);
        }

        // F2F: between half, single and double precision (sizes as F2I); a half lands in the low 16 bits
        public static void AF2f(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            ASrc s = AOne(context, x);
            int srcSize = x.Bits(84, 86);
            int dstSize = x.Bits(75, 77);

            if (srcSize is < 1 or > 3 || dstSize is < 1 or > 3)
            {
                throw AFail(context, "F2F size");
            }

            Operand src = AGet(context, s);

            // Directed narrowing compares against the original float after writing Rd.
            if (srcSize == 2 && dstSize == 1 && x.Bits(78, 80) != 0 &&
                s.Kind == AKind.Reg && s.Value == x.Rd && !s.IsZeroReg)
            {
                src = context.Copy(src);
            }

            if (srcSize == 1)
            {
                src = x.Bits(60, 62) is 1 or 3 ? context.UnpackHalf2x16High(src) : context.UnpackHalf2x16Low(src);
                srcSize = 2;
            }
            else if (srcSize == 3)
            {
                src = context.PackDouble2x32(src, AGetHigh(context, s));
            }

            EmitF2F(context, (DstFmt)srcSize, (DstFmt)dstSize, 0, src, x.Rd, s.Abs, s.Neg, false);   // no Maxwell rounding (its .PASS reads as down for a half): 78..79 follow below

            // F2F.F16.F32 .RM / .RP / .RZ (78..79): the pack rounds to nearest; the half read back (exact in 32 bits) tells which side of the float it fell.
            // The read goes through a mask: the optimizer takes an unpack of a pack for the packed float itself (PropagatePack), which would skip the rounding
            int rnd = x.Bits(78, 80);

            if (srcSize == 2 && dstSize == 1 && rnd != 0 && x.Rd != RegisterConsts.RegisterZeroIndex)
            {
                Operand f = context.FPAbsNeg(src, s.Abs, s.Neg);
                Operand rd = Register(x.Rd, RegisterType.Gpr);
                Operand back = context.UnpackHalf2x16Low(context.BitwiseAnd(rd, Const(0xffff)));
                Operand res = ADirected(context, rnd, rd, context.FPCompareLess(f, back), context.FPCompareLess(back, f), context.FPCompareLess(f, ConstF(0f)));
                context.Copy(rd, res);
            }
        }

        // F2FP.F16.F32.PACK_AB Rd, a, b: a to the high half, b to the low one.
        // .MERGE_C (78): a is not read; b to the low half, the low half of c to the high one. The compiler builds a half pair in two steps, high component first: Pokemon Pokopia's 22,886
        // shaders have F2FP.MERGE_C Rd, RZ, c[3][word + 1], RZ then F2FP.MERGE_C Rd, RZ, c[3][word], Rd, with RZ in a every time (Mesa's NAK documents the same behaviour for OpF2FP)
        public static void AF2fp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            bool u = AUniform(context);
            bool merge = x.Bit(78);
            int rnd = x.Bits(79, 81);

            // UF2FP states its sizes, half (75..77) from single (84..86). .H1 (72) belongs to .MERGE_C, which has no uniform form in the references
            if (u ? merge || x.Bit(72) || x.Bits(75, 77) != 1 || x.Bits(84, 86) != 2 : x.Bit(72) && !merge)
            {
                throw AFail(context, "F2FP form");
            }

            // .RELU (75) and .BF16 (76) of the register form
            bool relu = !u && x.Bit(75), brain = !u && x.Bit(76);

            if (merge && (relu || brain) || brain && rnd is 1 or 2)
            {
                throw AFail(context, "F2FP form");
            }

            (ASrc a, ASrc b) = ASecond(context, x, u, abs: false);

            if (relu || brain)
            {
                Operand[] halves = new Operand[2];

                for (int i = 0; i < 2; i++)
                {
                    Operand f = AFloat(context, i == 0 ? b : a);
                    f = relu ? ARelu(context, f) : f;
                    halves[i] = brain ? APackBrain(context, f, rnd == 3) : context.BitwiseAnd(APackHalf(context, f, rnd), Const(0xffff));
                    halves[i] = context.ConditionalSelect(context.IsNan(f, Instruction.FP32), Const(0x7fff), halves[i]);
                }

                ASet(context, x, context.BitwiseOr(context.ShiftLeft(halves[1], Const(16)), halves[0]));
                return;
            }

            if (!merge && rnd == 0)
            {
                ASet(context, x, context.PackHalf2x16(AFloat(context, b), AFloat(context, a)), u);
                return;
            }

            Operand low = APackHalf(context, AFloat(context, b), rnd);
            Operand high = !merge ? context.ShiftLeft(APackHalf(context, AFloat(context, a), rnd), Const(16))
                : x.Bit(72) ? context.BitwiseAnd(AGpr(x.Rc), Const(unchecked((int)0xffff0000)))
                : context.ShiftLeft(AGpr(x.Rc), Const(16));

            ASet(context, x, context.BitwiseOr(high, low), u);
        }

        // Everything below zero, and -0, to 0. A NaN stays one, which a maximum with zero would lose
        private static Operand ARelu(EmitterContext context, Operand f) =>
            context.ConditionalSelect(context.BitwiseOr(context.FPCompareLess(f, ConstF(0f)), context.ICompareEqual(f, Const(int.MinValue))), ConstF(0f), f);

        // A float as a BF16, its high half: rounded to the nearest (even), or cut off
        private static Operand APackBrain(EmitterContext context, Operand f, bool towardZero)
        {
            Operand odd = context.BitfieldExtractU32(f, Const(16), Const(1));

            return context.ShiftRightU32(towardZero ? f : context.IAdd(f, context.IAdd(odd, Const(0x7fff))), Const(16));
        }

        // A float as a half in the low 16 bits, rounded as 78..79 of F2F ask. The read back goes through a mask: the optimizer takes an unpack of a pack for the packed float itself
        private static Operand APackHalf(EmitterContext context, Operand f, int rnd)
        {
            Operand half = context.PackHalf2x16(f, ConstF(0f));

            if (rnd == 0)
            {
                return half;
            }

            Operand back = context.UnpackHalf2x16Low(context.BitwiseAnd(half, Const(0xffff)));

            return ADirected(context, rnd, half, context.FPCompareLess(f, back), context.FPCompareLess(back, f), context.FPCompareLess(f, ConstF(0f)));
        }

        // ---- packed halves ----

        // A half-pair operand's two lanes after its swizzle (0 as is, 1 .F32: the 32-bit float itself in both lanes, 2 low twice, 3 high twice), abs / neg applied.
        // A constant has its swizzle too (bits 60..61 in the 32 slot, nvdisasm: c[0x0] [0x168].H0_H0); only an immediate has none (those bits are its own)
        private static Operand[] AHalfLanes(EmitterContext context, ASrc s, int swizzle)
        {
            Operand v = AGet(context, s);
            Operand lo, hi;

            if (s.Kind == AKind.Imm || swizzle == 0)
            {
                lo = context.UnpackHalf2x16Low(v);
                hi = context.UnpackHalf2x16High(v);
            }
            else if (swizzle == 1)
            {
                lo = hi = v;
            }
            else if (swizzle == 3)
            {
                lo = hi = context.UnpackHalf2x16High(v);
            }
            else
            {
                lo = hi = context.UnpackHalf2x16Low(v);
            }

            return [context.FPAbsNeg(lo, s.Abs, s.Neg), context.FPAbsNeg(hi, s.Abs, s.Neg)];
        }

        // The swizzle fields: A 74..76, B (in the 32 slot) 60..62, C (in the 64 slot) 81..83. Half-pair ops keep A's abs / neg at 73 / 72, C's at 83 / 84.
        private static (Operand[] A, Operand[] B, Operand[] C) AHalfSrcs(EmitterContext context, AmpereOp x)
        {
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, abs: false, neg: false);

            a = a.WithMods(x.Bit(72), x.Bit(73));
            bool bIn32 = x.Form is 1 or 4 or 5 or 6;
            ASrc slot32 = bIn32 ? b : c;
            ASrc slot64 = bIn32 ? c : b;
            // An immediate has no modifiers: bits 62 and 63 are its own, and they would flip the sign of a negative constant
            slot32 = slot32.Kind == AKind.Imm ? slot32 : slot32.WithMods(x.Bit(63), x.Bit(62));
            slot64 = slot64.WithMods(x.Bit(84), x.Bit(83));

            Operand[] ha = AHalfLanes(context, a, x.Bits(74, 76));
            Operand[] h32 = AHalfLanes(context, slot32, x.Bits(60, 62));
            Operand[] h64 = AHalfLanes(context, slot64, x.Bits(81, 83));

            return bIn32 ? (ha, h32, h64) : (ha, h64, h32);
        }

        // The sources of a two-source half-pair operation, as ASecond: the second is B in forms 1, 4, 5, 6 and C in forms 2, 3, 7, where B would be the unused register field at 64.
        // Pokemon Pokopia's bilateral blur steps its loop with HADD2 Rd, Rd, imm: reading that field instead stepped by the bits of whatever R0 held, and hung the GPU
        private static (Operand[] A, Operand[] B) AHalfSecond(EmitterContext context, AmpereOp x)
        {
            (Operand[] a, Operand[] b, Operand[] c) = AHalfSrcs(context, x);

            return (a, x.Form is 1 or 4 or 5 or 6 ? b : c);
        }

        // The result: two halves packed, or with .F32 (78) the low lane as one float. HFMA2 / HMUL2 (sm_86): .RELU (79) clamps at zero; .BF16_V2 (85)
        // is not handled.
        private static void AHalfResult(EmitterContext context, AmpereOp x, Operand lo, Operand hi)
        {
            bool sat = x.Bit(77);

            if (x.Bit(85))
            {
                throw AFail(context, "BF16 half pair");
            }

            if (x.Bit(79) && (x.Opcode & 0x1ff) is 0x031 or 0x032 or 0x035)
            {
                lo = ARelu(context, lo);
                hi = ARelu(context, hi);
            }

            if (x.Bit(78))
            {
                ASet(context, x, context.FPSaturate(lo, sat));
                return;
            }

            ASet(context, x, AHalfFtzResult(context, x, context.PackHalf2x16(context.FPSaturate(lo, sat), context.FPSaturate(hi, sat))));
        }

        // .FTZ (80): a denormal half of the result becomes a zero with its sign
        private static Operand AHalfFtzResult(EmitterContext context, AmpereOp x, Operand res)
        {
            if (!x.Bit(80))
            {
                return res;
            }

            Operand low = context.ConditionalSelect(context.ICompareEqual(context.BitwiseAnd(res, Const(0x7c00)), Const(0)), Const(0x03ff), Const(0));
            Operand high = context.ConditionalSelect(context.ICompareEqual(context.BitwiseAnd(res, Const(0x7c000000)), Const(0)), Const(0x03ff0000), Const(0));

            return context.BitwiseAnd(res, context.BitwiseNot(context.BitwiseOr(low, high)));
        }

        public static void AHadd2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand[] a, Operand[] b) = AHalfFtz(context, x, AHalfSecond(context, x), keepSign: true);

            AHalfResult(context, x, context.FPAdd(a[0], b[0]), context.FPAdd(a[1], b[1]));
        }

        public static void AHmul2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand[] a, Operand[] b) = AHalfFtz(context, x, AHalfSecond(context, x), keepSign: true);

            Operand Lane(int i) => EmitFmz(context, x.Bit(76), a[i], b[i], context.FPMultiply(a[i], b[i]), ConstF(0));

            AHalfResult(context, x, Lane(0), Lane(1));
        }

        public static void AHfma2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand[] a, Operand[] b, Operand[] c) = AHalfSrcs(context, x);
            (a, b) = AHalfFtz(context, x, (a, b), keepSign: true);
            (c, _) = AHalfFtz(context, x, (c, c), keepSign: true);

            // .H0_NH1 (86), named high lane first: the high lane reads B's low half, the low lane B's high half negated (a rotation by 90 degrees, what cross products and 2D rotations need).
            // Pokemon Pokopia's sun shadow mask crosses its two lanes without it (the shadow against the cloud map rather than the cascade fade), which lights cave floors and drops cloud shadows
            if (x.Bit(86))
            {
                b = [context.FPNegate(b[1]), b[0]];
            }

            Operand Lane(int i) => EmitFmz(context, x.Bit(76), a[i], b[i], context.FPFusedMultiplyAdd(a[i], b[i], c[i]), c[i]);

            AHalfResult(context, x, Lane(0), Lane(1));
        }

        // ---- moves ----

        public static void AMov(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            ASet(context, x, AGet(context, AOne(context, x, neg: false, abs: false)));
        }

        // UMOV URd, imm (form 4) or URb (form 6)
        public static void AUMov(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            Operand src = x.Form == 4 ? Const((int)x.Imm32) : Register(x.Bits(32, 38), RegisterType.Uniform);

            ASet(context, x, src, uniform: true);
        }

        // R2UR URd, Ra
        public static void AR2ur(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            ASet(context, x, Register(x.Ra, RegisterType.Gpr), uniform: true);
        }

        public static void ASel(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b) = ASecond(context, x, u, neg: false, abs: false);

            ASet(context, x, context.ConditionalSelect(APred(context, x, 87, 90, u), AGet(context, a), AGet(context, b)), u);
        }

        // CS2R Rd, SR (72..80; 255 = zero), .64 (80) two registers
        public static void ACs2r(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int sr = x.Bits(72, 80);

            for (int k = 0; k < (x.Bit(80) ? 2 : 1); k++)
            {
                if (x.Rd + k >= RegisterConsts.RegisterZeroIndex)
                {
                    break;
                }

                context.Copy(Register(x.Rd + k, RegisterType.Gpr), sr == 255 ? Const(0) : EmitSReg(context, (SReg)(sr + k)));
            }
        }

        // S2R Rd, SR / S2UR URd, SR (72..80)
        public static void AS2r(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            ASet(context, x, EmitSReg(context, (SReg)x.Bits(72, 80)), AUniform(context));
        }

        // ULDC URd, c[bank][offset] (0xab9) or c[bank][URa + offset] (0xabb, URa at 24..30): a byte, short, word or word pair (size 73..76)
        public static void AUldc(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Opcode == 0xab9 && x.Bit(91))
            {
                // ULDC URd, cx[URa][offset]: URa (at 24, where the indexed form has its index) holds a bindless constant buffer's handle (ABindlessConstant)
                int size = x.Bits(73, 76);

                if (size > 5)
                {
                    throw AFail(context, $"constant load size {size}");
                }

                int offset = (int)x.SignedField(38, 54);
                int rd = ARd(x, uniform: true);

                if (rd < RegisterConsts.UniformZeroIndex)
                {
                    int ur = x.Bits(24, 30);
                    Operand low = ABindlessConstant(context, ur, Const(0), offset & ~3);

                    if (size < 4)
                    {
                        low = ExtractSmallInt(context, (LsSize)size, Const((offset & 3) * 8), low);
                    }

                    // Both words use the original handle even when URd overlaps URa.
                    Operand high = size == 5 && rd + 1 < RegisterConsts.UniformZeroIndex
                        ? ABindlessConstant(context, ur, Const(0), (offset & ~3) + 4)
                        : null;

                    context.Copy(ADestReg(rd, uniform: true), low);

                    if (high != null)
                    {
                        context.Copy(ADestReg(rd + 1, uniform: true), high);
                    }
                }

                return;
            }

            if (x.Opcode == 0xabb)
            {
                (int bank, int offset) = AIndexedBank(context, x.Bits(54, 59), (int)x.SignedField(38, 54));
                ALoadConstant(context, x, bank, Register(x.Bits(24, 30), RegisterType.Uniform), offset, uniform: true);
            }
            else
            {
                (int bank, int offset) = AMapC0(context, x.Bits(54, 59), (int)x.SignedField(38, 54));
                ALoadConstant(context, x, bank, Const(0), offset, uniform: true);
            }
        }

        // LDC Rd, cx[URa][Rb + offset] (0x582): URa (at 24, where LDC has Ra) holds a bindless constant buffer's handle, Rb (at 64) the index; a byte, short, word or word
        // pair (size 73..76) read through ABindlessConstant. PRAGMATA's pixel shaders read a material's parameters so, from a handle they load with LDG.64 (19 of 116 failures
        // in a sample of its shaders were this instruction)
        public static void ALdcBindless(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int size = x.Bits(73, 76);

            if (!x.Bit(91) || size > 5)
            {
                throw AFail(context, $"0x582 form (bindless bit {(x.Bit(91) ? 1 : 0)}, size {size})");
            }

            int rb = x.Bits(64, 72);
            int displacement = (int)x.SignedField(38, 54);
            bool literal = rb == RegisterConsts.RegisterZeroIndex;
            Operand addr = literal ? Const(displacement) : context.IAdd(Register(rb, RegisterType.Gpr), Const(displacement));
            // An aligned displacement stays apart from the index, so that the reads of one buffer at one index share their base address
            bool aligned = !literal && (displacement & 3) == 0;
            Operand word = literal ? Const(displacement & ~3) : context.BitwiseAnd(aligned ? Register(rb, RegisterType.Gpr) : addr, Const(~3));

            for (int k = 0; k < (size == 5 ? 2 : 1) && x.Rd + k < RegisterConsts.RegisterZeroIndex; k++)
            {
                Operand value = ABindlessConstant(context, x.Bits(24, 30), word, (aligned ? displacement : 0) + 4 * k);

                if (size < 4)
                {
                    value = ExtractSmallInt(context, (LsSize)size, GetBitOffset(context, addr), value);
                }

                context.Copy(Register(x.Rd + k, RegisterType.Gpr), value);
            }
        }

        // LDC Rd, c[bank][Ra + offset]
        public static void ALdc(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            int mode = x.Bits(78, 80);

            if (x.Bit(91) || mode == 1)
            {
                throw AFail(context, "LDC with a bindless bank or the .IL address mode");
            }

            if (mode != 0)
            {
                // .IS / .ISL, as Maxwell's (InstEmitMemory.Ldc): the bank is the instruction's plus Ra's upper half, the offset Ra's lower half plus the instruction's.
                // Hyrule Warriors: Age of Imprisonment's vertex shader cc679c7b4d3e703c reads c[1][(vertex index % 5) * stride] this way, and its pixel shader
                // 059a0a910ff87a26 c[1][0x60 + R12 * scale]: the compiler adds 0x10000 to the offset. The bank is chosen at run time among the banks the shader
                // can reach (ARuntimeBanks); a run-time bank 0 in a compute shader is not remapped (AMapC0).
                Operand ra = Register(x.Ra, RegisterType.Gpr);
                Operand slot = context.IAdd(Const(x.Bits(54, 59)), context.ShiftRightU32(ra, Const(16)));

                ALoadConstant(context, x, slot, context.BitwiseAnd(ra, Const(0xffff)), (int)x.SignedField(38, 54), uniform: false, ARuntimeBanks(context, x.Bits(54, 59)));
                return;
            }

            if (x.Ra == RegisterConsts.RegisterZeroIndex)
            {
                (int bank, int offset) = AMapC0(context, x.Bits(54, 59), (int)x.SignedField(38, 54));
                ALoadConstant(context, x, bank, Const(0), offset, uniform: false);
            }
            else
            {
                (int bank, int offset) = AIndexedBank(context, x.Bits(54, 59), (int)x.SignedField(38, 54));
                ALoadConstant(context, x, bank, Register(x.Ra, RegisterType.Gpr), offset, uniform: false);
            }
        }

        // An indexed constant read's bank and immediate offset: an NVN2 graphics stage's buffer bank moves to c[24] by its push block's base (AMapC0, AStageBlock)
        private static (int Bank, int Offset) AIndexedBank(EmitterContext context, int bank, int offset)
        {
            return bank > 24 ? (24, AStageBlock(context, bank) * 0x100 + offset) : (bank, offset);
        }

        private static void ALoadConstant(EmitterContext context, AmpereOp x, int bank, Operand index, int offset, bool uniform)
        {
            ALoadConstant(context, x, Const(bank), index, offset, uniform, null);
        }

        // The banks a run-time bank of LDC .IS can be: the shader's own constant segment (c1, which every shader has), the instruction's bank and every bank the
        // shader's other constant reads name. A bank outside them reads 0, as in Ryujinx's Maxwell path for an unbound one. c0 is left out: the host fills the
        // driver segment only at offsets known when the shader is built, and a shader indexing it at run time is not loaded (dmsh_build.py unfillable), which
        // took pixel shader 059a0a910ff87a26 (it reads c0 elsewhere) out with its indexed c1 read
        private static uint ARuntimeBanks(EmitterContext context, int bank)
        {
            uint banks = 1u << 1 | 1u << bank;

            foreach (DecodedFunction function in context.Program)
            {
                foreach (Block block in function.Blocks)
                {
                    foreach (InstOp op in block.OpCodes)
                    {
                        AmpereOp y = new(op);

                        if (AmpereTable.ReadsConstantBank(y) && !y.Bit(91))
                        {
                            banks |= 1u << AMapC0(context, y.Bits(54, 59), (int)y.SignedField(38, 54)).Bank;
                        }
                    }
                }
            }

            return banks & ~1u;
        }

        // slot: a constant bank, or one chosen at run time among banks (EmitLoadConstant)
        private static void ALoadConstant(EmitterContext context, AmpereOp x, Operand slot, Operand index, int offset, bool uniform, uint? banks)
        {
            int size = x.Bits(73, 76);

            if (size > 5)
            {
                throw AFail(context, $"constant load size {size}");
            }

            Operand addr = context.IAdd(index, Const(offset));
            Operand wordOffset = context.ShiftRightU32(addr, Const(2));
            int rd = ARd(x, uniform);
            int zero = uniform ? RegisterConsts.UniformZeroIndex : RegisterConsts.RegisterZeroIndex;

            for (int k = 0; k < (size == 5 ? 2 : 1) && rd + k < zero; k++)
            {
                Operand value = EmitLoadConstant(context, slot, context.IAdd(wordOffset, Const(k)), banks);

                if (size < 4)
                {
                    value = ExtractSmallInt(context, (LsSize)size, GetBitOffset(context, addr), value);
                }

                context.Copy(ADestReg(rd + k, uniform), value);
            }
        }

        public static void AFswzadd(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            // Maxwell keeps the first pixel's two bits lowest, Volta and later keep them highest.
            int mask = x.Bits(38, 40) | x.Bits(36, 38) << 2 | x.Bits(34, 36) << 4 | x.Bits(32, 34) << 6;

            ASet(context, x, context.FPSwizzleAdd(Register(x.Ra, RegisterType.Gpr), Register(x.Rc, RegisterType.Gpr), mask));
        }

        // ---- integer ----

        // ISETP / UISETP Pd0, Pd1, a, b, P: as FSETP with an integer comparison (76..79, signed 73). .EX (72): the high words of a 64-bit comparison, whose
        // low words' result is the predicate at 68..71.
        public static void AIsetp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b) = ASecond(context, x, u, neg: false, abs: false);

            IComp cmpOp = (IComp)x.Bits(76, 79);
            bool signed = x.Bit(73);
            Operand srcA = AGet(context, a);
            Operand srcB = AGet(context, b);
            Operand cmp;

            if (x.Bit(72))
            {
                Operand low = APred(context, x, 68, 71, u);
                Operand eq = context.ICompareEqual(srcA, srcB);

                cmp = cmpOp switch
                {
                    IComp.F => Const(IrConsts.False),
                    IComp.T => Const(IrConsts.True),
                    IComp.Eq => context.BitwiseAnd(eq, low),
                    IComp.Ne => context.BitwiseOr(context.ICompareNotEqual(srcA, srcB), low),
                    IComp.Lt or IComp.Le => context.BitwiseOr(GetIntComparison(context, IComp.Lt, srcA, srcB, signed), context.BitwiseAnd(eq, low)),
                    _ => context.BitwiseOr(GetIntComparison(context, IComp.Gt, srcA, srcB, signed), context.BitwiseAnd(eq, low)),
                };
            }
            else
            {
                cmp = GetIntComparison(context, cmpOp, srcA, srcB, signed);
            }

            Operand p = APred(context, x, 87, 90, u);
            BoolOp bop = (BoolOp)x.Bits(74, 76);

            ASetPredPair(context, x, GetPredLogicalOp(context, bop, cmp, p), GetPredLogicalOp(context, bop, context.BitwiseNot(cmp), p), u);
        }

        // The two predicate results of a SETP (FSETP, ISETP and the like): Pd0 (81..84) and Pd1 (84..87), both computed (the callers' arguments) before either is
        // written. A predicate register is read where an operation uses it, so computing Pd1 after writing Pd0 gave it the new value when Pd0 is the accumulator P
        // (ISETP.GE.AND P0, P1, R2, R3, P0: Pd1 = !cmp AND the new P0, not the P0 given), as PLOP3 already does. Found by uncraftablexd's offline per-instruction tester
        // against Mesa NAK's OpISetP::fold (PR #1800): 3 to 69 of 128 cases wrong per such encoding
        private static void ASetPredPair(EmitterContext context, AmpereOp x, Operand r0, Operand r1, bool uniform = false)
        {
            ASetPred(context, x.Bits(81, 84), r0, uniform);
            ASetPred(context, x.Bits(84, 87), r1, uniform);
        }

        // nxnative: 0x80d, as upstream nxnative has it (seedds/nxnative, "Kirby and the Forgotten Land Switch 2 Edition plays on the Mac", PR #2549): what the compiler puts at the end of a
        // vertex shader's position (Kirby Air Riders' 6,319 vertex shaders upstream; 9,778 of Kirby and the Forgotten Land's Switch 2 Edition shaders here), its meaning inferred from what
        // surrounds it. Before it, FSETP sets P0..P5 where x, y or z lies beyond +/- w times the two system registers 30 and 31, which no other instruction reads: a guard band test. Then
        // this twice: immediate 0xc4321111 with no predicate result, then immediate 0x80000000 whose result is the guard of an EXIT before the shader writes the position and its other
        // outputs. So a vertex is dropped early when the GPU knows its primitive cannot be seen. How it knows is not known, so the host never drops one: the result is false, the vertex
        // writes its outputs, and clipping does the rest, as for a shader without this. Any other form stops the shader.
        public static void AGuardCull(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            uint imm = (uint)x.Imm32;
            int pd = x.Bits(81, 84), pd2 = x.Bits(84, 87), ps = x.Bits(87, 90), cmp = x.Bits(76, 79);
            bool plain = pd2 == RegisterConsts.PredicateTrueIndex && ps == RegisterConsts.PredicateTrueIndex;

            // With no predicate result it writes nothing the shader can read: PRAGMATA's shaders have it with immediate 0x80000007 (8 of 116 failures in a sample of them)
            if (plain && pd == RegisterConsts.PredicateTrueIndex)
            {
                return;
            }

            if (!plain || context.TranslatorContext.Definitions.Stage != ShaderStage.Vertex || !(imm == 0x80000000 && cmp == 6))
            {
                throw AFail(context, "a 0x80d not of the guard band cull");
            }

            ASetPred(context, pd, Const(IrConsts.False), false);
        }

        // IADD3 Rd, Pc0, Pc1, a, b, c: a + b + c. A negated source is its two's complement; with .X (74) its bitwise not, and the carry predicates (87..90,
        // 77..80) are added. The carries out of the 32-bit sum go to the predicates at 81..84 (the first) and 84..87 (the second).
        public static void AIadd3(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, abs: false);
            bool ex = x.Bit(74);

            Operand[] terms = new Operand[5];
            int n = 0;
            int plusOne = 0;

            foreach (ASrc s in new[] { a, b, c })
            {
                Operand v = AGet(context, s);

                if (s.Neg)
                {
                    v = context.BitwiseNot(v);

                    if (!ex)
                    {
                        plusOne++;
                    }
                }

                terms[n++] = v;
            }

            if (ex)
            {
                foreach ((int lo, int notBit) in new[] { (87, 90), (77, 80) })
                {
                    if (x.Bits(lo, lo + 3) == RegisterConsts.PredicateTrueIndex && x.Bit(notBit))
                    {
                        continue;
                    }

                    terms[n++] = context.ConditionalSelect(APred(context, x, lo, notBit, u), Const(1), Const(0));
                }
            }

            if (plusOne != 0)
            {
                terms[n++] = Const(plusOne);
            }

            int o0 = x.Bits(81, 84);
            int o1 = x.Bits(84, 87);
            bool carries = o0 != RegisterConsts.PredicateTrueIndex || o1 != RegisterConsts.PredicateTrueIndex;

            Operand sum = terms[0];
            Operand carryCount = Const(0);

            for (int i = 1; i < n; i++)
            {
                Operand next = context.IAdd(sum, terms[i]);

                if (carries)
                {
                    carryCount = context.IAdd(carryCount, context.ConditionalSelect(context.ICompareLessUnsigned(next, sum), Const(1), Const(0)));
                }

                sum = next;
            }

            ASet(context, x, sum, u);

            if (carries)
            {
                // The first predicate is sum >= 2^32, the second sum >= 2 * 2^32 (Mesa NAK's OpIAdd3 fold, checked on hardware): the IADD3.X of the
                // high word adds both, so a carry of 2 must set both, not only the second
                ASetPred(context, o0, context.ICompareNotEqual(carryCount, Const(0)), u);
                ASetPred(context, o1, context.ICompareLessUnsigned(Const(1), carryCount), u);
            }
        }

        // IMAD's carry in (.X, bit 74, from the predicate at 87..90), 1 or 0; null without one. As IADD3.X: with it a negated addend is its bitwise not, as the compiler subtracts across words
        // (Fire Emblem Fortune's Weave's 64-bit division: R6 = RZ * RZ + ~R7 + P0. Dropped, the division gave 2 for 340 / 1)
        private static Operand AImadCarryIn(EmitterContext context, AmpereOp x, bool u = false)
        {
            if (!x.Bit(74) || (x.Bits(87, 90) == RegisterConsts.PredicateTrueIndex && x.Bit(90)))
            {
                return null;
            }

            return context.ConditionalSelect(APred(context, x, 87, 90, u), Const(1), Const(0));
        }

        public static void AVabsdiff4(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            // Only full unsigned byte lanes with RZ as the merge word or accumulator.
            if (x.Bits(40, 64) != 0 || x.Rc != RegisterConsts.RegisterZeroIndex ||
                x.Bits(72, 75) != 0 || x.Bits(76, 105) != (7 << 5))
            {
                throw AFail(context, "VABSDIFF4 modifier");
            }

            Operand a = Register(x.Ra, RegisterType.Gpr);
            Operand b = Register(x.Rb, RegisterType.Gpr);
            bool accumulate = x.Bit(75);

            Operand Difference(int offset)
            {
                Operand lhs = context.BitfieldExtractU32(a, Const(offset), Const(8));
                Operand rhs = context.BitfieldExtractU32(b, Const(offset), Const(8));
                return context.IAbsolute(context.ISubtract(lhs, rhs));
            }

            Operand result = Difference(0);
            for (int offset = 8; offset < 32; offset += 8)
            {
                Operand diff = Difference(offset);
                result = accumulate ? context.IAdd(result, diff)
                                    : context.BitwiseOr(result, context.ShiftLeft(diff, Const(offset)));
            }

            ASet(context, x, result);
        }

        // Bit 76 selects IDP.2A, bit 77 its .H1 (seedds' decoding, nxnative, MIT, recorded on SM87).
        // For IDP.4A, bit 91 selects a handle in form 5 or a uniform word in form 6.
        public static void AIdp(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool invalidB = x.Form switch
            {
                1 => x.Bit(91) || x.Bits(40, 64) != 0,
                4 => x.Bit(91),
                5 when x.Bit(91) => x.Bits(38, 40) != 0 || x.Bits(54, 64) != 0,
                5 => x.Bits(32, 38) != 0 || x.Bits(59, 64) != 0,
                6 => !x.Bit(91) || x.Bits(38, 64) != 0,
                _ => true,
            };
            // 77, with .2A only: B's high two bytes (.H1) instead of its low two
            if (invalidB || x.Bit(72) || x.Bit(75) || (x.Bit(77) && !x.Bit(76)) || x.Bits(78, 91) != 0 ||
                x.Bits(92, 105) != 0)
            {
                throw AFail(context, "IDP modifier");
            }

            Operand a = Register(x.Ra, RegisterType.Gpr);
            Operand b = AGet(context, AOne(context, x, neg: false, abs: false));
            Operand sum = Register(x.Rc, RegisterType.Gpr);
            bool signedA = x.Bit(73);
            bool signedB = x.Bit(74);
            int width = x.Bit(76) ? 16 : 8;
            int first = x.Bit(77) ? 2 : 0;

            Operand Lane(Operand value, int i, int bits, bool signed)
            {
                Operand offset = Const(i * bits);
                return signed ? context.BitfieldExtractS32(value, offset, Const(bits))
                              : context.BitfieldExtractU32(value, offset, Const(bits));
            }

            for (int i = 0; i < 32 / width; i++)
            {
                Operand product = context.IMultiply(Lane(a, i, width, signedA), Lane(b, first + i, 8, signedB));
                sum = context.IAdd(sum, product);
            }

            ASet(context, x, sum);
        }

        // IMAD's sources: only C has a negation (75 where C is the 64-slot register, forms 1, 4, 5, 6; 63 where it is the immediate, constant or uniform register, forms 2, 3, 7).
        // The other slot's bit is no modifier of B: nvdisasm prints IMAD R4, R8, R9, R10 with bit 63 set in form 1, and IMAD R4, R8, R9, UR4 with bit 75 set in form 7 (Mesa NAK's OpIMad
        // takes no source modifiers at all). Negating B there made a * -b (found by uncraftablexd's per-instruction tester, PR #1800)
        private static (ASrc A, ASrc B, ASrc C) AImadSrcs(EmitterContext context, AmpereOp x, bool u = false)
        {
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, abs: false);

            return (a.WithMods(false, false), b.WithMods(false, false), c);
        }

        // IMAD Rd, a, b, c: the low word of a * b + c (C may be negated)
        public static void AImad(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AImadSrcs(context, x, u);

            if (x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex)
            {
                throw AFail(context, "IMAD predicate output");
            }

            Operand res = context.IMultiply(AGet(context, a), AInt(context, b));

            if (x.Bit(74) && c.Neg)
            {
                res = context.IAdd(res, context.BitwiseNot(AGet(context, c)));
            }
            else if (!c.IsZeroReg)
            {
                res = context.IAdd(res, AInt(context, c));
            }

            Operand carryIn = AImadCarryIn(context, x, u);

            if (carryIn != null)
            {
                res = context.IAdd(res, carryIn);
            }

            ASet(context, x, res, u);
        }

        // The addend pair of IMAD.WIDE and IMAD.HI. Negated it is the pair's bitwise not under .X (74), as IMAD's, else its 64-bit negation. The carry out of adding a negation is that of
        // adding the not and then 1, which only a zero addend tells apart from adding the negation; that one is refused
        private static (Operand Low, Operand High) AImadAddend(EmitterContext context, AmpereOp x, ASrc c)
        {
            Operand low = AGet(context, c);
            Operand high = AGetHigh(context, c);

            if (!c.Neg)
            {
                return (low, high);
            }

            if (x.Bit(74))
            {
                return (context.BitwiseNot(low), context.BitwiseNot(high));
            }

            if (x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex)
            {
                throw AFail(context, "IMAD.WIDE / .HI carry out of a negated addend");
            }

            return (context.INegate(low), context.IAdd(context.BitwiseNot(high), context.ConditionalSelect(context.ICompareEqual(low, Const(0)), Const(1), Const(0))));
        }

        // IMAD.WIDE Rd, a, b, c: the 64-bit a * b (signed 73) + the pair {c + 1:c}, to the pair {Rd + 1:Rd}
        public static void AImadWide(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AImadSrcs(context, x, u);

            Operand srcA = AGet(context, a);
            Operand srcB = AGet(context, b);
            bool signed = x.Bit(73);

            Operand lo = context.IMultiply(srcA, srcB);
            Operand hi = signed ? context.MultiplyHighS32(srcA, srcB) : context.MultiplyHighU32(srcA, srcB);
            Operand carryOut = Const(0);
            Operand carryIn = AImadCarryIn(context, x, u);

            if (!c.IsZeroReg || carryIn != null)
            {
                (Operand cLo, Operand cHi) = AImadAddend(context, x, c);
                Operand sum = context.IAdd(lo, cLo);
                Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(sum, lo), Const(1), Const(0));

                if (carryIn != null)
                {
                    Operand next = context.IAdd(sum, carryIn);

                    carry = context.BitwiseOr(carry, context.ConditionalSelect(context.ICompareLessUnsigned(next, sum), Const(1), Const(0)));
                    sum = next;
                }

                Operand hi1 = context.IAdd(hi, cHi);
                Operand hi2 = context.IAdd(hi1, carry);

                carryOut = context.BitwiseOr(
                    context.ConditionalSelect(context.ICompareLessUnsigned(hi1, hi), Const(1), Const(0)),
                    context.ConditionalSelect(context.ICompareLessUnsigned(hi2, hi1), Const(1), Const(0)));
                hi = hi2;
                lo = sum;
            }

            // The carry out of the 64-bit addition, to the predicate at 81..84: the 64-bit division in Fire Emblem Fortune's Weave's Lighting compute shaders chains it into its next addition
            ASetPred(context, x.Bits(81, 84), context.ICompareNotEqual(carryOut, Const(0)), u);

            int rd = ARd(x, u);
            int zero = u ? RegisterConsts.UniformZeroIndex : RegisterConsts.RegisterZeroIndex;

            if (rd < zero)
            {
                context.Copy(ADestReg(rd, u), lo);

                if (rd + 1 < zero)
                {
                    context.Copy(ADestReg(rd + 1, u), hi);
                }
            }
        }

        // IMAD.HI Rd, a, b, c: the high word of the 64-bit a * b (signed 73) + the pair {c + 1:c}, as IMAD.WIDE without its low word. Not the high word of a * b plus c alone: the compiler's 64-bit multiply
        // feeds it IMAD.WIDE's whole result, r9:r8 = r6 * r13 + {r9:r8} then r8 = high(r7 * r11 + {r9:r8}), so the upper word and the low word's carry count
        public static void AImadHi(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b, ASrc c) = AImadSrcs(context, x);

            Operand srcA = AGet(context, a);
            Operand srcB = AInt(context, b);
            Operand res = x.Bit(73) ? context.MultiplyHighS32(srcA, srcB) : context.MultiplyHighU32(srcA, srcB);
            Operand carryOut = Const(0);
            Operand carryIn = AImadCarryIn(context, x);

            if (!c.IsZeroReg || carryIn != null)
            {
                Operand lo = context.IMultiply(srcA, srcB);
                (Operand cLo, Operand cHi) = AImadAddend(context, x, c);
                Operand sum = context.IAdd(lo, cLo);
                Operand carry = context.ConditionalSelect(context.ICompareLessUnsigned(sum, lo), Const(1), Const(0));

                if (carryIn != null)
                {
                    Operand next = context.IAdd(sum, carryIn);

                    carry = context.BitwiseOr(carry, context.ConditionalSelect(context.ICompareLessUnsigned(next, sum), Const(1), Const(0)));
                    sum = next;
                }

                Operand hi1 = context.IAdd(res, cHi);
                Operand hi2 = context.IAdd(hi1, carry);

                carryOut = context.BitwiseOr(
                    context.ConditionalSelect(context.ICompareLessUnsigned(hi1, res), Const(1), Const(0)),
                    context.ConditionalSelect(context.ICompareLessUnsigned(hi2, hi1), Const(1), Const(0)));
                res = hi2;
            }

            ASetPred(context, x.Bits(81, 84), context.ICompareNotEqual(carryOut, Const(0)));   // the carry out of the 64-bit addition, as IMAD.WIDE's
            ASet(context, x, res);
        }

        // LOP3 Rd, Pd, a, b, c, lut (72..80): Pd = (result != 0) OR P (87..90), AND with .PAND (80)
        public static void ALop3(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, neg: false, abs: false);

            Operand res = Lop3Expression.GetFromTruthTable(context, AGet(context, a), AGet(context, b), AGet(context, c), x.Bits(72, 80));

            ASet(context, x, res, u);

            int pd = x.Bits(81, 84);

            if (pd != RegisterConsts.PredicateTrueIndex)
            {
                Operand nz = context.ICompareNotEqual(res, Const(0));
                Operand q = APred(context, x, 87, 90, u);

                ASetPred(context, pd, x.Bit(80) ? context.BitwiseAnd(nz, q) : context.BitwiseOr(nz, q), u);
            }
        }

        // SHF Rd, lo, shift, hi: a funnel shift of {hi:lo}. Type (73..75: I64, U64, I32, U32), .W (75) wraps the shift instead of clamping it, .R (76),
        // .HI (80) the high word of the result.
        public static void AShf(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, neg: false, abs: false);

            int type = x.Bits(73, 75);
            bool wide = type <= 1;
            bool signed = type is 0 or 2;
            bool wrap = x.Bit(75);
            bool right = x.Bit(76);
            bool high = x.Bit(80);
            Operand lo = AGet(context, a);
            Operand sh = AGet(context, b);
            Operand hi = AGet(context, c);

            // Keep the guest count for word selection. Every emitted shift needs a count
            // below 32, even in an arm discarded by a subsequent select.
            bool oneWord = wrap && !wide;
            Operand within = context.BitwiseAnd(sh, Const(31));
            Operand Under32() => wrap
                ? context.ICompareEqual(context.BitwiseAnd(sh, Const(32)), Const(0))
                : context.ICompareLessUnsigned(sh, Const(32));
            Operand res;

            if (right == high)
            {
                // Left low and right high need only one input word.
                if (right && signed)
                {
                    Operand count = wrap && wide ? context.BitwiseAnd(sh, Const(63)) : sh;
                    res = context.ShiftRightS32(hi, oneWord ? within : context.IMinimumU32(count, Const(31)));
                }
                else
                {
                    res = right ? context.ShiftRightU32(hi, within) : context.ShiftLeft(lo, within);
                    if (!oneWord)
                    {
                        res = context.ConditionalSelect(Under32(), res, Const(0));
                    }
                }
            }
            else
            {
                // Left high or right low. Split the complementary count into 1 + (31 - within)
                // so a zero count shifts out the opposite word without a shift by 32.
                Operand back = context.ISubtract(Const(31), within);
                res = right
                    ? context.BitwiseOr(context.ShiftRightU32(lo, within), context.ShiftLeft(context.ShiftLeft(hi, Const(1)), back))
                    : context.BitwiseOr(context.ShiftLeft(hi, within), context.ShiftRightU32(context.ShiftRightU32(lo, Const(1)), back));

                if (!oneWord)
                {
                    // The narrow count saturates at 32. A wide count can shift the
                    // opposite word further, saturating at 64 unless wrapped.
                    Operand other = right ? hi : lo;

                    if (wide && right && signed)
                    {
                        Operand count = wrap ? within : context.IMinimumU32(context.ISubtract(sh, Const(32)), Const(31));
                        other = context.ShiftRightS32(hi, count);
                    }
                    else if (wide)
                    {
                        other = right ? context.ShiftRightU32(hi, within) : context.ShiftLeft(lo, within);
                        if (!wrap)
                        {
                            other = context.ConditionalSelect(context.ICompareLessUnsigned(sh, Const(64)), other, Const(0));
                        }
                    }

                    res = context.ConditionalSelect(Under32(), res, other);
                }
            }

            ASet(context, x, res, u);
        }

        // LEA Rd, Pd, a, b, a_hi, shift (75..80): (a << shift) + b, or with .HI (80) the high word of ({a_hi:a} << shift) + b. The intermediate is negated
        // (72; with .X bitwise not). .X (74) adds the carry predicate (87..90); Pd (81..84) is the carry out.
        public static void ALea(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, neg: false, abs: false);

            int shift = x.Bits(75, 80);
            bool high = x.Bit(80);
            bool ex = x.Bit(74);
            bool negInter = x.Bit(72);
            // B's negation (63) exists where B is a register, uniform register or constant in the 32 slot (forms 1, 5, 6)
            Operand srcB = AGet(context, b);
            // As the intermediate: with .X the bitwise not, otherwise the two's complement ~B + 1, whose + 1 counts in the carry out (B = 0 carries;
            // Mesa NAK's OpLea / OpLeaX folds, checked on hardware)
            bool negB = x.Form is 1 or 5 or 6 && x.Bit(63);

            if (negB)
            {
                srcB = context.BitwiseNot(srcB);
            }

            Operand lo = AGet(context, a);
            Operand t;

            if (!high)
            {
                t = context.ShiftLeft(lo, Const(shift));
            }
            else
            {
                // .SX32 (73): the high word is a's sign extension, not a source (LEA.HI.X.SX32 adds a sign-extended 32-bit index to a 64-bit address)
                Operand hi = x.Bit(73) ? context.ShiftRightS32(lo, Const(31)) : AGet(context, c);
                t = shift == 0 ? hi : context.BitwiseOr(context.ShiftLeft(hi, Const(shift)), context.ShiftRightU32(lo, Const(32 - shift)));
            }

            int plusOne = negB && !ex ? 1 : 0;

            if (negInter)
            {
                t = context.BitwiseNot(t);

                if (!ex)
                {
                    plusOne++;
                }
            }

            Operand sum = context.IAdd(t, srcB);
            Operand carry = context.ICompareLessUnsigned(sum, t);

            for (int k = 0; k < plusOne; k++)
            {
                Operand next = context.IAdd(sum, Const(1));
                carry = context.BitwiseOr(carry, context.ICompareLessUnsigned(next, sum));
                sum = next;
            }

            if (ex && !(x.Bits(87, 90) == RegisterConsts.PredicateTrueIndex && x.Bit(90)))
            {
                Operand next = context.IAdd(sum, context.ConditionalSelect(APred(context, x, 87, 90, u), Const(1), Const(0)));
                carry = context.BitwiseOr(carry, context.ICompareLessUnsigned(next, sum));
                sum = next;
            }

            ASet(context, x, sum, u);
            ASetPred(context, x.Bits(81, 84), carry, u);
        }

        public static void AImnmx(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b) = ASecond(context, x, u, neg: false, abs: false);

            Operand srcA = AGet(context, a);
            Operand srcB = AGet(context, b);
            bool signed = x.Bit(73);

            Operand min = signed ? context.IMinimumS32(srcA, srcB) : context.IMinimumU32(srcA, srcB);
            Operand max = signed ? context.IMaximumS32(srcA, srcB) : context.IMaximumU32(srcA, srcB);

            ASet(context, x, context.ConditionalSelect(APred(context, x, 87, 90, u), min, max), u);
        }

        // I2I.{U8,U16,S16}.S32.SAT reads a signed word from B. The clamp already
        // produces a full register with the required zero or sign extension.
        public static void AI2i(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int mode = x.Bits(76, 78);

            if (x.Form is not (1 or 4 or 5 or 6) || x.Ra != 0 || x.Bits(64, 76) != 0 || x.Bits(78, 91) != 0 || x.Bit(91) != (x.Form == 6) || x.Bits(92, 105) != 0 || AStraySourceBits(x))
            {
                throw AFail(context, "I2I other than U8, S8, U16 or S16 from a saturated S32");
            }

            (int min, int max) = mode switch
            {
                0 => (0, 0xff),
                1 => (-0x80, 0x7f),
                2 => (0, 0xffff),
                _ => (-0x8000, 0x7fff),
            };

            Operand value = x.Form == 1 ? AGpr(x.Rb) : AGet(context, AOne(context, x, neg: false, abs: false));

            ASet(context, x, context.IClampS32(value, Const(min), Const(max)));
        }

        // Bits of the source slot at 32..63 that the form does not use: a register takes 8 of them, a uniform register 6, a constant's offset and bank 38..58, an immediate all
        private static bool AStraySourceBits(AmpereOp x) => x.Form switch
        {
            1 => x.Bits(40, 64) != 0,
            3 or 5 => x.Bits(32, 38) != 0 || x.Bits(59, 64) != 0,
            6 or 7 => x.Bits(38, 64) != 0,
            _ => false,
        };

        // VABSDIFF Rd, a, b, c: |a - b| + c in 32 bits, signed by bit 73. The decoding is seedds' (nxnative, MIT), recorded on SM87; any other field is refused
        public static void AVabsdiff(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, neg: false, abs: false);

            if (x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex || x.Bit(72) || x.Bits(74, 81) != 0 || x.Bits(84, 91) != 0 || x.Bit(91) != (x.Form is 6 or 7) || AStraySourceBits(x) || x.Bits(92, 105) != 0)
            {
                throw AFail(context, "VABSDIFF predicate field or modifiers");
            }

            Operand srcA = AGet(context, a);
            Operand srcB = AGet(context, b);
            bool signed = x.Bit(73);
            Operand min = signed ? context.IMinimumS32(srcA, srcB) : context.IMinimumU32(srcA, srcB);
            Operand max = signed ? context.IMaximumS32(srcA, srcB) : context.IMaximumU32(srcA, srcB);

            ASet(context, x, context.IAdd(context.ISubtract(max, min), AGet(context, c)));
        }

        // PLOP3.LUT Pd0, PT, Ra.SIGN, Rb.SIGN, Rc.SIGN, lut (72..79), 0 (0x21f): PLOP3 on the sign bits of three registers, what the compiler makes of a saturated
        // addition's overflow test. The decoding is seedds' (nxnative, MIT), recorded on SM87; any other field is refused
        public static void APlop3Sign(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Bits(16, 24) != 0 || x.Bits(40, 64) != 0 || x.Bit(80) || x.Bits(84, 87) != RegisterConsts.PredicateTrueIndex || x.Bits(87, 105) != 0)
            {
                throw AFail(context, "PLOP3.SIGN with a second result or other fields");
            }

            Operand Sign(int reg) => context.ICompareLess(AGpr(reg), Const(0));

            ASetPred(context, x.Bits(81, 84), APredLut(context, Sign(x.Ra), Sign(x.Rb), Sign(x.Rc), x.Bits(72, 80)));
        }

        public static void AIabs(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            ASet(context, x, context.IAbsolute(AGet(context, AOne(context, x, neg: false, abs: false))));
        }

        // PRMT Rd, a, sel, c: byte i of the result is byte (s & 7) of {c:a}, or that byte's sign repeated when s & 8, s = sel's nibble i (mode 72..75: index)
        public static void APrmt(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b, ASrc c) = AAluSrcs(context, x, u, neg: false, abs: false);

            PMode mode = (PMode)x.Bits(72, 75);
            if (mode > PMode.Rc16)
            {
                throw AFail(context, $"PRMT mode {(int)mode}");
            }

            ASet(context, x, PermuteBytes(context, mode, AGet(context, a), AGet(context, b), AGet(context, c)), u);
        }

        // POPC Rd, b: bit count (63: of the bitwise not)
        public static void APopc(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            Operand src = AGet(context, AOne(context, x, u, neg: false, abs: false));

            // Bit 63 is the bitwise not only where B is a register, uniform register or constant (forms 1, 5, 6); in the immediate form it is the immediate's top bit
            if (x.Bit(63) && x.Form is 1 or 5 or 6)
            {
                src = context.BitwiseNot(src);
            }

            ASet(context, x, context.BitCount(src), u);
        }

        // FLO Rd, b: the index of the most significant set bit (signed 73: of the first bit unlike the sign), .SH (74) as a shift amount; 63 negates the input
        public static void AFlo(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);

            if (x.Bits(81, 84) != RegisterConsts.PredicateTrueIndex)
            {
                throw AFail(context, "FLO predicate output");
            }

            Operand src = AGet(context, AOne(context, x, u, neg: false, abs: false));

            // As POPC: bit 63 is the bitwise not only in forms 1, 5, 6 (the immediate's top bit in form 4)
            if (x.Bit(63) && x.Form is 1 or 5 or 6)
            {
                src = context.BitwiseNot(src);
            }

            Operand res = x.Bit(73) ? context.FindMSBS32(src) : context.FindMSBU32(src);

            if (x.Bit(74))
            {
                Operand isValid = context.ICompareNotEqual(res, Const(-1));
                res = context.ConditionalSelect(isValid, context.BitwiseExclusiveOr(res, Const(31)), res);
            }

            ASet(context, x, res, u);
        }

        // BREV Rd, b: the bits reversed. The compiler's find-lowest-set-bit is BREV, then FLO.SH, then a compare with -1 (Fire Emblem Fortune's Weave's light loops: 3,057 of them)
        public static void ABrev(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);

            ASet(context, x, context.BitfieldReverse(AGet(context, AOne(context, x, u, neg: false, abs: false))), u);
        }

        // SGXT Rd, a, n: the low n bits of a, sign-extended (73) or zero-extended; .W (75) wraps n, else it is clamped to 32
        public static void ASgxt(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            (ASrc a, ASrc b) = ASecond(context, x, u, neg: false, abs: false);

            Operand n = AGet(context, b);
            n = x.Bit(75) ? context.BitwiseAnd(n, Const(31)) : context.IMinimumU32(n, Const(32));

            Operand src = AGet(context, a);
            Operand res = x.Bit(73) ? context.BitfieldExtractS32(src, Const(0), n) : context.BitfieldExtractU32(src, Const(0), n);
            res = context.ConditionalSelect(context.ICompareEqual(n, Const(0)), Const(0), res);

            ASet(context, x, res, u);
        }

        // BMSK Rd, a, b: a mask of b bits from bit a (Star Fox's 58046f286de779e1: BMSK R5, R4, R5, then R9 << R4, the two ANDed and handed to an atomic, a bit field written into a word).
        // The semantics are PTX's bmsk: .W (75, as SGXT's; only the clamping form has been seen) takes both operands modulo 32; else a >= 32 gives 0 and b >= 32 reaches bit 31
        public static void ABmsk(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);
            // SM86 UBMSK has a six-bit uniform destination and position.
            // The width is either a uniform register or a full 32-bit immediate.
            if (u && (!x.Bit(91) || x.Rd > 63 || x.Ra > 63 ||
                      x.Form is not (1 or 4) || (x.Form == 1 && x.Bits(38, 64) != 0) ||
                      x.Bits(64, 75) != 0 || x.Bits(76, 91) != 0 || x.Bits(92, 105) != 0))
            {
                throw AFail(context, "UBMSK operand");
            }

            (ASrc sa, ASrc sb) = ASecond(context, x, u, neg: false, abs: false);

            Operand a = AGet(context, sa), b = AGet(context, sb);
            Operand a1 = context.BitwiseAnd(a, Const(31)), b1 = context.BitwiseAnd(b, Const(31)), sum = context.IAdd(a1, b1);
            Operand mask0 = context.ShiftLeft(Const(-1), a1);
            Operand reachesTop = context.ICompareGreaterOrEqualUnsigned(sum, Const(32));

            if (!x.Bit(75))
            {
                Operand aOver = context.ICompareGreaterOrEqualUnsigned(a, Const(32));

                mask0 = context.ConditionalSelect(aOver, Const(0), mask0);
                reachesTop = context.BitwiseOr(reachesTop, context.BitwiseOr(aOver, context.ICompareGreaterOrEqualUnsigned(b, Const(32))));
            }

            // the bits above the field: none when it reaches the top, all when it is empty (a1 + b1 < 32 in the shift, so it is defined)
            Operand above = context.ConditionalSelect(context.ICompareEqual(b1, Const(0)), Const(-1), context.ShiftLeft(Const(-1), context.BitwiseAnd(sum, Const(31))));

            above = context.ConditionalSelect(reachesTop, Const(0), above);

            ASet(context, x, context.BitwiseAnd(mask0, context.BitwiseNot(above)), u);
        }

        // PIXLD Rd (0x925; no predicate result). Form 1, .COVMASK: the mask of the samples the primitive covers, 0 for a helper invocation, so 1 or 0 without multisampling. That fits the two shaders
        // that use it, Star Fox's quad efficiency views 46040940ce0fd49b and 826168691af2e211, which add it up over the quad through SHFL and FSWZADD: one takes sum - 1 as the index of a
        // 4-entry palette, so a shaded pixel's sum is at least 1; the other draws 0.03125 + 0.15625 sum in red.
        // Form 3 is the index of the sample the fragment runs for (Maxwell's PIXLD.MY_INDEX, numbered 5 there): PRAGMATA's pixel shaders (154) read it first and index the driver's sample
        // position table with it (LDC c[0][R + 0x620], a byte of x and y nibbles), as GLSLC's Maxwell code does with MY_INDEX (InstEmitMove.Pixld). Any other form stays refused
        public static void APixelCovered(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int form = x.Bits(78, 81);

            if ((form != 1 && form != 3) || x.Bits(81, 84) != 7 || x.Bits(24, 32) != 0 || x.Bits(32, 48) != 0 || context.TranslatorContext.Definitions.Stage != ShaderStage.Fragment)
            {
                throw AFail(context, $"0x925 form {form} outside a covered pixel's or sample index read in a pixel shader");
            }

            if (form == 3)
            {
                ASet(context, x, context.Load(StorageKind.Input, IoVariable.SampleId), false);
                return;
            }

            Operand helper = context.Load(StorageKind.Input, IoVariable.HelperInvocation);
            Operand mask = context.Load(StorageKind.Input, IoVariable.SampleMask, null, Const(0));

            ASet(context, x, context.ConditionalSelect(helper, Const(0), mask), false);
        }

        // ---- predicates ----

        // R2P PR, Ra, mask: predicates from one byte of Ra (76..78), the mask an immediate (0x804) or a register (0x204)
        public static void AR2p(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            Operand mask = x.Opcode == 0x804 ? Const((int)x.Imm32) : Register(x.Rb, RegisterType.Gpr);

            EmitR2p(context, Register(x.Ra, RegisterType.Gpr), mask, (ByteSel)x.Bits(76, 78), false);
        }

        // P2R Rd, PR, Ra, mask: the predicates into one byte of Ra's value
        public static void AP2r(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            Operand mask = x.Opcode == 0x803 ? Const((int)x.Imm32) : Register(x.Rb, RegisterType.Gpr);

            EmitP2r(context, Register(x.Ra, RegisterType.Gpr), Register(x.Rd, RegisterType.Gpr), mask, (ByteSel)x.Bits(76, 78), false);
        }

        // UP2UR URd, URa, mask: the uniform predicates UP0..UP6 as bits of a uniform register, P2R's form: bit k of the mask (32..63) takes UPk, the other bits
        // come from URa (24..30). Pokemon Pokopia's two compute shaders use URZ, 1 (UP0 as 0 or 1); Mario Kart World 1.8.0's pixel shaders URZ, 0x40 and URZ, 8
        // (one predicate at its own bit). A byte select (76..78, P2R's place) is not met in a game: refused.
        public static void AUp2ur(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            int mask = (int)x.Imm32 & 0xff;   // as P2R: bit 7 (PT's place) and above are not taken; bit 7 clears URa's bit
            int ra = x.Bits(24, 30);
            int shift = 8 * x.Bits(76, 78);   // the byte of URa the predicates go to
            Operand res = ra == RegisterConsts.UniformZeroIndex ? Const(0) : context.BitwiseAnd(Register(ra, RegisterType.Uniform), Const(~(mask << shift)));

            for (int k = 0; k < 7; k++)
            {
                if ((mask & (1 << k)) != 0)
                {
                    res = context.BitwiseOr(res, context.ConditionalSelect(APredReg(k, uniform: true), Const(1 << (k + shift)), Const(0)));
                }
            }

            ASet(context, x, res, uniform: true);
        }

        // PLOP3 Pd0, Pd1, a (87..90), b (77..80), c (68..71; uniform with bit 67), lut0 (64..67 | 72..77 << 3), lut1 (16..24)
        public static void APlop3(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u = AUniform(context);

            Operand a = APred(context, x, 87, 90, u);
            Operand b = APred(context, x, 77, 80, u);
            Operand c = APred(context, x, 68, 71, u || x.Bit(67));

            int lut0 = x.Bits(64, 67) | (x.Bits(72, 77) << 3);
            int lut1 = x.Bits(16, 24);

            // Both results from the sources as they were: the first destination may be one of the sources (PLOP3.LUT P2, P0, P2, P0, P6, ...)
            Operand r0 = APredLut(context, a, b, c, lut0);
            Operand r1 = APredLut(context, a, b, c, lut1);
            ASetPred(context, x.Bits(81, 84), r0, u);
            ASetPred(context, x.Bits(84, 87), r1, u);
        }

        // A three-input boolean function by its truth table (bit (a << 2 | b << 1 | c) ... as LOP3: a = 0xf0, b = 0xcc, c = 0xaa)
        private static Operand APredLut(EmitterContext context, Operand a, Operand b, Operand c, int lut)
        {
            lut &= 0xff;

            if (lut == 0)
            {
                return Const(IrConsts.False);
            }

            if (lut == 0xff)
            {
                return Const(IrConsts.True);
            }

            Operand res = null;

            for (int m = 0; m < 8; m++)
            {
                int bit = ((m & 4) != 0 ? 0xf0 : 0x0f) & ((m & 2) != 0 ? 0xcc : 0x33) & ((m & 1) != 0 ? 0xaa : 0x55);

                if ((lut & bit) == 0)
                {
                    continue;
                }

                Operand term = context.BitwiseAnd(context.BitwiseAnd((m & 4) != 0 ? a : context.BitwiseNot(a), (m & 2) != 0 ? b : context.BitwiseNot(b)),
                    (m & 1) != 0 ? c : context.BitwiseNot(c));
                res = res == null ? term : context.BitwiseOr(res, term);
            }

            return res;
        }

        // VOTE Rd, Pd, P / VOTEU URd, UPd, P: Pd (81..84) = the vote (72..74: all, any, equal) of P (87..90), Rd the ballot; VOTEU writes the uniform register and the
        // uniform predicate. P and the guard are lane predicates in both.
        public static void AVote(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool toUniform = x.Opcode == 0x886;
            Operand pred = APred(context, x, 87, 90);

            Operand vote = EmitVote(context, (VoteMode)x.Bits(72, 74), pred);

            int rd = ARd(x, toUniform);

            if (rd != (toUniform ? RegisterConsts.UniformZeroIndex : RegisterConsts.RegisterZeroIndex))
            {
                context.Copy(ADestReg(rd, toUniform), EmitBallot(context, pred));
            }

            // The ballot must read the original lane predicate when Pd aliases the source.
            if (vote != null)
            {
                ASetPred(context, x.Bits(81, 84), vote, toUniform);
            }
        }

        // SHFL Rd, Pd, a, lane, c: lane a register (32..40) or an immediate (53..58; 0x989, 0xf89); c a register (64..72) or an immediate (40..53; 0x589,
        // 0xf89); mode 58..60
        public static void AShfl(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool laneImm = x.Opcode is 0x989 or 0xf89;
            bool cImm = x.Opcode is 0x589 or 0xf89;

            Operand srcA = Register(x.Ra, RegisterType.Gpr);
            Operand lane = laneImm ? Const(x.Bits(53, 58)) : Register(x.Rb, RegisterType.Gpr);
            Operand c = cImm ? Const(x.Bits(40, 53)) : Register(x.Rc, RegisterType.Gpr);

            (Operand res, Operand valid) = (ShflMode)x.Bits(58, 60) switch
            {
                ShflMode.Idx => context.Shuffle(srcA, lane, c),
                ShflMode.Up => context.ShuffleUp(srcA, lane, c),
                ShflMode.Down => context.ShuffleDown(srcA, lane, c),
                _ => context.ShuffleXor(srcA, lane, c),
            };

            ASet(context, x, res);
            ASetPred(context, x.Bits(81, 84), valid);
        }
    }
}
