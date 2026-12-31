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
        public static void F2fR(EmitterContext context)
        {
            InstF2fR op = context.GetOp<InstF2fR>();

            Operand src = UnpackReg(context, op.SrcFmt, op.Sh, op.SrcB);

            EmitF2F(context, op.SrcFmt, op.DstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB, op.Sat,
                roundedHalf: op.SrcFmt == DstFmt.F32 && op.RoundMode == 0 && !op.WriteCC && !op.Ftz && !op.Sh);
        }

        public static void F2fI(EmitterContext context)
        {
            InstF2fI op = context.GetOp<InstF2fI>();

            Operand src = UnpackImm(context, op.SrcFmt, op.Sh, Imm20ToFloat(op.Imm20));

            EmitF2F(context, op.SrcFmt, op.DstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB, op.Sat,
                roundedHalf: op.SrcFmt == DstFmt.F32 && op.RoundMode == 0 && !op.WriteCC && !op.Ftz && !op.Sh);
        }

        public static void F2fC(EmitterContext context)
        {
            InstF2fC op = context.GetOp<InstF2fC>();

            Operand src = UnpackCbuf(context, op.SrcFmt, op.Sh, op.CbufSlot, op.CbufOffset);

            EmitF2F(context, op.SrcFmt, op.DstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB, op.Sat,
                roundedHalf: op.SrcFmt == DstFmt.F32 && op.RoundMode == 0 && !op.WriteCC && !op.Ftz && !op.Sh);
        }

        public static void F2iR(EmitterContext context)
        {
            InstF2iR op = context.GetOp<InstF2iR>();

            bool half = op.SrcFmt == DstFmt.F16 && !op.WriteCC && !op.Ftz;
            Operand src;
            if (half && op.IDstFmt is IDstFmt.U8 or IDstFmt.S8)
            {
                // Keep the selected lane's rounding when a preceding instruction packed the register.
                // A direct unpack lets PropagatePack substitute the original, unrounded FP32 operand.
                Operand lane = context.BitwiseAnd(GetSrcReg(context, op.SrcB), Const(op.Sh ? -65536 : 65535));
                src = op.Sh ? context.UnpackHalf2x16High(lane) : context.UnpackHalf2x16Low(lane);
                ((Operation)src.AsgOp).IsHalfByteSource = !op.Sh;
            }
            else
            {
                src = UnpackReg(context, op.SrcFmt, op.Sh, op.SrcB);
            }

            EmitF2I(context, op.SrcFmt, op.IDstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB,
                maxwell: half || (op.SrcFmt == DstFmt.F32 && !op.WriteCC && !op.Sh), flush: op.Ftz);
        }

        public static void F2iI(EmitterContext context)
        {
            InstF2iI op = context.GetOp<InstF2iI>();

            Operand src = UnpackImm(context, op.SrcFmt, op.Sh, Imm20ToFloat(op.Imm20));

            EmitF2I(context, op.SrcFmt, op.IDstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB,
                // The split immediate carries its own sign and has no source modifiers.
                maxwell: op.SrcFmt == DstFmt.F32 && !op.Sh && !op.WriteCC && !op.AbsB && !op.NegB, flush: op.Ftz);
        }

        public static void F2iC(EmitterContext context)
        {
            InstF2iC op = context.GetOp<InstF2iC>();

            Operand src = UnpackCbuf(context, op.SrcFmt, op.Sh, op.CbufSlot, op.CbufOffset);

            EmitF2I(context, op.SrcFmt, op.IDstFmt, op.RoundMode, src, op.Dest, op.AbsB, op.NegB,
                maxwell: !op.WriteCC && (op.SrcFmt == DstFmt.F16 ? !op.Ftz : !op.Sh), flush: op.Ftz);
        }

        public static void I2fR(EmitterContext context)
        {
            InstI2fR op = context.GetOp<InstI2fR>();

            Operand src = GetSrcReg(context, op.SrcB);
            if ((op.SrcB & 1) == 0 && op.SrcB <= 252 &&
                CanEmitI2fPair(op.ISrcFmt, op.DstFmt, op.Dest, op.ByteSel, op.AbsB, op.NegB, op.RoundMode, op.WriteCC))
            {
                EmitI2fPair(context, src, GetSrcReg(context, op.SrcB + 1), op.ISrcFmt, op.DstFmt, op.Dest, op.RoundMode);
                return;
            }

            EmitI2F(context, op.ISrcFmt, op.DstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.RoundMode, op.WriteCC);
        }

        public static void I2fI(EmitterContext context)
        {
            InstI2fI op = context.GetOp<InstI2fI>();

            Operand src = GetSrcImm(context, Imm20ToSInt(op.Imm20));

            EmitI2F(context, op.ISrcFmt, op.DstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.RoundMode, op.WriteCC);
        }

        public static void I2fC(EmitterContext context)
        {
            InstI2fC op = context.GetOp<InstI2fC>();

            Operand src = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);
            if ((op.CbufOffset & 1) == 0 &&
                CanEmitI2fPair(op.ISrcFmt, op.DstFmt, op.Dest, op.ByteSel, op.AbsB, op.NegB, op.RoundMode, op.WriteCC))
            {
                EmitI2fPair(context, src, GetSrcCbuf(context, op.CbufSlot, op.CbufOffset + 1), op.ISrcFmt, op.DstFmt, op.Dest, op.RoundMode);
                return;
            }

            EmitI2F(context, op.ISrcFmt, op.DstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.RoundMode, op.WriteCC);
        }

        public static void I2iR(EmitterContext context)
        {
            InstI2iR op = context.GetOp<InstI2iR>();

            Operand src = GetSrcReg(context, op.SrcB);

            EmitI2I(context, op.ISrcFmt, op.IDstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.Sat, op.WriteCC);
        }

        public static void I2iI(EmitterContext context)
        {
            InstI2iI op = context.GetOp<InstI2iI>();

            int immediate = Imm20ToSInt(op.Imm20);
            if (op.Sat && op.NegB && !op.AbsB && !op.WriteCC && op.ByteSel == ByteSel.B0 &&
                op.ISrcFmt == ISrcDstFmt.S32 && op.IDstFmt is ISrcDstFmt.U8 or ISrcDstFmt.U16 or ISrcDstFmt.U32)
            {
                // A signed 20-bit literal can always be negated exactly before saturation.
                int value = (int)Math.Clamp(-(long)immediate, 0L, GetIntMax(op.IDstFmt));
                context.Copy(GetDest(op.Dest), Const(value));
                return;
            }

            Operand src = GetSrcImm(context, immediate);

            EmitI2I(context, op.ISrcFmt, op.IDstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.Sat, op.WriteCC);
        }

        public static void I2iC(EmitterContext context)
        {
            InstI2iC op = context.GetOp<InstI2iC>();

            Operand src = GetSrcCbuf(context, op.CbufSlot, op.CbufOffset);

            EmitI2I(context, op.ISrcFmt, op.IDstFmt, src, op.ByteSel, op.Dest, op.AbsB, op.NegB, op.Sat, op.WriteCC);
        }

        private static void EmitF2F(
            EmitterContext context,
            DstFmt srcType,
            DstFmt dstType,
            IntegerRound roundingMode,
            Operand src,
            int rd,
            bool absolute,
            bool negate,
            bool saturate,
            bool roundedHalf = false)
        {
            Operand srcB = context.FPAbsNeg(src, absolute, negate, srcType.ToInstFPType());

            if (srcType == dstType)
            {
                srcB = roundingMode switch
                {
                    IntegerRound.Round => context.FPRound(srcB, srcType.ToInstFPType()),
                    IntegerRound.Floor => context.FPFloor(srcB, srcType.ToInstFPType()),
                    IntegerRound.Ceil => context.FPCeiling(srcB, srcType.ToInstFPType()),
                    IntegerRound.Trunc => context.FPTruncate(srcB, srcType.ToInstFPType()),
                    _ => srcB,
                };
            }

            // We don't need to handle conversions between FP16 <-> FP32
            // since we do FP16 operations as FP32 directly.
            // FP16 <-> FP64 conversions are invalid.
            if (srcType == DstFmt.F32 && dstType == DstFmt.F64)
            {
                srcB = context.FP32ConvertToFP64(srcB);
            }
            else if (srcType == DstFmt.F64 && dstType == DstFmt.F32)
            {
                srcB = context.FP64ConvertToFP32(srcB);
            }

            srcB = context.FPSaturate(srcB, saturate, dstType.ToInstFPType());

            // Narrowed to a half, bits 39 to 40 say which way: 1 down, 2 up, 3 towards zero
            if (srcType == DstFmt.F32 && dstType == DstFmt.F16 && ((int)roundingMode & 3) != 0)
            {
                context.Copy(GetDest(rd), APackHalf(context, srcB, (int)roundingMode & 3));
                return;
            }

            WriteFP(context, dstType, srcB, rd, roundedHalf);

            // TODO: CC.
        }

        private static void EmitF2I(
            EmitterContext context,
            DstFmt srcType,
            IDstFmt dstType,
            RoundMode2 roundingMode,
            Operand src,
            int rd,
            bool absolute,
            bool negate,
            bool maxwell = false,
            bool flush = false)
        {
            if (dstType == IDstFmt.U64)
            {
                context.TranslatorContext.GpuAccessor.Log("Unimplemented 64-bits F2I.");
            }

            Instruction fpType = srcType.ToInstFPType();

            bool maxwellF32 = maxwell && srcType == DstFmt.F32 &&
                              (src.Type != OperandType.Constant || float.IsFinite(src.AsFloat()));
            bool fullWidth = maxwellF32 && dstType is IDstFmt.U32 or IDstFmt.S32;
            // Both packed half lanes are unpacked to exact FP32 values before rounding.
            bool byteResult = (maxwellF32 || (maxwell && srcType == DstFmt.F16)) &&
                              dstType is IDstFmt.U8 or IDstFmt.S8;
            bool isSignedInt = dstType is IDstFmt.S16 or IDstFmt.S32 or IDstFmt.S64 ||
                               (byteResult && dstType == IDstFmt.S8);
            bool isSmallInt = dstType is IDstFmt.U16 or IDstFmt.S16;
            bool narrow = byteResult || (maxwellF32 && isSmallInt);
            bool nonpositive = absolute && negate;

            if ((fullWidth || (narrow && flush)) && src.Type == OperandType.Constant && !absolute && !negate)
            {
                // F20 constants are exact in double, including the region around the 32-bit bounds.
                double value = flush && (src.Value & int.MaxValue) < 0x00800000 ? 0 : src.AsFloat();
                double rounded = roundingMode switch
                {
                    RoundMode2.Round => Math.Round(value),
                    RoundMode2.Floor => Math.Floor(value),
                    RoundMode2.Ceil => Math.Ceiling(value),
                    _ => Math.Truncate(value),
                };

                long result = (long)Math.Clamp(rounded, GetIntMin(dstType), GetIntMax(dstType));
                context.Copy(GetDest(rd), Const(unchecked((int)result)));
                return;
            }

            // -abs(x) cannot exceed zero. Its unsigned conversion saturates to zero.
            if (fullWidth && nonpositive && !isSignedInt)
            {
                context.Copy(GetDest(rd), Const(0));
                return;
            }

            bool clampBeforeCast = narrow || (fullWidth && nonpositive);

            Operand srcB = context.FPAbsNeg(src, absolute, negate, fpType);

            // Only floor and ceil can distinguish a subnormal from zero in an integer result.
            if (clampBeforeCast && flush &&
                ((roundingMode == RoundMode2.Floor && isSignedInt && (!absolute || negate)) ||
                 (roundingMode == RoundMode2.Ceil && !nonpositive)))
            {
                Operand tiny = context.FPCompareLess(context.FPAbsolute(srcB), Const(0x00800000));
                srcB = context.ConditionalSelect(tiny, Const(0), srcB);
            }

            else if (!flush && fullWidth && nonpositive && roundingMode == RoundMode2.Floor)
            {
                // Read the original bits. Even FAbs may flush a subnormal before floor sees it.
                Operand magnitude = context.BitwiseAnd(src, Const(int.MaxValue));
                Operand tiny = context.ICompareLessUnsigned(context.ISubtract(magnitude, Const(1)), Const(0x007fffff));
                srcB = context.ConditionalSelect(tiny, ConstF(-1), srcB);
            }
            else if (byteResult && srcType == DstFmt.F16 && !absolute && !negate &&
                     (roundingMode == RoundMode2.Ceil || (isSignedInt && roundingMode == RoundMode2.Floor)))
            {
                // Direct rounding can execute at half precision. Widen only the nonzero
                // subnormals whose integer result depends on their sign, preserving both zeros.
                bool floor = roundingMode == RoundMode2.Floor;
                Operand offset = context.ISubtract(src, Const(floor ? int.MinValue + 1 : 1));
                Operand tiny = context.ICompareLessUnsigned(offset, Const(0x387fffff));
                srcB = context.ConditionalSelect(tiny, ConstF(floor ? -1 : 1), srcB);
            }

            srcB = roundingMode switch
            {
                RoundMode2.Round => context.FPRound(srcB, fpType),
                RoundMode2.Floor => context.FPFloor(srcB, fpType),
                RoundMode2.Ceil => context.FPCeiling(srcB, fpType),
                RoundMode2.Trunc when !clampBeforeCast => context.FPTruncate(srcB, fpType),
                _ => srcB,
            };

            if (narrow)
            {
                // All narrow endpoints are exact floats. Clamp before converting to avoid overflow.
                srcB = context.Add(fpType | Instruction.Clamp, Local(), srcB, ConstF(GetIntMin(dstType)), ConstF(GetIntMax(dstType)));
            }
            else if (fullWidth && nonpositive)
            {
                srcB = context.FPMaximum(srcB, ConstF(int.MinValue));
            }
            else if (!isSignedInt)
            {
                // Negative float to uint cast is undefined, so we clamp the value before conversion.
                Operand c0 = srcType == DstFmt.F64 ? context.PackDouble2x32(0.0) : ConstF(0);

                srcB = context.FPMaximum(srcB, c0, fpType);
            }

            if (srcType == DstFmt.F64)
            {
                srcB = isSignedInt
                    ? context.FP64ConvertToS32(srcB)
                    : context.FP64ConvertToU32(srcB);
            }
            else
            {
                srcB = isSignedInt
                    ? context.FP32ConvertToS32(srcB)
                    : context.FP32ConvertToU32(srcB);
            }

            if (isSmallInt && !clampBeforeCast)
            {
                int min = (int)GetIntMin(dstType);
                int max = (int)GetIntMax(dstType);

                srcB = isSignedInt
                    ? context.IClampS32(srcB, Const(min), Const(max))
                    : context.IClampU32(srcB, Const(min), Const(max));
            }

            Operand dest = GetDest(rd);

            context.Copy(dest, srcB);

            // TODO: CC.
        }

        private static bool CanEmitI2fPair(ISrcFmt srcType, DstFmt dstType, int rd, ByteSel byteSel,
            bool absolute, bool negate, RoundMode mode, bool writeCC)
        {
            return srcType is ISrcFmt.S64 or ISrcFmt.U64 &&
                   (dstType == DstFmt.F32 || (dstType == DstFmt.F64 && (rd & 1) == 0 && rd <= 252)) &&
                   byteSel == ByteSel.B0 && !absolute && !negate && !writeCC &&
                   (mode == RoundMode.Rn || (mode == RoundMode.Rp && srcType == ISrcFmt.U64 && dstType == DstFmt.F32));
        }

        private static void EmitI2fPair(EmitterContext context, Operand low, Operand high, ISrcFmt srcType,
            DstFmt dstType, int rd, RoundMode mode)
        {
            bool single = dstType == DstFmt.F32;
            var result = ConvertIntegerPair(context, low, high, srcType == ISrcFmt.S64, single, (int)mode);
            context.Copy(GetDest(rd), result.Low);
            if (!single)
            {
                context.Copy(GetDest(rd + 1), result.High);
            }
        }

        private static void EmitI2F(
            EmitterContext context,
            ISrcFmt srcType,
            DstFmt dstType,
            Operand src,
            ByteSel byteSelection,
            int rd,
            bool absolute,
            bool negate,
            RoundMode roundMode = RoundMode.Rn,
            bool writeCC = false)
        {
            bool isSignedInt =
                srcType is ISrcFmt.S8 or
                ISrcFmt.S16 or
                ISrcFmt.S32 or
                ISrcFmt.S64;
            bool isSmallInt =
                srcType is ISrcFmt.U16 or
                ISrcFmt.S16 or
                ISrcFmt.U8 or
                ISrcFmt.S8;

            // TODO: Handle S/U64.

            Operand srcB = context.IAbsNeg(src, absolute, negate);

            if (isSmallInt)
            {
                int size = srcType is ISrcFmt.U16 or ISrcFmt.S16 ? 16 : 8;

                srcB = isSignedInt
                    ? context.BitfieldExtractS32(srcB, Const((int)byteSelection * 8), Const(size))
                    : context.BitfieldExtractU32(srcB, Const((int)byteSelection * 8), Const(size));
            }

            if (dstType == DstFmt.F16 && (srcType is ISrcFmt.S16 or ISrcFmt.U16 or ISrcFmt.S32 or ISrcFmt.U32) &&
                byteSelection == ByteSel.B0 && !absolute && !negate && !writeCC && roundMode != RoundMode.Rn)
            {
                if (isSmallInt && src.Type == OperandType.Constant)
                {
                    // Fold the B0 halfword of a sign-extended 20-bit literal before rounding.
                    srcB = Const(isSignedInt ? (int)(short)src.Value : (ushort)src.Value);
                }

                context.Copy(GetDest(rd), DirectedIntegerHalf(context, srcB, isSignedInt, roundMode, isSmallInt));
                return;
            }

            if (dstType == DstFmt.F64)
            {
                srcB = isSignedInt
                    ? context.IConvertS32ToFP64(srcB)
                    : context.IConvertU32ToFP64(srcB);
            }
            else if (dstType == DstFmt.F32 && (srcType is ISrcFmt.S32 or ISrcFmt.U32) &&
                     byteSelection == ByteSel.B0 && !absolute && !negate && !writeCC && roundMode != RoundMode.Rn)
            {
                srcB = ConvertDirectedI2F(context, srcB, isSignedInt, roundMode);
            }
            else
            {
                srcB = isSignedInt
                    ? context.IConvertS32ToFP32(srcB)
                    : context.IConvertU32ToFP32(srcB);
            }

            WriteFP(context, dstType, srcB, rd);

            // TODO: CC.
        }

        private static Operand DirectedIntegerHalf(EmitterContext context, Operand src, bool signed, RoundMode mode, bool halfword)
        {
            // Every integer in binary16 range is exact in binary32. Nonzero integers
            // are normal, so subtract the bias difference and drop 13 fraction bits.
            // Out-of-range values clamp to max finite or infinity in the chosen direction.
            const int rebase = 112 << 23;
            if (src.Type == OperandType.Constant)
            {
                long value = signed ? src.Value : (long)(uint)src.Value;
                bool up = mode == (value < 0 ? RoundMode.Rm : RoundMode.Rp);
                int bits = BitConverter.SingleToInt32Bits(Math.Abs(value));
                int code = Math.Clamp((bits - rebase + (up ? 0x1fff : 0)) >> 13, 0, up ? 0x7c00 : 0x7bff);
                return Const(code | (value < 0 ? 0x8000 : 0));
            }

            Operand fp = signed ? context.IConvertS32ToFP32(src) : context.IConvertU32ToFP32(src);
            Operand magnitude = signed ? context.BitwiseAnd(fp, Const(int.MaxValue)) : fp;
            Operand sign = signed ? context.ShiftRightS32(src, Const(31)) : Const(0);
            Operand away = mode switch
            {
                RoundMode.Rm => sign,
                RoundMode.Rp => signed ? context.BitwiseNot(sign) : Const(-1),
                _ => Const(0),
            };

            Operand bias = context.BitwiseAnd(away, Const(0x1fff));
            Operand rebased = context.ISubtract(magnitude, Const(rebase));
            Operand half = context.ShiftRightS32(context.IAdd(rebased, bias), Const(13));
            // S16 fits. U16 reaches at most 0x7bff when truncated and 0x7c00 when rounded up.
            half = halfword ? context.IMaximumS32(half, Const(0))
                            : context.IClampS32(half, Const(0), context.ISubtract(Const(0x7bff), away));
            return signed ? context.BitwiseOr(half, context.BitwiseAnd(halfword ? src : sign, Const(0x8000))) : half;
        }

        private static Operand ConvertDirectedI2F(EmitterContext context, Operand src, bool signed, RoundMode mode)
        {
            if (src.Type == OperandType.Constant)
            {
                // RZ and signed 20-bit literals are exact. Reinterpreted negative literals
                // lie just below 2^32, where adjacent floats are 256 integers apart.
                if (signed || src.Value >= 0)
                {
                    return ConstF(src.Value);
                }

                long value = (uint)src.Value;
                return ConstF((value + (mode == RoundMode.Rp ? 255 : 0)) & ~255L);
            }

            // Drop only the bits beyond the 24-bit significand so conversion is exact.
            // Signed MSB ignores the sign extension, including at negative powers of two.
            Operand msb = signed ? context.FindMSBS32(src) : context.FindMSBU32(src);
            Operand shift = context.IMaximumS32(context.ISubtract(msb, Const(23)), Const(0));
            Operand mask = context.ShiftLeft(Const(-1), shift);

            if (signed && mode == RoundMode.Rz)
            {
                Operand bias = context.BitwiseAnd(context.ShiftRightS32(src, Const(31)), context.BitwiseNot(mask));
                src = context.IAdd(src, bias);
            }

            Operand lower = context.BitwiseAnd(src, mask);
            Operand result = signed ? context.IConvertS32ToFP32(lower) : context.IConvertU32ToFP32(lower);

            if (mode == RoundMode.Rp)
            {
                // A discarded remainder advances to the next float, also at 2^31 or 2^32.
                // Negative floats have the reverse bit ordering.
                Operand step = signed ? context.BitwiseOr(context.ShiftRightS32(src, Const(31)), Const(1)) : Const(1);
                Operand adjust = context.ConditionalSelect(context.ICompareNotEqual(lower, src), step, Const(0));
                result = context.IAdd(result, adjust);
            }

            return result;
        }

        private static void EmitI2I(
            EmitterContext context,
            ISrcDstFmt srcType,
            ISrcDstFmt dstType,
            Operand src,
            ByteSel byteSelection,
            int rd,
            bool absolute,
            bool negate,
            bool saturate,
            bool writeCC)
        {
            if ((srcType & ~ISrcDstFmt.S8) > ISrcDstFmt.U32 || (dstType & ~ISrcDstFmt.S8) > ISrcDstFmt.U32)
            {
                context.TranslatorContext.GpuAccessor.Log("Invalid I2I encoding.");
                return;
            }

            bool srcIsSignedInt =
                srcType is ISrcDstFmt.S8 or
                ISrcDstFmt.S16 or
                ISrcDstFmt.S32;
            bool dstIsSignedInt =
                dstType is ISrcDstFmt.S8 or
                ISrcDstFmt.S16 or
                ISrcDstFmt.S32;
            bool srcIsSmallInt =
                srcType is ISrcDstFmt.U16 or
                ISrcDstFmt.S16 or
                ISrcDstFmt.U8 or
                ISrcDstFmt.S8;

            if (srcIsSmallInt)
            {
                int size = srcType is ISrcDstFmt.U16 or ISrcDstFmt.S16 ? 16 : 8;

                src = srcIsSignedInt
                    ? context.BitfieldExtractS32(src, Const((int)byteSelection * 8), Const(size))
                    : context.BitfieldExtractU32(src, Const((int)byteSelection * 8), Const(size));
            }

            src = context.IAbsNeg(src, absolute, negate);

            if (saturate)
            {
                int min = (int)GetIntMin(dstType);
                int max = (int)GetIntMax(dstType);

                // Compare in the source domain when a sign change could invert the ordering.
                bool aligned = srcType switch
                {
                    ISrcDstFmt.U8 or ISrcDstFmt.S8 => true,
                    ISrcDstFmt.U16 or ISrcDstFmt.S16 => byteSelection is ByteSel.B0 or ByteSel.B2,
                    _ => byteSelection == ByteSel.B0,
                };
                bool plain = aligned && !absolute && !negate && !writeCC;
                bool negated = aligned && negate && !writeCC;

                if (negated && absolute && srcIsSignedInt && !dstIsSignedInt)
                {
                    // -abs(x) is x for negative inputs, including the signed word minimum.
                    src = Const(0);
                }
                else if ((plain || (negated && srcIsSmallInt)) && srcIsSignedInt && !dstIsSignedInt)
                {
                    // Negation after sign extension also makes the lane minimum positive.
                    long upper = negate ? -GetIntMin(srcType) : GetIntMax(srcType);
                    src = upper <= GetIntMax(dstType)
                        ? context.IMaximumS32(src, Const(0))
                        : context.IClampS32(src, Const(0), Const(max));
                }
                else if (plain && srcType == ISrcDstFmt.U32 && dstIsSignedInt)
                {
                    src = context.IMinimumU32(src, Const(max));
                }
                else
                {
                    src = dstIsSignedInt
                        ? context.IClampS32(src, Const(min), Const(max))
                        : context.IClampU32(src, Const(min), Const(max));
                }
            }
            else if (dstType is ISrcDstFmt.U16 or ISrcDstFmt.U8 ||
                (dstType is ISrcDstFmt.S16 && !srcIsSmallInt) ||
                (dstType is ISrcDstFmt.S8 && srcType is not (ISrcDstFmt.U8 or ISrcDstFmt.S8)))
            {
                // Cut to the size, upper bits zero for signed results too (a saturated one keeps its sign): I2I results recorded on a console, for 32-bit sources.
                // A signed value that is not cut (S8 to S16, S16 to S16) keeps its sign: no public result shows those
                src = context.BitwiseAnd(src, Const(dstType is ISrcDstFmt.U16 or ISrcDstFmt.S16 ? 0xffff : 0xff));
            }

            context.Copy(GetDest(rd), src);

            SetZnFlags(context, src, writeCC);
        }

        private static Operand UnpackReg(EmitterContext context, DstFmt floatType, bool h, int reg)
        {
            if (floatType == DstFmt.F32)
            {
                return GetSrcReg(context, reg);
            }
            else if (floatType == DstFmt.F16)
            {
                return GetHalfUnpacked(context, GetSrcReg(context, reg), HalfSwizzle.F16)[h ? 1 : 0];
            }
            else if (floatType == DstFmt.F64)
            {
                return GetSrcReg(context, reg, isFP64: true);
            }

            throw new ArgumentException($"Invalid floating point type \"{floatType}\".");
        }

        private static Operand UnpackCbuf(EmitterContext context, DstFmt floatType, bool h, int cbufSlot, int cbufOffset)
        {
            if (floatType == DstFmt.F32)
            {
                return GetSrcCbuf(context, cbufSlot, cbufOffset);
            }
            else if (floatType == DstFmt.F16)
            {
                return GetHalfUnpacked(context, GetSrcCbuf(context, cbufSlot, cbufOffset), HalfSwizzle.F16)[h ? 1 : 0];
            }
            else if (floatType == DstFmt.F64)
            {
                return GetSrcCbuf(context, cbufSlot, cbufOffset, isFP64: true);
            }

            throw new ArgumentException($"Invalid floating point type \"{floatType}\".");
        }

        private static Operand UnpackImm(EmitterContext context, DstFmt floatType, bool h, int imm)
        {
            if (floatType == DstFmt.F32)
            {
                return GetSrcImm(context, imm);
            }
            else if (floatType == DstFmt.F16)
            {
                return GetHalfUnpacked(context, GetSrcImm(context, imm), HalfSwizzle.F16)[h ? 1 : 0];
            }
            else if (floatType == DstFmt.F64)
            {
                return GetSrcImm(context, imm, isFP64: true);
            }

            throw new ArgumentException($"Invalid floating point type \"{floatType}\".");
        }

        private static void WriteFP(EmitterContext context, DstFmt type, Operand srcB, int rd, bool roundedHalf = false)
        {
            Operand dest = GetDest(rd);

            if (type == DstFmt.F32)
            {
                context.Copy(dest, srcB);
            }
            else if (type == DstFmt.F16)
            {
                Operand packed = context.PackHalf2x16(srcB, ConstF(0));
                ((Operation)packed.AsgOp).IsRoundedHalfPack = roundedHalf;
                context.Copy(dest, packed);
            }
            else /* if (type == FPType.FP64) */
            {
                Operand dest2 = GetDest2(rd);

                context.Copy(dest, context.UnpackDouble2x32Low(srcB));
                context.Copy(dest2, context.UnpackDouble2x32High(srcB));
            }
        }

        private static Instruction ToInstFPType(this DstFmt type)
        {
            return type == DstFmt.F64 ? Instruction.FP64 : Instruction.FP32;
        }
    }
}
