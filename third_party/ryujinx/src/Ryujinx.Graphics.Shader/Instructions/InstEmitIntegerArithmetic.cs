using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System.Linq;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void IaddR(EmitterContext context)
        {
            InstIaddR op = context.GetOp<InstIaddR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitIadd(context, srcA, srcB, op.Dest, op.AvgMode, op.X, op.WriteCC, op.Sat);
        }

        public static void IaddI(EmitterContext context)
        {
            InstIaddI op = context.GetOp<InstIaddI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitIadd(context, srcA, srcB, op.Dest, op.AvgMode, op.X, op.WriteCC, op.Sat && op.AvgMode != AvgMode.NegB);
        }

        public static void IaddC(EmitterContext context)
        {
            InstIaddC op = context.GetOp<InstIaddC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitIadd(context, srcA, srcB, op.Dest, op.AvgMode, op.X, op.WriteCC, op.Sat);
        }

        public static void Iadd32i(EmitterContext context)
        {
            InstIadd32i op = context.GetOp<InstIadd32i>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, op.Imm32);

            EmitIadd(context, srcA, srcB, op.Dest, op.AvgMode, op.X, op.WriteCC, op.Sat && op.AvgMode != AvgMode.NegB);
        }

        public static void Iadd3R(EmitterContext context)
        {
            InstIadd3R op = context.GetOp<InstIadd3R>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitIadd3(context, op.Lrs, srcA, srcB, srcC, op.Apart, op.Bpart, op.Cpart, op.Dest, op.NegA, op.NegB, op.NegC, op.X, op.WriteCC);
        }

        public static void Iadd3I(EmitterContext context)
        {
            InstIadd3I op = context.GetOp<InstIadd3I>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitIadd3(context, Lrs.None, srcA, srcB, srcC, HalfSelect.B32, HalfSelect.B32, HalfSelect.B32, op.Dest, op.NegA, op.NegB, op.NegC, op.X, op.WriteCC);
        }

        public static void Iadd3C(EmitterContext context)
        {
            InstIadd3C op = context.GetOp<InstIadd3C>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitIadd3(context, Lrs.None, srcA, srcB, srcC, HalfSelect.B32, HalfSelect.B32, HalfSelect.B32, op.Dest, op.NegA, op.NegB, op.NegC, op.X, op.WriteCC);
        }

        public static void ImadR(EmitterContext context)
        {
            InstImadR op = context.GetOp<InstImadR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImad(context, srcA, srcB, srcC, op.Dest, op.AvgMode, op.ASigned, op.BSigned, op.Hilo, op.X, op.WriteCC, op.Sat);
        }

        public static void ImadI(EmitterContext context)
        {
            InstImadI op = context.GetOp<InstImadI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImad(context, srcA, srcB, srcC, op.Dest, op.AvgMode, op.ASigned, op.BSigned, op.Hilo, op.X, op.WriteCC, op.Sat);
        }

        public static void ImadC(EmitterContext context)
        {
            InstImadC op = context.GetOp<InstImadC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImad(context, srcA, srcB, srcC, op.Dest, op.AvgMode, op.ASigned, op.BSigned, op.Hilo, op.X, op.WriteCC, op.Sat);
        }

        public static void ImadRc(EmitterContext context)
        {
            InstImadRc op = context.GetOp<InstImadRc>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcC);
            Operand srcC = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitImad(context, srcA, srcB, srcC, op.Dest, op.AvgMode, op.ASigned, op.BSigned, op.Hilo, op.X, op.WriteCC, op.Sat);
        }

        public static void Imad32i(EmitterContext context)
        {
            InstImad32i op = context.GetOp<InstImad32i>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, op.Imm32);
            Operand srcC = GetSrcReg(context, op.Dest);

            EmitImad(context, srcA, srcB, srcC, op.Dest, op.AvgMode, op.ASigned, op.BSigned, op.Hilo, false, false);
        }

        public static void ImadspR(EmitterContext context)
        {
            InstImadspR op = context.GetOp<InstImadspR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImadsp(context, srcA, srcB, srcC, op.Dest, op.ASelect, op.BSelect, op.CSelect);
        }

        public static void ImadspI(EmitterContext context)
        {
            InstImadspI op = context.GetOp<InstImadspI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImadsp(context, srcA, srcB, srcC, op.Dest, op.ASelect, op.BSelect, op.CSelect);
        }

        public static void ImadspC(EmitterContext context)
        {
            InstImadspC op = context.GetOp<InstImadspC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitImadsp(context, srcA, srcB, srcC, op.Dest, op.ASelect, op.BSelect, op.CSelect);
        }

        public static void ImadspRc(EmitterContext context)
        {
            InstImadspRc op = context.GetOp<InstImadspRc>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcC);
            Operand srcC = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitImadsp(context, srcA, srcB, srcC, op.Dest, op.ASelect, op.BSelect, op.CSelect);
        }

        public static void ImulR(EmitterContext context)
        {
            InstImulR op = context.GetOp<InstImulR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitImad(context, srcA, srcB, Const(0), op.Dest, AvgMode.NoNeg, op.ASigned, op.BSigned, op.Hilo, false, false);
        }

        public static void ImulI(EmitterContext context)
        {
            InstImulI op = context.GetOp<InstImulI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitImad(context, srcA, srcB, Const(0), op.Dest, AvgMode.NoNeg, op.ASigned, op.BSigned, op.Hilo, false, false);
        }

        public static void ImulC(EmitterContext context)
        {
            InstImulC op = context.GetOp<InstImulC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitImad(context, srcA, srcB, Const(0), op.Dest, AvgMode.NoNeg, op.ASigned, op.BSigned, op.Hilo, false, false);
        }

        public static void Imul32i(EmitterContext context)
        {
            InstImul32i op = context.GetOp<InstImul32i>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, op.Imm32);

            EmitImad(context, srcA, srcB, Const(0), op.Dest, AvgMode.NoNeg, op.ASigned, op.BSigned, op.Hilo, false, false);
        }

        public static void IscaddR(EmitterContext context)
        {
            InstIscaddR op = context.GetOp<InstIscaddR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitIscadd(context, srcA, srcB, op.Dest, op.Imm5, op.AvgMode, op.WriteCC);
        }

        public static void IscaddI(EmitterContext context)
        {
            InstIscaddI op = context.GetOp<InstIscaddI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitIscadd(context, srcA, srcB, op.Dest, op.Imm5, op.AvgMode, op.WriteCC);
        }

        public static void IscaddC(EmitterContext context)
        {
            InstIscaddC op = context.GetOp<InstIscaddC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitIscadd(context, srcA, srcB, op.Dest, op.Imm5, op.AvgMode, op.WriteCC);
        }

        public static void Iscadd32i(EmitterContext context)
        {
            InstIscadd32i op = context.GetOp<InstIscadd32i>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, op.Imm32);

            EmitIscadd(context, srcA, srcB, op.Dest, op.Imm5, AvgMode.NoNeg, op.WriteCC);
        }

        public static void LeaR(EmitterContext context)
        {
            InstLeaR op = context.GetOp<InstLeaR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitLea(context, srcA, srcB, op.Dest, op.NegA, op.ImmU5, op.X, op.WriteCC, op.DestPred);
        }

        public static void LeaI(EmitterContext context)
        {
            InstLeaI op = context.GetOp<InstLeaI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitLea(context, srcA, srcB, op.Dest, op.NegA, op.ImmU5, op.X, op.WriteCC, op.DestPred);
        }

        public static void LeaC(EmitterContext context)
        {
            InstLeaC op = context.GetOp<InstLeaC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitLea(context, srcA, srcB, op.Dest, op.NegA, op.ImmU5, op.X, op.WriteCC, op.DestPred);
        }

        public static void LeaHiR(EmitterContext context)
        {
            InstLeaHiR op = context.GetOp<InstLeaHiR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitLeaHi(context, srcA, srcB, srcC, op.Dest, op.NegA, op.ImmU5, op.X, op.WriteCC, op.DestPred);
        }

        public static void LeaHiC(EmitterContext context)
        {
            InstLeaHiC op = context.GetOp<InstLeaHiC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitLeaHi(context, srcA, srcB, srcC, op.Dest, op.NegA, op.ImmU5, op.X, op.WriteCC, op.DestPred);
        }

        public static void XmadR(EmitterContext context)
        {
            InstXmadR op = context.GetOp<InstXmadR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitXmad(context, op.XmadCop, srcA, srcB, srcC, op.Dest, op.ASigned, op.BSigned, op.HiloA, op.HiloB, op.Psl, op.Mrg, op.X, op.WriteCC);
        }

        public static void XmadI(EmitterContext context)
        {
            InstXmadI op = context.GetOp<InstXmadI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, op.Imm16);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitXmad(context, op.XmadCop, srcA, srcB, srcC, op.Dest, op.ASigned, op.BSigned, op.HiloA, false, op.Psl, op.Mrg, op.X, op.WriteCC);
        }

        public static void XmadC(EmitterContext context)
        {
            InstXmadC op = context.GetOp<InstXmadC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitXmad(context, op.XmadCop, srcA, srcB, srcC, op.Dest, op.ASigned, op.BSigned, op.HiloA, op.HiloB, op.Psl, op.Mrg, op.X, op.WriteCC);
        }

        public static void XmadRc(EmitterContext context)
        {
            InstXmadRc op = context.GetOp<InstXmadRc>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcC);
            Operand srcC = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitXmad(context, op.XmadCop, srcA, srcB, srcC, op.Dest, op.ASigned, op.BSigned, op.HiloA, op.HiloB, false, false, op.X, op.WriteCC);
        }

        private static void EmitIadd(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            int rd,
            AvgMode avgMode,
            bool extended,
            bool writeCC,
            bool saturate = false)
        {
            bool subtract = !extended && (avgMode == AvgMode.NegA || avgMode == AvgMode.NegB);
            Operand res;

            LogOption(context, extended && avgMode == AvgMode.PlusOne, "extended addition plus one");
            LogOption(context, saturate && (extended || writeCC || avgMode == AvgMode.PlusOne), "saturation together with carry, condition codes or plus one");

            if (!extended && avgMode == AvgMode.PlusOne)
            {
                res = context.IAdd(context.IAdd(srcA, srcB), Const(1));
                SetIaddFlags(context, res, srcA, srcB, writeCC, extended: false, plusOne: true);
                context.Copy(GetDest(rd), res);
                return;
            }

            if (extended)
            {
                // High words subtract with A + ~B + C, where C means no borrow.
                srcA = context.BitwiseNot(srcA, avgMode == AvgMode.NegA);
                srcB = context.BitwiseNot(srcB, avgMode == AvgMode.NegB);
                res = context.IAdd(context.IAdd(srcA, srcB), context.BitwiseAnd(GetCF(), Const(1)));
            }
            else
            {
                if (avgMode == AvgMode.NegA)
                {
                    (srcA, srcB) = (srcB, srcA);
                }

                // Leave SAT combined with CC or X on the original path.
                if (saturate && !writeCC)
                {
                    res = SaturatingIadd(context, srcA, srcB, subtract);
                }
                else
                {
                    res = subtract ? context.ISubtract(srcA, srcB) : context.IAdd(srcA, srcB);
                }
            }

            SetIaddFlags(context, res, srcA, srcB, writeCC, extended, subtract);
            context.Copy(GetDest(rd), res);
        }

        private static Operand SaturatingIadd(EmitterContext context, Operand a, Operand b, bool subtract)
        {
            // For x + k or k - x, only one bound can overflow. Clamp x before the operation.
            // k - x = ~(x + ~k), so the same bounds work even for k = int.MinValue.
            Operand literal = subtract ? a : b;

            if (literal.Type == OperandType.Constant)
            {
                Operand x = subtract ? b : a;
                int offset = subtract ? ~literal.Value : literal.Value;

                if (offset > 0)
                {
                    x = context.IMinimumS32(x, Const(int.MaxValue - offset));
                }
                else if (offset < 0)
                {
                    x = context.IMaximumS32(x, Const(int.MinValue - offset));
                }

                return subtract ? context.ISubtract(a, x) : context.IAdd(x, b);
            }

            // RZ + x and x - RZ cannot overflow.
            Operand other = subtract ? b : a;

            if (other.Type == OperandType.Constant && other.Value == 0)
            {
                return subtract ? a : b;
            }

            if (subtract && a.Type == OperandType.Register && b.Type == OperandType.Register && a.Value == b.Value)
            {
                return Const(0);
            }

            // Without overflow, a negative b moves the result down for add and up for subtract.
            Operand result = subtract ? context.ISubtract(a, b) : context.IAdd(a, b);
            Operand negative = context.ICompareLess(b, Const(0));
            Operand moved = subtract ? context.ICompareGreater(result, a) : context.ICompareLess(result, a);
            Operand overflow = context.BitwiseExclusiveOr(negative, moved);
            Operand limit = context.ConditionalSelect(negative,
                Const(subtract ? int.MaxValue : int.MinValue),
                Const(subtract ? int.MinValue : int.MaxValue));

            return context.ConditionalSelect(overflow, limit, result);
        }

        private static void EmitIadd3(
            EmitterContext context,
            Lrs mode,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            HalfSelect partA,
            HalfSelect partB,
            HalfSelect partC,
            int rd,
            bool negateA,
            bool negateB,
            bool negateC,
            bool extended,
            bool writeCC)
        {
            if (extended || writeCC)
            {
                // With at most two inputs the sum is IADD's, whose carry is known. How the chip carries the sum of three words is not.
                (Operand Src, bool Negate)[] sources = [(srcA, negateA), (srcB, negateB), (srcC, negateC)];
                (Operand Src, bool Negate)[] used = [.. sources.Where(x => x.Src.Type != OperandType.Constant || x.Src.Value != 0)];
                bool whole = mode == Lrs.None && partA == HalfSelect.B32 && partB == HalfSelect.B32 && partC == HalfSelect.B32;

                if (whole && used.Length <= 2 && !sources.Any(x => x.Negate))
                {
                    EmitIadd(context, used.Length > 0 ? used[0].Src : Const(0), used.Length > 1 ? used[1].Src : Const(0), rd, AvgMode.NoNeg, extended, writeCC);
                    return;
                }

                LogOption(context, true, "carry of three words or a negated one");
            }

            Operand Extend(Operand src, HalfSelect part)
            {
                if (part == HalfSelect.B32)
                {
                    return src;
                }

                if (part == HalfSelect.H0)
                {
                    return context.BitwiseAnd(src, Const(0xffff));
                }
                else if (part == HalfSelect.H1)
                {
                    return context.ShiftRightU32(src, Const(16));
                }
                else
                {
                    context.TranslatorContext.GpuAccessor.Log($"Iadd3 has invalid component selection {part}.");
                }

                return src;
            }

            srcA = context.INegate(Extend(srcA, partA), negateA);
            srcB = context.INegate(Extend(srcB, partB), negateB);
            srcC = context.INegate(Extend(srcC, partC), negateC);

            Operand res;

            if (mode == Lrs.RightShift && (partA == HalfSelect.B32 || partB == HalfSelect.B32 || negateA || negateB))
            {
                // The sum before shifting is 33 bits. Halve it first without losing carry or requiring Int64.
                Operand common = context.BitwiseAnd(srcA, srcB);
                Operand different = context.BitwiseExclusiveOr(srcA, srcB);
                Operand half = context.IAdd(common, context.ShiftRightU32(different, Const(1)));
                res = context.ShiftRightU32(half, Const(15));
            }
            else
            {
                res = context.IAdd(srcA, srcB);

                if (mode == Lrs.LeftShift)
                {
                    res = context.ShiftLeft(res, Const(16));
                }
                else if (mode == Lrs.RightShift)
                {
                    res = context.ShiftRightU32(res, Const(16));
                }
            }

            res = context.IAdd(res, srcC);

            context.Copy(GetDest(rd), res);
            SetZnFlags(context, res, writeCC);
        }

        private static void EmitImad(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            AvgMode avgMode,
            bool signedA,
            bool signedB,
            bool high,
            bool extended,
            bool writeCC,
            bool saturate = false)
        {
            // The sum with carry in, carry out or plus one is IADD's (PTX mad.cc and madc). How the chip carries with a side negated is not known
            bool negated = avgMode is AvgMode.NegA or AvgMode.NegB;
            bool flags = !negated && (extended || writeCC || avgMode == AvgMode.PlusOne);
            LogOption(context, negated && (extended || writeCC), "carry of a negated side");

            LogOption(context, saturate && (flags || !high || !signedA || !signedB || avgMode != AvgMode.NoNeg), "saturation of this form");

            srcB = context.INegate(srcB, avgMode == AvgMode.NegA);
            srcC = context.INegate(srcC, avgMode == AvgMode.NegB);

            Operand res;

            if (high)
            {
                if (signedA && signedB)
                {
                    res = context.MultiplyHighS32(srcA, srcB);
                }
                else
                {
                    res = context.MultiplyHighU32(srcA, srcB);

                    if (signedA)
                    {
                        res = context.IAdd(res, context.IMultiply(srcB, context.ShiftRightS32(srcA, Const(31))));
                    }
                    else if (signedB)
                    {
                        res = context.IAdd(res, context.IMultiply(srcA, context.ShiftRightS32(srcB, Const(31))));
                    }
                }
            }
            else
            {
                res = context.IMultiply(srcA, srcB);
            }

            if (flags)
            {
                EmitIadd(context, res, srcC, rd, avgMode, extended, writeCC);
                return;
            }

            if (srcC.Type != OperandType.Constant || srcC.Value != 0)
            {
                Operand product = res;
                res = context.IAdd(product, srcC);

                if (saturate && high && signedA && signedB && avgMode == AvgMode.NoNeg)
                {
                    // IMAD.HI.SAT clamps the signed sum when its sign differs from both inputs.
                    Operand changed = context.BitwiseAnd(
                        context.BitwiseExclusiveOr(res, product),
                        context.BitwiseExclusiveOr(res, srcC));
                    Operand limit = context.ConditionalSelect(context.ICompareLess(srcC, Const(0)), Const(int.MinValue), Const(int.MaxValue));
                    res = context.ConditionalSelect(context.ICompareLess(changed, Const(0)), limit, res);
                }
            }

            context.Copy(GetDest(rd), res);
        }

        private static void EmitImadsp(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            ImadspASelect aSelect,
            ImadspBSelect bSelect,
            ImadspASelect cSelect)
        {
            if ((context.CurrOp.RawOpCode & (1UL << 47)) != 0)
            {
                throw new System.NotSupportedException("IMADSP condition codes are not supported.");
            }

            // A and C share the sign bit. The upper half is only selectable on A.
            if (cSelect is ImadspASelect.U16h1 or ImadspASelect.S16h1)
            {
                throw new System.NotSupportedException("IMADSP reserved addend selector.");
            }

            Operand Extract(Operand value, ImadspASelect select) => select switch
            {
                ImadspASelect.U32 or ImadspASelect.S32 => value,
                ImadspASelect.U24 => context.BitfieldExtractU32(value, Const(0), Const(24)),
                ImadspASelect.S24 => context.BitfieldExtractS32(value, Const(0), Const(24)),
                ImadspASelect.U16h0 => context.BitfieldExtractU32(value, Const(0), Const(16)),
                ImadspASelect.S16h0 => context.BitfieldExtractS32(value, Const(0), Const(16)),
                ImadspASelect.U16h1 => context.BitfieldExtractU32(value, Const(16), Const(16)),
                ImadspASelect.S16h1 => context.BitfieldExtractS32(value, Const(16), Const(16)),
                _ => throw new System.NotSupportedException("IMADSP invalid selector."),
            };

            ImadspASelect bMode = bSelect switch
            {
                ImadspBSelect.U24 => ImadspASelect.U24,
                ImadspBSelect.S24 => ImadspASelect.S24,
                ImadspBSelect.U16h0 => ImadspASelect.U16h0,
                ImadspBSelect.S16h0 => ImadspASelect.S16h0,
                _ => throw new System.NotSupportedException("IMADSP invalid multiplier selector."),
            };

            Operand product = context.IMultiply(Extract(srcA, aSelect), Extract(srcB, bMode));
            context.Copy(GetDest(rd), context.IAdd(product, Extract(srcC, cSelect)));
        }

        private static void EmitIscadd(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            int rd,
            int shift,
            AvgMode avgMode,
            bool writeCC)
        {
            Operand scaled = context.ShiftLeft(srcA, Const(shift));
            EmitIadd(context, scaled, srcB, rd, avgMode, extended: false, writeCC);
        }

        public static void EmitLea(EmitterContext context, Operand srcA, Operand srcB, int rd, bool negateA, int shift, bool extended, bool writeCC, int destPred)
        {
            srcA = context.ShiftLeft(srcA, Const(shift));

            LogOption(context, destPred != RegisterConsts.PredicateTrueIndex, "predicate result");
            EmitIadd(context, srcA, srcB, rd, negateA ? AvgMode.NegA : AvgMode.NoNeg, extended, writeCC);
        }

        private static void EmitLeaHi(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            bool negateA,
            int shift,
            bool extended,
            bool writeCC,
            int destPred)
        {
            Operand aLow = context.ShiftLeft(srcA, Const(shift));
            Operand aHigh = shift == 0 ? Const(0) : context.ShiftRightU32(srcA, Const(32 - shift));
            aHigh = context.BitwiseOr(aHigh, context.ShiftLeft(srcC, Const(shift)));

            // LEA.HI.X takes the carry of the low word's negation and sum from LEA.CC
            if (negateA && !extended)
            {
                // Perform 64-bit negation by doing bitwise not of the value,
                // then adding 1 and carrying over from low to high.
                aLow = context.BitwiseNot(aLow);
                aHigh = context.BitwiseNot(aHigh);

#pragma warning disable IDE0059 // Remove unnecessary value assignment
                aLow = AddWithCarry(context, aLow, Const(1), out Operand aLowCOut);
#pragma warning restore IDE0059
                aHigh = context.IAdd(aHigh, aLowCOut);
            }

            LogOption(context, destPred != RegisterConsts.PredicateTrueIndex, "predicate result");
            EmitIadd(context, aHigh, srcB, rd, negateA && extended ? AvgMode.NegA : AvgMode.NoNeg, extended, writeCC);
        }

        public static void EmitXmad(
            EmitterContext context,
            XmadCop2 mode,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            bool signedA,
            bool signedB,
            bool highA,
            bool highB,
            bool productShiftLeft,
            bool merge,
            bool extended,
            bool writeCC)
        {
            XmadCop modeConv;
            switch (mode)
            {
                case XmadCop2.Cfull:
                    modeConv = XmadCop.Cfull;
                    break;
                case XmadCop2.Clo:
                    modeConv = XmadCop.Clo;
                    break;
                case XmadCop2.Chi:
                    modeConv = XmadCop.Chi;
                    break;
                case XmadCop2.Csfu:
                    modeConv = XmadCop.Csfu;
                    break;
                default:
                    context.TranslatorContext.GpuAccessor.Log($"Invalid XMAD mode \"{mode}\".");
                    return;
            }

            EmitXmad(context, modeConv, srcA, srcB, srcC, rd, signedA, signedB, highA, highB, productShiftLeft, merge, extended, writeCC);
        }

        public static void EmitXmad(
            EmitterContext context,
            XmadCop mode,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            bool signedA,
            bool signedB,
            bool highA,
            bool highB,
            bool productShiftLeft,
            bool merge,
            bool extended,
            bool writeCC)
        {
            Operand srcBUnmodified = srcB;

            Operand Extend16To32(Operand src, bool high, bool signed)
            {
                if (signed && high)
                {
                    return context.ShiftRightS32(src, Const(16));
                }
                else if (signed)
                {
                    return context.BitfieldExtractS32(src, Const(0), Const(16));
                }
                else if (high)
                {
                    return context.ShiftRightU32(src, Const(16));
                }
                else
                {
                    return context.BitwiseAnd(src, Const(0xffff));
                }
            }

            srcA = Extend16To32(srcA, highA, signedA);
            srcB = Extend16To32(srcB, highB, signedB);

            Operand product = context.IMultiply(srcA, srcB);

            switch (mode)
            {
                case XmadCop.Cfull:
                    break;

                case XmadCop.Clo:
                    srcC = Extend16To32(srcC, high: false, signed: false);
                    break;
                case XmadCop.Chi:
                    srcC = Extend16To32(srcC, high: true, signed: false);
                    break;

                case XmadCop.Cbcc:
                    srcC = context.IAdd(srcC, context.ShiftLeft(srcBUnmodified, Const(16)));
                    break;

                case XmadCop.Csfu:
                    // One negative factor requires a correction only if the other is nonzero.
                    // A signed 16-bit factor keeps the unshifted product in signed 32-bit range.
                    // Merge discards the corrected bits unless a condition code also observes them.
                    if ((signedA || signedB) && (!merge || writeCC))
                    {
                        Operand adjust = context.ShiftLeft(context.ShiftRightU32(product, Const(31)), Const(16));

                        if (signedA && signedB)
                        {
                            Operand both = context.BitwiseAnd(srcA, srcB);
                            Operand twice = context.ShiftLeft(context.ShiftRightU32(both, Const(31)), Const(17));
                            adjust = context.BitwiseOr(adjust, twice);
                        }

                        srcC = context.ISubtract(srcC, adjust);
                    }
                    break;

                default:
                    context.TranslatorContext.GpuAccessor.Log($"Invalid XMAD mode \"{mode}\".");
                    return;
            }

            if (productShiftLeft)
            {
                product = context.ShiftLeft(product, Const(16));
            }

            Operand res = context.IAdd(product, srcC);

            if (extended)
            {
                res = context.IAdd(res, context.BitwiseAnd(GetCF(), Const(1)));
            }

            SetIaddFlags(context, res, product, srcC, writeCC, extended);

            if (merge)
            {
                res = context.BitwiseAnd(res, Const(0xffff));
                res = context.BitwiseOr(res, context.ShiftLeft(srcBUnmodified, Const(16)));
            }

            context.Copy(GetDest(rd), res);
        }

        private static void SetIaddFlags(EmitterContext context, Operand res, Operand srcA, Operand srcB, bool setCC, bool extended, bool subtract = false, bool plusOne = false)
        {
            if (!setCC)
            {
                return;
            }

            if (extended)
            {
                // C = (d == a && CIn) || d < a
                Operand tempC0 = context.ICompareEqual(res, srcA);
                Operand tempC1 = context.ICompareLessUnsigned(res, srcA);

                tempC0 = context.BitwiseAnd(tempC0, GetCF());

                context.Copy(GetCF(), context.BitwiseOr(tempC0, tempC1));
            }
            else if (plusOne)
            {
                context.Copy(GetCF(), context.BitwiseNot(context.ICompareGreaterUnsigned(res, srcA)));
            }
            else if (subtract)
            {
                // Negating B first would discard the carry when B is zero.
                context.Copy(GetCF(), context.ICompareGreaterOrEqualUnsigned(srcA, srcB));
            }
            else
            {
                // C = d < a
                context.Copy(GetCF(), context.ICompareLessUnsigned(res, srcA));
            }

            // Overflow needs opposite source signs for subtraction and equal signs for addition.
            Operand tempV0 = context.BitwiseExclusiveOr(res, srcA);
            Operand tempV1 = context.BitwiseExclusiveOr(srcA, srcB);

            tempV1 = context.BitwiseNot(tempV1, !subtract);

            Operand tempV = context.BitwiseAnd(tempV0, tempV1);

            context.Copy(GetVF(), context.ICompareLess(tempV, Const(0)));

            SetZnFlags(context, res, setCC: true, extended: extended);
        }
    }
}
