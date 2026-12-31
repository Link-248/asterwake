using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;

using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void ShfLR(EmitterContext context)
        {
            InstShfLR op = context.GetOp<InstShfLR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitShf(context, op.MaxShift, op.XModeShf, srcA, srcB, srcC, op.Dest, op.M, left: true, op.WriteCC);
        }

        public static void ShfRR(EmitterContext context)
        {
            InstShfRR op = context.GetOp<InstShfRR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitShf(context, op.MaxShift, op.XModeShf, srcA, srcB, srcC, op.Dest, op.M, left: false, op.WriteCC);
        }

        public static void ShfLI(EmitterContext context)
        {
            InstShfLI op = context.GetOp<InstShfLI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = Const(op.Imm6);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitShf(context, op.MaxShift, op.XModeShf, srcA, srcB, srcC, op.Dest, op.M, left: true, op.WriteCC);
        }

        public static void ShfRI(EmitterContext context)
        {
            InstShfRI op = context.GetOp<InstShfRI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = Const(op.Imm6);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitShf(context, op.MaxShift, op.XModeShf, srcA, srcB, srcC, op.Dest, op.M, left: false, op.WriteCC);
        }

        public static void ShlR(EmitterContext context)
        {
            InstShlR op = context.GetOp<InstShlR>();

            EmitShl(context, GetSrcReg(context, op.SrcA), GetSrcReg(context, op.SrcB), op.Dest, op.M);
        }

        public static void ShlI(EmitterContext context)
        {
            InstShlI op = context.GetOp<InstShlI>();

            EmitShl(context, GetSrcReg(context, op.SrcA), GetSrcImm(context, Imm20ToSInt(op.Imm20)), op.Dest, op.M);
        }

        public static void ShlC(EmitterContext context)
        {
            InstShlC op = context.GetOp<InstShlC>();

            EmitShl(context, GetSrcReg(context, op.SrcA), GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), op.Dest, op.M);
        }

        public static void ShrR(EmitterContext context)
        {
            InstShrR op = context.GetOp<InstShrR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitShr(context, srcA, srcB, op.Dest, op.M, op.Brev, op.Signed);
        }

        public static void ShrI(EmitterContext context)
        {
            InstShrI op = context.GetOp<InstShrI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitShr(context, srcA, srcB, op.Dest, op.M, op.Brev, op.Signed);
        }

        public static void ShrC(EmitterContext context)
        {
            InstShrC op = context.GetOp<InstShrC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitShr(context, srcA, srcB, op.Dest, op.M, op.Brev, op.Signed);
        }

        private static void EmitShf(
            EmitterContext context,
            MaxShift maxShift,
            XModeShf mode,
            Operand srcA,
            Operand srcB,
            Operand srcC,
            int rd,
            bool mask,
            bool left,
            bool writeCC)
        {
            if (maxShift == (MaxShift)1)
            {
                throw new System.NotSupportedException("SHF width is reserved.");
            }

            if (mode is XModeShf.X or XModeShf.Xhi)
            {
                throw new System.NotSupportedException("SHF extended flags are not supported.");
            }

            bool high = mode == XModeShf.Hi;

            if (left && high)
            {
                throw new System.NotSupportedException("SHF left with an explicit high selector is reserved.");
            }

            bool wide = maxShift is MaxShift.U64 or MaxShift.S64;
            bool signed = !left && maxShift == MaxShift.S64;

            // All emitted 32-bit shifts must have counts in [0, 31], even inside a select.
            Operand count = mask && wide ? context.BitwiseAnd(srcB, Const(63)) : srcB;
            Operand bits = srcB.Type == OperandType.Constant
                ? Const(srcB.Value & 31)
                : context.BitwiseAnd(count, Const(31));
            Operand fill = signed ? context.ShiftRightS32(srcC, Const(31)) : Const(0);
            Operand res;

            if (high)
            {
                res = signed ? context.ShiftRightS32(srcC, bits) : context.ShiftRightU32(srcC, bits);
            }
            else
            {
                res = EmitFunnelWord(context, srcA, bits, srcC, left);
            }

            if (wide || !mask)
            {
                Operand upper;

                if (high)
                {
                    upper = fill;
                }
                else if (!wide)
                {
                    // A clamped 32-bit shift returns the opposite word.
                    upper = left ? srcA : srcC;
                }
                else
                {
                    upper = left
                        ? context.ShiftLeft(srcA, bits)
                        : signed ? context.ShiftRightS32(srcC, bits) : context.ShiftRightU32(srcC, bits);

                    if (!mask)
                    {
                        upper = context.ConditionalSelect(context.ICompareLessUnsigned(count, Const(64)), upper, fill);
                    }
                }

                res = context.ConditionalSelect(context.ICompareLessUnsigned(count, Const(32)), res, upper);
            }

            context.Copy(GetDest(rd), res);

            if (writeCC)
            {
                InstEmitAluHelper.SetZnFlags(context, res, writeCC);
            }
        }

        private static Operand EmitFunnelWord(EmitterContext context, Operand low, Operand bits, Operand high, bool left)
        {
            Operand carry = left ? low : high;
            Operand inv;

            if (bits.Type == OperandType.Constant)
            {
                if (bits.Value == 0)
                {
                    return left ? high : low;
                }

                inv = Const(32 - bits.Value);
            }
            else
            {
                // Split the complementary shift into 1 + (31 - bits). Zero bits then carry no data.
                carry = left ? context.ShiftRightU32(carry, Const(1)) : context.ShiftLeft(carry, Const(1));
                inv = context.ISubtract(Const(31), bits);
            }

            return left
                ? context.BitwiseOr(context.ShiftLeft(high, bits), context.ShiftRightU32(carry, inv))
                : context.BitwiseOr(context.ShiftRightU32(low, bits), context.ShiftLeft(carry, inv));
        }

        private static void EmitShl(EmitterContext context, Operand srcA, Operand srcB, int rd, bool mask)
        {
            // Keep shift counts below 32 even when the clamped result selects zero.
            Operand bits = context.BitwiseAnd(srcB, Const(31));
            Operand res = context.ShiftLeft(srcA, bits);

            if (!mask)
            {
                // Clamped shift value.
                Operand isLessThan32 = context.ICompareLessUnsigned(srcB, Const(32));

                res = context.ConditionalSelect(isLessThan32, res, Const(0));
            }

            // TODO: X, CC.

            context.Copy(GetDest(rd), res);
        }

        private static void EmitShr(
            EmitterContext context,
            Operand srcA,
            Operand srcB,
            int rd,
            bool mask,
            bool bitReverse,
            bool isSigned)
        {
            if (bitReverse)
            {
                srcA = context.BitfieldReverse(srcA);
            }

            // Arithmetic shifts by 31 already replicate the sign into every bit.
            Operand bits = isSigned && !mask
                ? context.IMinimumU32(srcB, Const(31))
                : context.BitwiseAnd(srcB, Const(31));

            Operand res = isSigned
                ? context.ShiftRightS32(srcA, bits)
                : context.ShiftRightU32(srcA, bits);

            if (!mask && !isSigned)
            {
                Operand isLessThan32 = context.ICompareLessUnsigned(srcB, Const(32));
                res = context.ConditionalSelect(isLessThan32, res, Const(0));
            }

            // TODO: X, CC.

            context.Copy(GetDest(rd), res);
        }
    }
}
