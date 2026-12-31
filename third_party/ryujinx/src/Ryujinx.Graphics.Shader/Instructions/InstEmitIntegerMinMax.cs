using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void ImnmxR(EmitterContext context)
        {
            InstImnmxR op = context.GetOp<InstImnmxR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitImnmx(context, srcA, srcB, srcPred, op.Dest, op.Signed, op.XMode, op.WriteCC);
        }

        public static void ImnmxI(EmitterContext context)
        {
            InstImnmxI op = context.GetOp<InstImnmxI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitImnmx(context, srcA, srcB, srcPred, op.Dest, op.Signed, op.XMode, op.WriteCC);
        }

        public static void ImnmxC(EmitterContext context)
        {
            InstImnmxC op = context.GetOp<InstImnmxC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitImnmx(context, srcA, srcB, srcPred, op.Dest, op.Signed, op.XMode, op.WriteCC);
        }

        private static void EmitImnmx(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcPred,
            int rd,
            bool isSignedInt,
            XMode mode,
            bool writeCC)
        {
            LogOption(context, mode == XMode.Xmed, "middle word");

            if (mode is XMode.Xhi or XMode.Xlo)
            {
                EmitImnmxWord(context, srcA, srcB, srcPred, rd, isSignedInt, mode, writeCC);
                return;
            }

            Operand resMin = isSignedInt
                ? context.IMinimumS32(srcA, srcB)
                : context.IMinimumU32(srcA, srcB);

            Operand resMax = isSignedInt
                ? context.IMaximumS32(srcA, srcB)
                : context.IMaximumU32(srcA, srcB);

            Operand res = context.ConditionalSelect(srcPred, resMin, resMax);

            context.Copy(GetDest(rd), res);

            SetZnFlags(context, res, writeCC);
        }

        // nxnative: one word of a wide minimum or maximum, highest word first (nouveau's 64-bit form: XHI.CC, then XLO).
        // A lower word follows the choice of the words above it, and decides, unsigned, only where all of those are equal.
        // Between the parts Z holds "equal so far" and C "A was chosen"; how the chip codes them is not known, so no other reader of these flags is right.
        private static void EmitImnmxWord(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcPred,
            int rd,
            bool isSignedInt,
            XMode mode,
            bool writeCC)
        {
            bool top = mode == XMode.Xhi;
            Operand less = top && isSignedInt ? context.ICompareLess(srcA, srcB) : context.ICompareLessUnsigned(srcA, srcB);
            Operand equal = context.ICompareEqual(srcA, srcB);
            Operand chooseA = context.ConditionalSelect(srcPred, less, context.BitwiseNot(less));

            if (!top)
            {
                chooseA = context.ConditionalSelect(GetZF(), chooseA, GetCF());
                equal = context.BitwiseAnd(equal, GetZF());
            }

            context.Copy(GetDest(rd), context.ConditionalSelect(chooseA, srcA, srcB));

            if (writeCC)
            {
                context.Copy(GetCF(), chooseA);
                context.Copy(GetZF(), equal);
            }
        }
    }
}
