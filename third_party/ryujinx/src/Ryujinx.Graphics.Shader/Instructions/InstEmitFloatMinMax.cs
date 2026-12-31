using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void DmnmxR(EmitterContext context)
        {
            InstDmnmxR op = context.GetOp<InstDmnmxR>();

            if (!op.WriteCC && IsDoublePair(op.Dest) && IsDoublePair(op.SrcA) && IsDoublePair(op.SrcB) &&
                !context.TranslatorContext.GpuAccessor.QueryHostSupportsShaderFloat64())
            {
                EmitDmnmxWords(context, op.SrcA, GetSrcReg(context, op.SrcB), GetSrcReg(context, op.SrcB | 1),
                    GetPredicate(context, op.SrcPred, op.SrcPredInv), op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcReg(context, op.SrcB, isFP64: true);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC, isFP64: true);
        }

        public static void DmnmxI(EmitterContext context)
        {
            InstDmnmxI op = context.GetOp<InstDmnmxI>();

            if (!op.WriteCC && IsDoublePair(op.Dest) && IsDoublePair(op.SrcA) && !op.AbsB && !op.NegB &&
                !context.TranslatorContext.GpuAccessor.QueryHostSupportsShaderFloat64())
            {
                EmitDmnmxWords(context, op.SrcA, Const(0), Const(Imm20ToFloat(op.Imm20)),
                    GetPredicate(context, op.SrcPred, op.SrcPredInv), op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20), isFP64: true);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC, isFP64: true);
        }

        public static void DmnmxC(EmitterContext context)
        {
            InstDmnmxC op = context.GetOp<InstDmnmxC>();

            if (!op.WriteCC && IsDoublePair(op.Dest) && IsDoublePair(op.SrcA) && (op.CbufOffset & 1) == 0 &&
                !context.TranslatorContext.GpuAccessor.QueryHostSupportsShaderFloat64())
            {
                EmitDmnmxWords(context, op.SrcA, GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), GetSrcCbuf(context, op.CbufSlot, op.CbufOffset + 1),
                    GetPredicate(context, op.SrcPred, op.SrcPredInv), op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset, isFP64: true);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC, isFP64: true);
        }

        private static bool IsDoublePair(int index)
        {
            return index == RegisterConsts.RegisterZeroIndex || ((index & 1) == 0 && index + 1 < RegisterConsts.RegisterZeroIndex);
        }

        // Narrowing to FP32 for a comparison loses ordering and destroys the selected
        // operand's low bits. Compare the two words directly on hosts without FP64.
        private static void EmitDmnmxWords(
            EmitterContext context,
            int ra,
            Operand lowB,
            Operand highB,
            Operand min,
            int rd,
            bool absA,
            bool absB,
            bool negA,
            bool negB)
        {
            Operand Prepare(Operand low, Operand high, bool abs, bool neg, out Operand nan)
            {
                Operand magnitude = context.BitwiseAnd(high, Const(int.MaxValue));
                Operand infinity = Const(0x7ff00000);
                nan = context.BitwiseOr(context.ICompareGreaterUnsigned(magnitude, infinity),
                    context.BitwiseAnd(context.ICompareEqual(magnitude, infinity), context.ICompareNotEqual(low, Const(0))));
                Operand value = abs ? magnitude : high;
                return neg ? context.BitwiseExclusiveOr(value, Const(int.MinValue)) : value;
            }

            Operand lowA = GetSrcReg(context, ra);
            Operand highA = Prepare(lowA, GetSrcReg(context, ra | 1), absA, negA, out Operand nanA);
            highB = Prepare(lowB, highB, absB, negB, out Operand nanB);

            // Signed high words put -0 before +0. Reverse the magnitude order
            // for two negatives. Equal operands have identical result bits.
            Operand less = context.ConditionalSelect(context.ICompareEqual(highA, highB),
                context.ICompareLessUnsigned(lowA, lowB), context.ICompareLess(highA, highB));
            Operand bothNegative = context.ICompareLess(context.BitwiseAnd(highA, highB), Const(0));
            less = context.BitwiseExclusiveOr(less, bothNegative);
            Operand pickA = context.ConditionalSelect(min, less, context.BitwiseNot(less));
            pickA = context.BitwiseAnd(context.BitwiseNot(nanA), context.BitwiseOr(nanB, pickA));

            Operand low = context.ConditionalSelect(pickA, lowA, lowB);
            Operand high = context.ConditionalSelect(pickA, highA, highB);
            Operand quiet = context.ConditionalSelect(context.BitwiseAnd(nanA, nanB), Const(0x80000), Const(0));
            context.Copy(GetDest(rd), low);
            context.Copy(GetDest2(rd), context.BitwiseOr(high, quiet));
        }

        public static void FmnmxR(EmitterContext context)
        {
            InstFmnmxR op = context.GetOp<InstFmnmxR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC);
        }

        public static void FmnmxI(EmitterContext context)
        {
            InstFmnmxI op = context.GetOp<InstFmnmxI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20));
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC);
        }

        public static void FmnmxC(EmitterContext context)
        {
            InstFmnmxC op = context.GetOp<InstFmnmxC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcPred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            EmitFmnmx(context, srcA, srcB, srcPred, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.WriteCC);
        }

        private static void EmitFmnmx(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            Operand srcPred,
            int rd,
            bool absoluteA,
            bool absoluteB,
            bool negateA,
            bool negateB,
            bool writeCC,
            bool isFP64 = false)
        {
            Instruction fpType = isFP64 ? Instruction.FP64 : Instruction.FP32;

            srcA = context.FPAbsNeg(srcA, absoluteA, negateA, fpType);
            srcB = context.FPAbsNeg(srcB, absoluteB, negateB, fpType);

            Operand resMin = context.FPMinimum(srcA, srcB, fpType);
            Operand resMax = context.FPMaximum(srcA, srcB, fpType);

            Operand res = context.ConditionalSelect(srcPred, resMin, resMax);

            SetDest(context, res, rd, isFP64);

            SetFPZnFlags(context, res, writeCC, fpType);
        }
    }
}
