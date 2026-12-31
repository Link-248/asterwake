using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void B2r(EmitterContext context)
        {
            context.GetOp<InstB2r>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction B2r is not implemented.");
        }

        public static void Bpt(EmitterContext context)
        {
            context.GetOp<InstBpt>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Bpt is not implemented.");
        }

        public static void Cctl(EmitterContext context)
        {
            context.GetOp<InstCctl>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Cctl is not implemented.");
        }

        public static void Cctll(EmitterContext context)
        {
            context.GetOp<InstCctll>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Cctll is not implemented.");
        }

        public static void Cctlt(EmitterContext context)
        {
            context.GetOp<InstCctlt>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Cctlt is not implemented.");
        }

        public static void Getcrsptr(EmitterContext context)
        {
            context.GetOp<InstGetcrsptr>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Getcrsptr is not implemented.");
        }

        public static void Getlmembase(EmitterContext context)
        {
            context.GetOp<InstGetlmembase>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Getlmembase is not implemented.");
        }

        public static void Ide(EmitterContext context)
        {
            context.GetOp<InstIde>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Ide is not implemented.");
        }

        public static void IdpR(EmitterContext context)
        {
            InstIdpR op = context.GetOp<InstIdpR>();
            if (((context.CurrOp.RawOpCode >> 28) & 0x7ff) != 0)
            {
                throw new NotSupportedException("IDP register modifier");
            }

            EmitIdp(context, op.Dest, op.SrcA, GetSrcReg(context, op.SrcB), op.SrcC,
                op.IsDp, op.IsHi, op.SrcASign, op.SrcBSign);
        }

        public static void IdpC(EmitterContext context)
        {
            InstIdpC op = context.GetOp<InstIdpC>();
            // Only the first 18 banks are guest constant buffers on this path.
            if (op.CbufSlot >= 18)
            {
                throw new NotSupportedException($"IDP constant bank c[{op.CbufSlot}]");
            }

            EmitIdp(context, op.Dest, op.SrcA, GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), op.SrcC,
                op.IsDp, op.IsHi, op.SrcASign, op.SrcBSign);
        }

        private static void EmitIdp(EmitterContext context, int rd, int ra, Operand b, int rc,
            bool twoWay, bool high, bool signedA, bool signedB)
        {
            if (high && !twoWay)
            {
                throw new NotSupportedException("IDP.4A high selector");
            }

            Operand Lane(Operand value, int offset, int width, bool signed)
            {
                return signed
                    ? context.BitfieldExtractS32(value, Const(offset), Const(width))
                    : context.BitfieldExtractU32(value, Const(offset), Const(width));
            }

            // IDP.2A pairs both halfwords of A with the low or high byte pair of B.
            // IDP.4A pairs all bytes. The accumulator wraps to 32 bits in either mode.
            Operand a = GetSrcReg(context, ra);
            Operand sum = GetSrcReg(context, rc);
            int widthA = twoWay ? 16 : 8;
            int startB = high ? 16 : 0;

            for (int i = 0; i < 32 / widthA; i++)
            {
                Operand x = Lane(a, i * widthA, widthA, signedA);
                Operand y = Lane(b, startB + i * 8, 8, signedB);
                sum = context.IAdd(sum, context.IMultiply(x, y));
            }

            context.Copy(GetDest(rd), sum);
        }

        public static void Jcal(EmitterContext context)
        {
            context.GetOp<InstJcal>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Jcal is not implemented.");
        }

        public static void Jmp(EmitterContext context)
        {
            context.GetOp<InstJmp>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Jmp is not implemented.");
        }

        public static void Jmx(EmitterContext context)
        {
            context.GetOp<InstJmx>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Jmx is not implemented.");
        }

        public static void Lepc(EmitterContext context)
        {
            context.GetOp<InstLepc>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Lepc is not implemented.");
        }

        public static void PrmtR(EmitterContext context)
        {
            InstPrmtR op = context.GetOp<InstPrmtR>();
            Operand sel = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            context.Copy(GetDest(op.Dest), PermuteBytes(context, op.PMode, GetSrcReg(context, op.SrcA), sel, srcC));
        }

        public static void PrmtI(EmitterContext context)
        {
            InstPrmtI op = context.GetOp<InstPrmtI>();
            Operand sel = Const(op.Imm20);
            Operand srcC = GetSrcReg(context, op.SrcC);

            context.Copy(GetDest(op.Dest), PermuteBytes(context, op.PMode, GetSrcReg(context, op.SrcA), sel, srcC));
        }

        public static void PrmtC(EmitterContext context)
        {
            InstPrmtC op = context.GetOp<InstPrmtC>();
            Operand sel = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            context.Copy(GetDest(op.Dest), PermuteBytes(context, op.PMode, GetSrcReg(context, op.SrcA), sel, srcC));
        }

        public static void PrmtRc(EmitterContext context)
        {
            InstPrmtRc op = context.GetOp<InstPrmtRc>();
            Operand sel = GetSrcReg(context, op.SrcC);
            Operand srcC = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            context.Copy(GetDest(op.Dest), PermuteBytes(context, op.PMode, GetSrcReg(context, op.SrcA), sel, srcC));
        }

        // Maxwell and Ampere PRMT put the control between the low and high words.
        // PTX prmt.b32: only indexed mode uses four nibbles, each selecting a byte or its sign.
        private static Operand PermuteBytes(EmitterContext context, PMode mode, Operand srcA, Operand sel, Operand srcC)
        {
            if (mode != 0)
            {
                return PermuteSpecial(context, mode, srcA, sel, srcC);
            }

            Operand res = Const(0);

            for (int i = 0; i < 4; i++)
            {
                Operand byteValue;

                if (sel.Type == OperandType.Constant)
                {
                    int s = (sel.Value >> (i * 4)) & 0xf;
                    Operand src = (s & 4) != 0 ? srcC : srcA;
                    byteValue = context.BitfieldExtractU32(src, Const((s & 3) * 8), Const(8));

                    if ((s & 8) != 0)
                    {
                        byteValue = context.ShiftRightS32(context.ShiftLeft(byteValue, Const(24)), Const(31));
                    }
                }
                else
                {
                    Operand s = context.BitfieldExtractU32(sel, Const(i * 4), Const(4));
                    Operand src = context.ConditionalSelect(context.ICompareNotEqual(context.BitwiseAnd(s, Const(4)), Const(0)), srcC, srcA);
                    byteValue = context.BitfieldExtractU32(src, context.ShiftLeft(context.BitwiseAnd(s, Const(3)), Const(3)), Const(8));
                    Operand sign = context.ShiftRightS32(context.ShiftLeft(byteValue, Const(24)), Const(31));
                    byteValue = context.ConditionalSelect(context.ICompareNotEqual(context.BitwiseAnd(s, Const(8)), Const(0)), sign, byteValue);
                }

                res = context.BitwiseOr(res, context.ShiftLeft(context.BitwiseAnd(byteValue, Const(0xff)), Const(i * 8)));
            }

            return res;
        }

        private static Operand PermuteSpecial(EmitterContext context, PMode mode, Operand srcA, Operand sel, Operand srcC)
        {
            // RC8 and RC16 repeat one byte or halfword from the low word.
            if (mode is PMode.Rc8 or PMode.Rc16)
            {
                bool half = mode == PMode.Rc16;
                Operand offset = context.ShiftLeft(context.BitwiseAnd(sel, Const(half ? 1 : 3)), Const(half ? 4 : 3));
                Operand part = context.BitfieldExtractU32(srcA, offset, Const(half ? 16 : 8));

                return context.IMultiply(part, Const(half ? 0x00010001 : 0x01010101));
            }

            Operand start = context.BitwiseAnd(sel, Const(3));
            Operand result = Const(0);

            for (int i = 0; i < 4; i++)
            {
                // Forward and backward extraction wrap within the eight-byte pair.
                // Edge clamp stays within srcA, extending the selected byte to one edge.
                Operand index = mode switch
                {
                    PMode.F4e => context.IAdd(start, Const(i)),
                    PMode.B4e => context.ISubtract(start, Const(i)),
                    PMode.Ecl => context.IMaximumU32(start, Const(i)),
                    PMode.Ecr => context.IMinimumU32(start, Const(i)),
                    _ => throw new NotSupportedException($"PRMT mode {(int)mode}"),
                };

                Operand src = srcA;
                if (mode is PMode.F4e or PMode.B4e)
                {
                    Operand high = context.ICompareNotEqual(context.BitwiseAnd(index, Const(4)), Const(0));
                    src = context.ConditionalSelect(high, srcC, srcA);
                    index = context.BitwiseAnd(index, Const(3));
                }

                Operand value = context.BitfieldExtractU32(src, context.ShiftLeft(index, Const(3)), Const(8));
                result = context.BitwiseOr(result, context.ShiftLeft(value, Const(i * 8)));
            }

            return result;
        }

        public static void R2b(EmitterContext context)
        {
            context.GetOp<InstR2b>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction R2b is not implemented.");
        }

        public static void Ram(EmitterContext context)
        {
            context.GetOp<InstRam>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Ram is not implemented.");
        }

        public static void Rtt(EmitterContext context)
        {
            context.GetOp<InstRtt>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Rtt is not implemented.");
        }

        public static void Sam(EmitterContext context)
        {
            context.GetOp<InstSam>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Sam is not implemented.");
        }

        public static void Setcrsptr(EmitterContext context)
        {
            context.GetOp<InstSetcrsptr>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Setcrsptr is not implemented.");
        }

        public static void Setlmembase(EmitterContext context)
        {
            context.GetOp<InstSetlmembase>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Setlmembase is not implemented.");
        }

        public static void Stp(EmitterContext context)
        {
            context.GetOp<InstStp>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Stp is not implemented.");
        }

        public static void Txa(EmitterContext context)
        {
            context.GetOp<InstTxa>();

            context.TranslatorContext.GpuAccessor.Log("Shader instruction Txa is not implemented.");
        }

        public static void Votevtg(EmitterContext context)
        {
            context.GetOp<InstVotevtg>();

            // This instruction is proprietary and will not be implemented. Commenting it out to avoid false reports.
            //context.TranslatorContext.GpuAccessor.Log("Shader instruction Votevtg is not implemented.");
        }
    }
}
