using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void Vmnmx(EmitterContext context)
        {
            InstVmnmx op = context.GetOp<InstVmnmx>();
            int rb = op.BVideo ? op.SrcB : op.Imm16;
            var (a, b, aSigned, bSigned) = GetVideoSources(context, op.SrcA, rb, op.ASelect, op.BSelect, op.BVideo);

            // The two lanes are compared as integers, whatever their signs, and the result keeps the sign of the lane it came from.
            Operand first = VideoCompare(context, op.SrcA, rb, op.ASelect, op.BSelect, op.BVideo, op.Mn ? IComp.Gt : IComp.Lt);
            Operand lo = context.ConditionalSelect(first, a, b);
            Operand hi = context.ConditionalSelect(first,
                aSigned ? context.ShiftRightS32(a, Const(31)) : Const(0),
                bSigned ? context.ShiftRightS32(b, Const(31)) : Const(0));

            FinishVideoResult(context, op.Dest, op.VideoOp, op.DFormat, op.Sat, lo, hi, GetSrcReg(context, op.SrcC));

            LogOption(context, op.WriteCC, "condition code result");
        }

        private static Operand VideoCompare(
            EmitterContext context, int ra, int rbOrImm, VectorSelect aSelect, VectorSelect bSelect,
            bool bRegister, IComp cmp)
        {
            var (a, b, aSigned, bSigned) = GetVideoSources(context, ra, rbOrImm, aSelect, bSelect, bRegister);

            if (aSigned == bSigned || cmp is IComp.F or IComp.T)
            {
                return GetIntComparison(context, cmp, a, b, aSigned);
            }

            // Narrow unsigned lanes and immediates fit in S32, even opposite a full-width signed operand.
            if (aSelect != VectorSelect.U32 && (!bRegister || bSelect != VectorSelect.U32))
            {
                return GetIntComparison(context, cmp, a, b, isSigned: true);
            }

            // A negative signed operand is strictly below any U32. Otherwise compare both as unsigned.
            Operand negative = context.ICompareLess(aSigned ? a : b, Const(0));
            Operand result = GetIntComparison(context, cmp, a, b, isSigned: false);
            bool whenNegative = cmp switch
            {
                IComp.Lt or IComp.Le => aSigned,
                IComp.Gt or IComp.Ge => bSigned,
                IComp.Ne => true,
                _ => false,
            };

            return whenNegative
                ? context.BitwiseOr(negative, result)
                : context.BitwiseAnd(context.BitwiseNot(negative), result);
        }

        public static void Vset(EmitterContext context)
        {
            InstVset op = context.GetOp<InstVset>();
            if (op.WriteCC)
            {
                throw new System.NotSupportedException("Video condition codes are not supported.");
            }
            if (op.VComp is IComp.F or IComp.T)
            {
                throw new System.NotSupportedException("Video comparison is unsupported on VSET.");
            }

            int imm16 = (int)((context.CurrOp.RawOpCode >> 20) & 0xffff);
            Operand test = VideoCompare(context, op.SrcA, op.BVideo ? op.SrcB : imm16,
                op.ASelect, op.BSelect, op.BVideo, op.VComp);
            Operand value = context.ConditionalSelect(test, Const(1), Const(0));
            Operand c = GetSrcReg(context, op.SrcC);
            Operand result = op.VideoOp switch
            {
                VideoOp.Min => context.IMinimumU32(value, c),
                VideoOp.Max => context.IMaximumU32(value, c),
                _ => MergeVideoResult(context, op.VideoOp, value, c),
            };

            context.Copy(GetDest(op.Dest), result);
        }

        public static void Vsetp(EmitterContext context)
        {
            InstVsetp op = context.GetOp<InstVsetp>();
            if (op.BoolOp > BoolOp.Xor)
            {
                throw new System.NotSupportedException("Video predicate operator is reserved.");
            }

            Operand p0Res = VideoCompare(context, op.SrcA, op.BVideo ? op.SrcB : op.Imm16,
                op.ASelect, op.BSelect, op.BVideo, op.VComp);
            Operand p1Res = context.BitwiseNot(p0Res);

            Operand pred = GetPredicate(context, op.SrcPred, op.SrcPredInv);

            p0Res = InstEmitAluHelper.GetPredLogicalOp(context, op.BoolOp, p0Res, pred);
            p1Res = InstEmitAluHelper.GetPredLogicalOp(context, op.BoolOp, p1Res, pred);

            context.Copy(Register(op.DestPred, RegisterType.Predicate), p0Res);
            context.Copy(Register(op.DestPredInv, RegisterType.Predicate), p1Res);
        }
    }
}
