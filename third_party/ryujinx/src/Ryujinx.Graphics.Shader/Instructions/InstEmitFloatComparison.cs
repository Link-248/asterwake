using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void DsetR(EmitterContext context)
        {
            InstDsetR op = context.GetOp<InstDsetR>();

            if (!op.WriteCC && IsComparePair(op.SrcA) && IsComparePair(op.SrcB) &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    GetSrcReg(context, op.SrcB), GetSrcReg(context, op.SrcB | 1),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.Dest, op.BVal, false);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcReg(context, op.SrcB, isFP64: true);

            EmitFset(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.Dest,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.BVal,
                op.WriteCC,
                isFP64: true);
        }

        public static void DsetI(EmitterContext context)
        {
            InstDsetI op = context.GetOp<InstDsetI>();

            if (!op.WriteCC && IsComparePair(op.SrcA) && !op.AbsB && !op.NegB &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    Const(0), Const(Imm20ToFloat(op.Imm20)),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.Dest, op.BVal, false);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20), isFP64: true);

            EmitFset(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.Dest,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.BVal,
                op.WriteCC,
                isFP64: true);
        }

        public static void DsetC(EmitterContext context)
        {
            InstDsetC op = context.GetOp<InstDsetC>();

            if (!op.WriteCC && IsComparePair(op.SrcA) && (op.CbufOffset & 1) == 0 &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), GetSrcCbuf(context, op.CbufSlot, op.CbufOffset + 1),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.Dest, op.BVal, false);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset, isFP64: true);

            EmitFset(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.Dest,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.BVal,
                op.WriteCC,
                isFP64: true);
        }

        public static void DsetpR(EmitterContext context)
        {
            InstDsetpR op = context.GetOp<InstDsetpR>();

            if (op.DestPred != op.DestPredInv && IsComparePair(op.SrcA) && IsComparePair(op.SrcB) &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    GetSrcReg(context, op.SrcB), GetSrcReg(context, op.SrcB | 1),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetpResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcReg(context, op.SrcB, isFP64: true);

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                writeCC: false,
                isFP64: true);
        }

        public static void DsetpI(EmitterContext context)
        {
            InstDsetpI op = context.GetOp<InstDsetpI>();

            if (op.DestPred != op.DestPredInv && IsComparePair(op.SrcA) && !op.AbsB && !op.NegB &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    Const(0), Const(Imm20ToFloat(op.Imm20)),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetpResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20), isFP64: true);

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                writeCC: false,
                isFP64: true);
        }

        public static void DsetpC(EmitterContext context)
        {
            InstDsetpC op = context.GetOp<InstDsetpC>();

            if (op.DestPred != op.DestPredInv && IsComparePair(op.SrcA) && (op.CbufOffset & 1) == 0 &&
                UseDoubleComparison(context, op.FComp, op.Bop))
            {
                Operand result = CompareDoubleWords(context, op.FComp, op.SrcA,
                    GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), GetSrcCbuf(context, op.CbufSlot, op.CbufOffset + 1),
                    op.AbsA, op.AbsB, op.NegA, op.NegB);
                EmitFsetpResult(context, result, op.Bop, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv);
                return;
            }

            Operand srcA = GetSrcReg(context, op.SrcA, isFP64: true);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset, isFP64: true);

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                writeCC: false,
                isFP64: true);
        }

        private static bool IsComparePair(int index)
        {
            return index == RegisterConsts.RegisterZeroIndex || ((index & 1) == 0 && index + 1 < RegisterConsts.RegisterZeroIndex);
        }

        private static bool UseDoubleComparison(EmitterContext context, FComp cmp, BoolOp logic)
        {
            return cmp is not (FComp.F or FComp.T) && logic <= BoolOp.Xor &&
                !context.TranslatorContext.GpuAccessor.QueryHostSupportsShaderFloat64();
        }

        // The software FP64 fallback normally narrows each operand to FP32.
        // Keep all 52 fraction bits for the comparison, including NaN payload bits.
        private static Operand CompareDoubleWords(
            EmitterContext context,
            FComp cmp,
            int ra,
            Operand lowB,
            Operand highB,
            bool absA,
            bool absB,
            bool negA,
            bool negB)
        {
            (Operand Low, Operand High, Operand Magnitude, Operand Nan) Prepare(Operand low, Operand high, bool abs, bool neg)
            {
                Operand mag = context.BitwiseAnd(high, Const(int.MaxValue));
                Operand inf = Const(0x7ff00000);
                Operand nan = context.BitwiseOr(context.ICompareGreaterUnsigned(mag, inf),
                    context.BitwiseAnd(context.ICompareEqual(mag, inf), context.ICompareNotEqual(low, Const(0))));
                high = abs ? mag : high;
                high = neg ? context.BitwiseExclusiveOr(high, Const(int.MinValue)) : high;
                return (low, high, mag, nan);
            }

            var left = Prepare(GetSrcReg(context, ra), GetSrcReg(context, ra | 1), absA, negA);
            var right = Prepare(lowB, highB, absB, negB);
            Operand unordered = context.BitwiseOr(left.Nan, right.Nan);
            if (cmp is FComp.Nan or FComp.Num)
            {
                return cmp == FComp.Nan ? unordered : context.BitwiseNot(unordered);
            }

            FComp relation = cmp & ~FComp.Nan;
            if (relation is FComp.Gt or FComp.Le)
            {
                (left, right) = (right, left);
            }

            // Equal words and either sign of zero compare equal. For two
            // negatives the unsigned fraction order reverses.
            Operand hiEqual = context.ICompareEqual(left.High, right.High);
            Operand same = context.BitwiseAnd(hiEqual, context.ICompareEqual(left.Low, right.Low));
            Operand mags = context.BitwiseOr(left.Magnitude, right.Magnitude);
            Operand lows = context.BitwiseOr(left.Low, right.Low);
            Operand zeros = context.ICompareEqual(context.BitwiseOr(mags, lows), Const(0));
            Operand result = context.BitwiseOr(same, zeros);
            if (relation is not (FComp.Eq or FComp.Ne))
            {
                Operand less = context.ConditionalSelect(hiEqual,
                    context.ICompareLessUnsigned(left.Low, right.Low), context.ICompareLess(left.High, right.High));
                Operand bothNegative = context.ICompareLess(context.BitwiseAnd(left.High, right.High), Const(0));
                less = context.BitwiseExclusiveOr(less, bothNegative);
                result = context.BitwiseAnd(context.BitwiseNot(result), less);
            }

            if (relation is FComp.Le or FComp.Ne or FComp.Ge)
            {
                result = context.BitwiseNot(result);
            }

            return cmp >= FComp.Nan
                ? context.BitwiseOr(unordered, result)
                : context.BitwiseAnd(context.BitwiseNot(unordered), result);
        }

        public static void FcmpR(EmitterContext context)
        {
            InstFcmpR op = context.GetOp<InstFcmpR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitFcmp(context, op.FComp, srcA, srcB, srcC, op.Dest, op.Ftz);
        }

        public static void FcmpI(EmitterContext context)
        {
            InstFcmpI op = context.GetOp<InstFcmpI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20));
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitFcmp(context, op.FComp, srcA, srcB, srcC, op.Dest, op.Ftz);
        }

        public static void FcmpC(EmitterContext context)
        {
            InstFcmpC op = context.GetOp<InstFcmpC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            Operand srcC = GetSrcReg(context, op.SrcC);

            EmitFcmp(context, op.FComp, srcA, srcB, srcC, op.Dest, op.Ftz);
        }

        public static void FcmpRc(EmitterContext context)
        {
            InstFcmpRc op = context.GetOp<InstFcmpRc>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcC);
            Operand srcC = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitFcmp(context, op.FComp, srcA, srcB, srcC, op.Dest, op.Ftz);
        }

        public static void FsetR(EmitterContext context)
        {
            InstFsetR op = context.GetOp<InstFsetR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitFset(context, op.FComp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.BVal, op.WriteCC, flush: op.Ftz);
        }

        public static void FsetC(EmitterContext context)
        {
            InstFsetC op = context.GetOp<InstFsetC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitFset(context, op.FComp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.BVal, op.WriteCC, flush: op.Ftz);
        }

        public static void FsetI(EmitterContext context)
        {
            InstFsetI op = context.GetOp<InstFsetI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20));

            EmitFset(context, op.FComp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.AbsA, op.AbsB, op.NegA, op.NegB, op.BVal, op.WriteCC, flush: op.Ftz);
        }

        public static void FsetpR(EmitterContext context)
        {
            InstFsetpR op = context.GetOp<InstFsetpR>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcReg(context, op.SrcB);

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.WriteCC, flush: op.Ftz);
        }

        public static void FsetpI(EmitterContext context)
        {
            InstFsetpI op = context.GetOp<InstFsetpI>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcImm(context, Imm20ToFloat(op.Imm20));

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.WriteCC, flush: op.Ftz);
        }

        public static void FsetpC(EmitterContext context)
        {
            InstFsetpC op = context.GetOp<InstFsetpC>();

            Operand srcA = GetSrcReg(context, op.SrcA);
            Operand srcB = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitFsetp(
                context,
                op.FComp,
                op.Bop,
                srcA,
                srcB,
                op.SrcPred,
                op.SrcPredInv,
                op.DestPred,
                op.DestPredInv,
                op.AbsA,
                op.AbsB,
                op.NegA,
                op.NegB,
                op.WriteCC, flush: op.Ftz);
        }

        public static void Hset2R(EmitterContext context)
        {
            InstHset2R op = context.GetOp<InstHset2R>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, op.BSwizzle, op.SrcB, op.NegB, op.AbsB);

            EmitHset2(context, op.Cmp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.Bval);
        }

        public static void Hset2I(EmitterContext context)
        {
            InstHset2I op = context.GetOp<InstHset2I>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, op.BimmH0, op.BimmH1);

            EmitHset2(context, op.Cmp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.Bval);
        }

        public static void Hset2C(EmitterContext context)
        {
            InstHset2C op = context.GetOp<InstHset2C>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, HalfSwizzle.F32, op.CbufSlot, op.CbufOffset, op.NegB, false);

            EmitHset2(context, op.Cmp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.Dest, op.Bval);
        }

        public static void Hsetp2R(EmitterContext context)
        {
            InstHsetp2R op = context.GetOp<InstHsetp2R>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, op.BSwizzle, op.SrcB, op.NegB, op.AbsB);

            EmitHsetp2(context, op.FComp2, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv, op.HAnd);
        }

        public static void Hsetp2I(EmitterContext context)
        {
            InstHsetp2I op = context.GetOp<InstHsetp2I>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, op.BimmH0, op.BimmH1);

            EmitHsetp2(context, op.FComp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv, op.HAnd);
        }

        public static void Hsetp2C(EmitterContext context)
        {
            InstHsetp2C op = context.GetOp<InstHsetp2C>();

            Operand[] srcA = GetHalfSrc(context, op.ASwizzle, op.SrcA, op.NegA, op.AbsA);
            Operand[] srcB = GetHalfSrc(context, HalfSwizzle.F32, op.CbufSlot, op.CbufOffset, op.NegB, op.AbsB);

            EmitHsetp2(context, op.FComp, op.Bop, srcA, srcB, op.SrcPred, op.SrcPredInv, op.DestPred, op.DestPredInv, op.HAnd);
        }

        public static void FchkR(EmitterContext context)
        {
            InstFchkR op = context.GetOp<InstFchkR>();

            EmitFchk(context, GetSrcReg(context, op.SrcA), GetSrcReg(context, op.SrcB), op.DestPred);
        }

        public static void FchkI(EmitterContext context)
        {
            InstFchkI op = context.GetOp<InstFchkI>();

            EmitFchk(context, GetSrcReg(context, op.SrcA), GetSrcImm(context, Imm20ToFloat(op.Imm20)), op.DestPred);
        }

        public static void FchkC(EmitterContext context)
        {
            InstFchkC op = context.GetOp<InstFchkC>();

            EmitFchk(context, GetSrcReg(context, op.SrcA), GetSrcCbuf(context, op.CbufSlot, op.CbufOffset), op.DestPred);
        }

        // FCHK.DIVIDE Pd, a, b: true when a / b needs the compiler's slow path, because a step of the reciprocal's refinement can leave the range of normal
        // numbers. The slow path is right for every input, so this answers true for any exponent near the ends of the range or a quotient near them.
        // The signs do not matter.
        private static void EmitFchk(EmitterContext context, Operand a, Operand b, int destPred)
        {
            Operand ea = context.BitfieldExtractU32(a, Const(23), Const(8));
            Operand eb = context.BitfieldExtractU32(b, Const(23), Const(8));

            Operand Outside(Operand value, int low, int high)
            {
                return context.ICompareGreaterUnsigned(context.ISubtract(value, Const(low)), Const(high - low));
            }

            Operand slow = context.BitwiseOr(Outside(ea, 26, 253), Outside(eb, 2, 252));
            slow = context.BitwiseOr(slow, Outside(context.ISubtract(ea, eb), -124, 125));

            context.Copy(Register(destPred, RegisterType.Predicate), slow);
        }

        private static void EmitFcmp(EmitterContext context, FComp cmpOp, Operand srcA, Operand srcB, Operand srcC, int rd, bool flush)
        {
            // Only the selector is compared as a float. Preserve the selected payload bits.
            Operand cmpRes = GetFPComparison(context, cmpOp, srcC, ConstF(0), flush: flush);

            Operand res = context.ConditionalSelect(cmpRes, srcA, srcB);

            context.Copy(GetDest(rd), res);
        }

        private static void EmitFset(
            EmitterContext context,
            FComp cmpOp,
            BoolOp logicOp,
            Operand srcA,
            Operand srcB,
            int srcPred,
            bool srcPredInv,
            int rd,
            bool absoluteA,
            bool absoluteB,
            bool negateA,
            bool negateB,
            bool boolFloat,
            bool writeCC,
            bool isFP64 = false,
            bool flush = false)
        {
            Instruction fpType = isFP64 ? Instruction.FP64 : Instruction.FP32;

            srcA = context.FPAbsNeg(srcA, absoluteA, negateA, fpType);
            srcB = context.FPAbsNeg(srcB, absoluteB, negateB, fpType);

            Operand res = GetFPComparison(context, cmpOp, srcA, srcB, fpType, flush);
            EmitFsetResult(context, res, logicOp, srcPred, srcPredInv, rd, boolFloat, writeCC);
        }

        private static void EmitFsetResult(
            EmitterContext context, Operand res, BoolOp logicOp, int srcPred, bool srcPredInv, int rd, bool boolFloat, bool writeCC)
        {
            Operand pred = GetPredicate(context, srcPred, srcPredInv);

            EmitBooleanResult(context, GetPredLogicalOp(context, logicOp, res, pred), rd, boolFloat, writeCC);
        }

        // A comparison's result as a register: 1.0 / 0.0 or all ones / zero, and the condition codes of that value
        private static void EmitBooleanResult(EmitterContext context, Operand res, int rd, bool boolFloat, bool writeCC)
        {
            Operand dest = GetDest(rd);

            if (boolFloat)
            {
                res = context.ConditionalSelect(res, ConstF(1), Const(0));

                context.Copy(dest, res);

                SetFPZnFlags(context, res, writeCC);
            }
            else
            {
                context.Copy(dest, res);

                SetZnFlags(context, res, writeCC, extended: false);
            }
        }

        private static void EmitFsetp(
            EmitterContext context,
            FComp cmpOp,
            BoolOp logicOp,
            Operand srcA,
            Operand srcB,
            int srcPred,
            bool srcPredInv,
            int destPred,
            int destPredInv,
            bool absoluteA,
            bool absoluteB,
            bool negateA,
            bool negateB,
            bool writeCC,
            bool isFP64 = false,
            bool flush = false)
        {
            Instruction fpType = isFP64 ? Instruction.FP64 : Instruction.FP32;

            srcA = context.FPAbsNeg(srcA, absoluteA, negateA, fpType);
            srcB = context.FPAbsNeg(srcB, absoluteB, negateB, fpType);

            Operand p0Res = GetFPComparison(context, cmpOp, srcA, srcB, fpType, flush);
            EmitFsetpResult(context, p0Res, logicOp, srcPred, srcPredInv, destPred, destPredInv);
        }

        private static void EmitFsetpResult(
            EmitterContext context, Operand p0Res, BoolOp logicOp, int srcPred, bool srcPredInv, int destPred, int destPredInv)
        {
            Operand p1Res = context.BitwiseNot(p0Res);
            Operand pred = GetPredicate(context, srcPred, srcPredInv);

            p0Res = GetPredLogicalOp(context, logicOp, p0Res, pred);
            p1Res = GetPredLogicalOp(context, logicOp, p1Res, pred);

            context.Copy(Register(destPred, RegisterType.Predicate), p0Res);
            context.Copy(Register(destPredInv, RegisterType.Predicate), p1Res);
        }

        private static void EmitHset2(
            EmitterContext context,
            FComp cmpOp,
            BoolOp logicOp,
            Operand[] srcA,
            Operand[] srcB,
            int srcPred,
            bool srcPredInv,
            int rd,
            bool boolFloat)
        {
            Operand[] res = new Operand[2];

            res[0] = GetFPComparison(context, cmpOp, srcA[0], srcB[0]);
            res[1] = GetFPComparison(context, cmpOp, srcA[1], srcB[1]);

            Operand pred = GetPredicate(context, srcPred, srcPredInv);

            res[0] = GetPredLogicalOp(context, logicOp, res[0], pred);
            res[1] = GetPredLogicalOp(context, logicOp, res[1], pred);

            if (boolFloat)
            {
                res[0] = context.ConditionalSelect(res[0], ConstF(1), Const(0));
                res[1] = context.ConditionalSelect(res[1], ConstF(1), Const(0));

                context.Copy(GetDest(rd), context.PackHalf2x16(res[0], res[1]));
            }
            else
            {
                Operand low = context.BitwiseAnd(res[0], Const(0xffff));
                Operand high = context.ShiftLeft(res[1], Const(16));

                Operand packed = context.BitwiseOr(low, high);

                context.Copy(GetDest(rd), packed);
            }
        }

        private static void EmitHsetp2(
            EmitterContext context,
            FComp cmpOp,
            BoolOp logicOp,
            Operand[] srcA,
            Operand[] srcB,
            int srcPred,
            bool srcPredInv,
            int destPred,
            int destPredInv,
            bool hAnd)
        {
            Operand p0Res = GetFPComparison(context, cmpOp, srcA[0], srcB[0]);
            Operand p1Res = GetFPComparison(context, cmpOp, srcA[1], srcB[1]);

            if (hAnd)
            {
                p0Res = context.BitwiseAnd(p0Res, p1Res);
                p1Res = context.BitwiseNot(p0Res);
            }

            Operand pred = GetPredicate(context, srcPred, srcPredInv);

            p0Res = GetPredLogicalOp(context, logicOp, p0Res, pred);
            p1Res = GetPredLogicalOp(context, logicOp, p1Res, pred);

            context.Copy(Register(destPred, RegisterType.Predicate), p0Res);
            context.Copy(Register(destPredInv, RegisterType.Predicate), p1Res);
        }

        private static Operand GetFPComparison(
            EmitterContext context,
            FComp cond,
            Operand srcA,
            Operand srcB,
            Instruction fpType = Instruction.FP32,
            bool flush = false)
        {
            Operand res;

            if (cond == FComp.T)
            {
                res = Const(IrConsts.True);
            }
            else if (cond == FComp.F)
            {
                res = Const(IrConsts.False);
            }
            else if (cond is FComp.Nan or FComp.Num)
            {
                res = context.BitwiseOr(context.IsNan(srcA, fpType), context.IsNan(srcB, fpType));

                if (cond == FComp.Num)
                {
                    res = context.BitwiseNot(res);
                }
            }
            else
            {
                if (flush && fpType == Instruction.FP32)
                {
                    const int MinNormal = 1 << 23;

                    if (srcB.Type == OperandType.Constant)
                    {
                        // Flushing cannot change the ordering against a nonzero normal.
                        // Compare against the boundary directly for RZ and tiny literals.
                        if ((srcB.Value & int.MaxValue) < MinNormal)
                        {
                            FComp ordered = cond & ~FComp.Nan;
                            if (ordered is FComp.Eq or FComp.Ne)
                            {
                                srcA = context.FPAbsolute(srcA);
                            }

                            srcB = Const(ordered is FComp.Lt or FComp.Ge ? MinNormal | int.MinValue : MinNormal);
                            cond = (cond & FComp.Nan) | (ordered switch
                            {
                                FComp.Lt => FComp.Le,
                                FComp.Gt or FComp.Ne => FComp.Ge,
                                FComp.Ge => FComp.Gt,
                                _ => FComp.Lt,
                            });
                        }
                    }
                    else
                    {
                        Operand Flush(Operand value)
                        {
                            // Both signs of zero compare identically.
                            Operand tiny = context.FPCompareLess(context.FPAbsolute(value), Const(MinNormal));
                            return context.ConditionalSelect(tiny, Const(0), value);
                        }

                        srcA = Flush(srcA);
                        srcB = Flush(srcB);
                    }
                }

                Instruction inst = (cond & ~FComp.Nan) switch
                {
                    FComp.Lt => Instruction.CompareLess,
                    FComp.Eq => Instruction.CompareEqual,
                    FComp.Le => Instruction.CompareLessOrEqual,
                    FComp.Gt => Instruction.CompareGreater,
                    FComp.Ne => Instruction.CompareNotEqual,
                    FComp.Ge => Instruction.CompareGreaterOrEqual,
                    _ => throw new ArgumentException($"Unexpected condition \"{cond}\"."),
                };
                res = context.Add(inst | fpType, Local(), srcA, srcB);

                if ((cond & FComp.Nan) != 0)
                {
                    res = context.BitwiseOr(res, context.IsNan(srcA, fpType));
                    res = context.BitwiseOr(res, context.IsNan(srcB, fpType));
                }
            }

            return res;
        }
    }
}
