using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void Vadd(EmitterContext context)
        {
            InstVadd op = context.GetOp<InstVadd>();

            if (op.AvgMode != AvgMode.NoNeg)
            {
                throw new System.NotSupportedException("Video arithmetic modifier on VADD.");
            }

            EmitVideoArithmetic(context, op.Dest, op.SrcA, op.BVideo ? op.SrcB : op.Imm16, op.SrcC,
                op.ASelect, op.BSelect, op.BVideo, op.VideoOp, op.DFormat, op.Sat, op.WriteCC, false);
        }

        public static void Vabsdiff(EmitterContext context)
        {
            InstVabsdiff op = context.GetOp<InstVabsdiff>();
            int imm16 = (int)((context.CurrOp.RawOpCode >> 20) & 0xffff);

            EmitVideoArithmetic(context, op.Dest, op.SrcA, op.BVideo ? op.SrcB : imm16, op.SrcC,
                op.ASelect, op.BSelect, op.BVideo, op.VideoOp, op.DFormat, op.Sat, op.WriteCC, true);
        }

        public static void Vabsdiff4(EmitterContext context)
        {
            InstVabsdiff4 op = context.GetOp<InstVabsdiff4>();
            if (op.WriteCC)
            {
                throw new System.NotSupportedException("Video condition codes are not supported.");
            }
            if (op.LaneMask4 == 0)
            {
                throw new System.NotSupportedException("Video lane mask cannot be empty.");
            }
            if (op.VRed != 0 && op.VRed != VideoRed.Acc)
            {
                throw new System.NotSupportedException("Video reduction mode is unsupported.");
            }
            if (op.Sat && op.VRed == VideoRed.Acc)
            {
                throw new System.NotSupportedException("Video saturated accumulation is unsupported.");
            }

            // Each nibble selects a byte of A (0..3) or B (4..7), low output byte first.
            int aSelect = op.Asel4 switch
            {
                ASelect4._0000 => 0x0000,
                ASelect4._1111 => 0x1111,
                ASelect4._2222 => 0x2222,
                ASelect4._3333 => 0x3333,
                ASelect4._3210 => 0x3210,
                ASelect4._5432 => 0x5432,
                ASelect4._6543 => 0x6543,
                ASelect4._3201 => 0x3201,
                ASelect4._3012 => 0x3012,
                ASelect4._0213 => 0x0213,
                ASelect4._3120 => 0x3120,
                ASelect4._1230 => 0x1230,
                ASelect4._2310 => 0x2310,
                _ => throw new System.NotSupportedException("Video packed A selector is unsupported."),
            };
            int bSelect = op.Bsel4 switch
            {
                BSelect4._4444 => 0x4444,
                BSelect4._5555 => 0x5555,
                BSelect4._6666 => 0x6666,
                BSelect4._7777 => 0x7777,
                BSelect4._7654 => 0x7654,
                BSelect4._5432 => 0x5432,
                BSelect4._4321 => 0x4321,
                BSelect4._4567 => 0x4567,
                BSelect4._6745 => 0x6745,
                // Selector 10 disagrees between the decoder (5476) and GM107 (5467).
                _ => throw new System.NotSupportedException("Video packed B selector is unsupported."),
            };

            Operand a = GetSrcReg(context, op.SrcA);
            Operand b = GetSrcReg(context, op.SrcB);
            Operand result = GetSrcReg(context, op.SrcC);

            Operand Extract(int index, bool signed)
            {
                Operand source = index < 4 ? a : b;
                Operand offset = Const((index & 3) * 8);
                return signed
                    ? context.BitfieldExtractS32(source, offset, Const(8))
                    : context.BitfieldExtractU32(source, offset, Const(8));
            }

            // The decoder packs the Z/W mask in bits 0..1 and X/Y in bits 2..3.
            for (int i = 0; i < 4; i++)
            {
                if (((int)op.LaneMask4 & (1 << (i ^ 2))) == 0)
                {
                    continue;
                }

                Operand x = Extract((aSelect >> (i * 4)) & 7, op.SrcAFmt);
                Operand y = Extract((bSelect >> (i * 4)) & 7, op.SrcBFmt);
                Operand diff = context.IAbsolute(context.ISubtract(x, y));

                if (op.VRed == VideoRed.Acc)
                {
                    // Mixed signedness can contribute 383. Accumulate before narrowing.
                    result = context.IAdd(result, diff);
                }
                else
                {
                    if (op.Sat)
                    {
                        diff = context.IMinimumS32(diff, Const(op.DFormat ? sbyte.MaxValue : byte.MaxValue));
                    }
                    result = context.BitfieldInsert(result, diff, Const(i * 8), Const(8));
                }
            }

            context.Copy(GetDest(op.Dest), result);
        }

        private static void EmitVideoArithmetic(
            EmitterContext context, int rd, int ra, int rbOrImm, int rc, VectorSelect aSelect,
            VectorSelect bSelect, bool bRegister, VideoOp op, bool signed, bool sat, bool writeCC, bool diff)
        {
            if (writeCC)
            {
                throw new System.NotSupportedException("Video condition codes are not supported.");
            }

            var (a, b, aSigned, bSigned) = GetVideoSources(context, ra, rbOrImm, aSelect, bSelect, bRegister);
            Operand c = GetSrcReg(context, rc);

            // Only saturation and min/max need the bits above the low word.
            bool wide = sat || op is VideoOp.Min or VideoOp.Max;
            Operand hi = Const(0);
            Operand lo;

            if (!diff)
            {
                lo = context.IAdd(a, b);
                if (wide)
                {
                    bool fullWidth = aSelect is VectorSelect.U32 or VectorSelect.S32 ||
                        (bRegister && bSelect is VectorSelect.U32 or VectorSelect.S32);

                    if (fullWidth)
                    {
                        hi = context.ConditionalSelect(context.ICompareLessUnsigned(lo, a), Const(1), Const(0));
                        if (aSigned)
                        {
                            hi = context.IAdd(hi, context.ShiftRightS32(a, Const(31)));
                        }
                        if (bSigned)
                        {
                            hi = context.IAdd(hi, context.ShiftRightS32(b, Const(31)));
                        }
                    }
                    else if (aSigned || bSigned)
                    {
                        hi = context.ShiftRightS32(lo, Const(31));
                    }
                }
            }
            else if (aSigned == bSigned)
            {
                // The magnitude fits an unsigned word even for INT_MAX - INT_MIN.
                Operand max = aSigned ? context.IMaximumS32(a, b) : context.IMaximumU32(a, b);
                Operand min = aSigned ? context.IMinimumS32(a, b) : context.IMinimumU32(a, b);
                lo = context.ISubtract(max, min);
            }
            else
            {
                Operand s = aSigned ? a : b;
                Operand u = aSigned ? b : a;
                Operand negative = context.ICompareLess(s, Const(0));
                Operand less = context.BitwiseOr(negative, context.ICompareLessUnsigned(s, u));
                Operand delta = context.ISubtract(u, s);
                lo = context.ConditionalSelect(less, delta, context.INegate(delta));

                // Only subtracting a negative value from a U32 can exceed UINT_MAX.
                if (wide && (aSelect == VectorSelect.U32 || (bRegister && bSelect == VectorSelect.U32)))
                {
                    Operand overflow = context.BitwiseAnd(negative, context.ICompareLessUnsigned(delta, u));
                    hi = context.ConditionalSelect(overflow, Const(1), Const(0));
                }
            }

            // PTX optSaturate consumes s34 but passes s33 to secondary MIN/MAX.
            // Only a full unsigned input can push these results above 2^32 - 1.
            if (wide && !sat && (aSelect == VectorSelect.U32 || (bRegister && bSelect == VectorSelect.U32)))
            {
                hi = context.BitfieldExtractS32(hi, Const(0), Const(1));
            }

            FinishVideoResult(context, rd, op, signed, sat, lo, hi, c);
        }

        public static void Vshl(EmitterContext context)
        {
            InstVshl op = context.GetOp<InstVshl>();
            EmitVideoShift(context, op.Dest, op.SrcA, op.SrcC, op.ASelect, op.BVideo, op.VideoOp,
                op.DFormat, op.Sat, op.WriteCC, op.Mv, right: false);
        }

        public static void Vshr(EmitterContext context)
        {
            InstVshr op = context.GetOp<InstVshr>();
            EmitVideoShift(context, op.Dest, op.SrcA, op.SrcC, op.ASelect, op.BVideo, op.VideoOp,
                op.DFormat, op.Sat, op.WriteCC, op.Mv, right: true);
        }

        private static void EmitVideoShift(
            EmitterContext context, int rd, int ra, int rc, VectorSelect aSelect, bool bRegister,
            VideoOp op, bool signed, bool sat, bool writeCC, bool wrap, bool right)
        {
            if (writeCC)
            {
                throw new System.NotSupportedException("Video condition codes are not supported.");
            }
            if (bRegister)
            {
                throw new System.NotSupportedException("Video register shift encoding is unsupported.");
            }

            int imm = (int)((context.CurrOp.RawOpCode >> 20) & 0xffff);
            int count = wrap ? imm & 31 : System.Math.Min(imm, 32);
            var (a, _, aSigned, _) = GetVideoSources(context, ra, imm, aSelect, VectorSelect.U16H0, false);
            bool wide = sat || op is VideoOp.Min or VideoOp.Max;
            Operand hi = Const(0);
            Operand lo;

            if (right)
            {
                // SPIR-V shifts must stay below 32 even when the guest clamps to 32.
                lo = aSigned
                    ? context.ShiftRightS32(a, Const(System.Math.Min(count, 31)))
                    : count == 32 ? Const(0) : context.ShiftRightU32(a, Const(count));

                if (wide && aSigned)
                {
                    hi = context.ShiftRightS32(lo, Const(31));
                }
            }
            else
            {
                if (wide)
                {
                    // PTX uses s34 before saturation and s33 before the secondary operation.
                    // Reject counts where the unreduced value could exceed the relevant width.
                    int bits = ((int)aSelect & 7) switch { 6 => 32, 4 or 5 => 16, _ => 8 };
                    if (bits + count + (aSigned ? 0 : 1) > (sat ? 34 : 33))
                    {
                        throw new System.NotSupportedException("Video left shift exceeds the supported intermediate width.");
                    }

                    if (aSigned)
                    {
                        hi = context.ShiftRightS32(a, Const(count == 0 ? 31 : 32 - count));
                    }
                    else if (count != 0)
                    {
                        hi = context.ShiftRightU32(a, Const(32 - count));
                    }
                }

                lo = count == 32 ? Const(0) : context.ShiftLeft(a, Const(count));
            }

            FinishVideoResult(context, rd, op, signed, sat, lo, hi, GetSrcReg(context, rc));
        }

        private static void FinishVideoResult(
            EmitterContext context, int rd, VideoOp op, bool signed, bool sat, Operand lo, Operand hi, Operand c)
        {
            if (sat || op is VideoOp.Min or VideoOp.Max)
            {
                Operand extension = signed ? context.ShiftRightS32(lo, Const(31)) : Const(0);
                Operand overflow = context.ICompareNotEqual(hi, extension);
                Operand negative = context.ICompareLess(hi, Const(0));

                if (sat)
                {
                    Operand lower = Const(signed ? int.MinValue : 0);
                    Operand upper = Const(signed ? int.MaxValue : -1);
                    lo = context.ConditionalSelect(overflow, context.ConditionalSelect(negative, lower, upper), lo);

                    // Clamp to the selected destination lane before the merge.
                    if (op is VideoOp.Mrg16h or VideoOp.Mrg16l or VideoOp.Mrg8b0 or VideoOp.Mrg8b2)
                    {
                        int bits = op is VideoOp.Mrg16h or VideoOp.Mrg16l ? 16 : 8;
                        int bound = 1 << (signed ? bits - 1 : bits);
                        lo = signed
                            ? context.IMinimumS32(context.IMaximumS32(lo, Const(-bound)), Const(bound - 1))
                            : context.IMinimumU32(lo, Const(bound - 1));
                    }
                }

                if (op is VideoOp.Min or VideoOp.Max)
                {
                    bool min = op == VideoOp.Min;
                    Operand result = min
                        ? (signed ? context.IMinimumS32(lo, c) : context.IMinimumU32(lo, c))
                        : (signed ? context.IMaximumS32(lo, c) : context.IMaximumU32(lo, c));

                    if (!sat)
                    {
                        // Compare the signed 33-bit intermediate against the extended third input.
                        Operand outside = context.ConditionalSelect(negative, min ? lo : c, min ? c : lo);
                        result = context.ConditionalSelect(overflow, outside, result);
                    }

                    lo = result;
                }
            }

            context.Copy(GetDest(rd), MergeVideoResult(context, op, lo, c));
        }

        private static (Operand, Operand, bool, bool) GetVideoSources(
            EmitterContext context, int ra, int rbOrImm, VectorSelect aSelect, VectorSelect bSelect, bool bRegister)
        {
            if (((int)aSelect & 7) == 7 || (bRegister && ((int)bSelect & 7) == 7))
            {
                throw new System.NotSupportedException("Video lane selector is reserved.");
            }

            bool aSigned = (aSelect & VectorSelect.S8B0) != 0;
            bool bSigned = (bSelect & VectorSelect.S8B0) != 0;
            Operand a = InstEmitAluHelper.Extend(context, GetSrcReg(context, ra), aSelect);
            Operand b = bRegister
                ? InstEmitAluHelper.Extend(context, GetSrcReg(context, rbOrImm), bSelect)
                : Const(bSigned ? (short)rbOrImm : rbOrImm);

            return (a, b, aSigned, bSigned);
        }

        private static Operand MergeVideoResult(EmitterContext context, VideoOp op, Operand lo, Operand c)
        {
            return op switch
            {
                VideoOp.Acc => context.IAdd(lo, c),
                VideoOp.Mrg16h => context.BitfieldInsert(c, lo, Const(16), Const(16)),
                VideoOp.Mrg16l => context.BitfieldInsert(c, lo, Const(0), Const(16)),
                VideoOp.Mrg8b0 => context.BitfieldInsert(c, lo, Const(0), Const(8)),
                VideoOp.Mrg8b2 => context.BitfieldInsert(c, lo, Const(16), Const(8)),
                _ => lo, // Min/max handled by caller. Encoding 7 has no secondary operation.
            };
        }

        public static void Vmad(EmitterContext context)
        {
            InstVmad op = context.GetOp<InstVmad>();

            var (srcA, srcB, aSigned, bSigned) = GetVideoSources(context, op.SrcA, op.BVideo ? op.SrcB : op.Imm16, op.ASelect, op.BSelect, op.BVideo);

            // PTX vmad: the result is signed when a factor is, or when the product or C is negated. C extends to 64 bits with that sign.
            bool resSigned = aSigned || bSigned || op.AvgMode is AvgMode.NegA or AvgMode.NegB;
            Operand cLow = GetSrcReg(context, op.SrcC);
            Operand cHigh = resSigned ? context.ShiftRightS32(cLow, Const(31)) : Const(0);

            if (op.AvgMode == AvgMode.NegB)
            {
                (cLow, cHigh) = InstEmitAluHelper.NegateLong(context, cLow, cHigh);
            }

            Operand productLow = context.IMultiply(srcA, srcB);
            Operand productHigh;

            if (aSigned == bSigned)
            {
                productHigh = aSigned
                    ? context.MultiplyHighS32(srcA, srcB)
                    : context.MultiplyHighU32(srcA, srcB);
            }
            else
            {
                Operand temp = aSigned
                    ? context.IMultiply(srcB, context.ShiftRightS32(srcA, Const(31)))
                    : context.IMultiply(srcA, context.ShiftRightS32(srcB, Const(31)));

                productHigh = context.IAdd(temp, context.MultiplyHighU32(srcA, srcB));
            }

            // The product of two unsigned words can need all 64 bits, which leaves no room for the sign of its negation or difference.
            // From 2^62 it saturates whatever C and the shift are.
            Operand huge = resSigned && !aSigned && !bSigned ? context.ICompareGreaterUnsigned(productHigh, Const(0x3fffffff)) : Const(IrConsts.False);

            if (op.AvgMode == AvgMode.NegA)
            {
                (productLow, productHigh) = InstEmitAluHelper.NegateLong(context, productLow, productHigh);
            }

            Operand resLow = InstEmitAluHelper.AddWithCarry(context, productLow, cLow, out Operand sumCarry);
            Operand resHigh = context.IAdd(context.IAdd(productHigh, cHigh), sumCarry);

            if (op.AvgMode == AvgMode.PlusOne)
            {
                resLow = InstEmitAluHelper.AddWithCarry(context, resLow, Const(1), out Operand poCarry);
                resHigh = context.IAdd(resHigh, poCarry);
            }

            int shift = op.VideoScale switch
            {
                VideoScale.Shr7 => 7,
                VideoScale.Shr15 => 15,
                _ => 0,
            };

            if (shift != 0)
            {
                // Low = (Low >> Shift) | (High << (32 - Shift))
                // High >>= Shift
                resLow = context.ShiftRightU32(resLow, Const(shift));
                resLow = context.BitwiseOr(resLow, context.ShiftLeft(resHigh, Const(32 - shift)));
                resHigh = resSigned
                    ? context.ShiftRightS32(resHigh, Const(shift))
                    : context.ShiftRightU32(resHigh, Const(shift));
            }

            Operand res = resLow;

            if (op.Sat)
            {
                if (resSigned)
                {
                    Operand sign = context.ConditionalSelect(huge, Const(op.AvgMode == AvgMode.NegA ? -1 : 0), context.ShiftRightS32(resHigh, Const(31)));
                    Operand overflow = context.BitwiseOr(huge, context.ICompareNotEqual(resHigh, context.ShiftRightS32(resLow, Const(31))));
                    Operand clampValue = context.ConditionalSelect(sign, Const(int.MinValue), Const(int.MaxValue));
                    res = context.ConditionalSelect(overflow, clampValue, resLow);
                }
                else
                {
                    Operand overflow = context.ICompareNotEqual(resHigh, Const(0));
                    res = context.ConditionalSelect(overflow, Const(-1), resLow);
                }
            }

            context.Copy(GetDest(op.Dest), res);

            LogOption(context, op.WriteCC, "condition code result");
        }
    }
}
