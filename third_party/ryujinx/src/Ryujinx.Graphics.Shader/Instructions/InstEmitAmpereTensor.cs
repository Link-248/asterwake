using System.Linq;
using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitAluHelper;
using static Ryujinx.Graphics.Shader.Instructions.InstEmitHelper;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    // Ampere warp-cooperative matrix instructions (HMMA, LDSM, MOVM) and packed-half compares, translated per thread. A matrix fragment is spread over the warp's 32
    // lanes in NVIDIA's documented layouts (PTX mma.m16n8k16 / ldmatrix / movmatrix): lane L holds rows L / 4 (and L / 4 + 8) at columns 2 (L % 4) and + 1. Each lane
    // gathers what it needs from the lanes that hold it with subgroup shuffles (Metal SIMD-groups are 32 wide, as the warp), and computes its own part. Field
    // positions: Mesa NAK sm70_encode.rs (OpHmma, OpLdsm, OpMovm, OpHSetP2, OpHSet2, OpHMnMx2).
    static partial class InstEmit
    {
        public static void RegisterAmpereTensor(AmpereRegistrar x)
        {
            const InstProps N = InstProps.None;

            x(0x237, InstName.Idp, AImma, N);
            x(0x23d, InstName.Idp, ABmma, N);
            x(0x23c, InstName.Hfma2, AHmma, N);
            x(0x83b, InstName.Lds, ALdsm, N);
            x(0x23a, InstName.Mov, AMovm, N);
            x(0x3a1, InstName.Vote, AMatch, N);
            x(0x3c4, InstName.Vote, ARedux, N, writesRd: false);
        }

        // REDUX URd, Ra (Mesa NAK OpRedux): Ra of the warp's active lanes reduced into a uniform register; 78..81: and, or, xor, sum, min, max; 73: signed min / max
        public static void ARedux(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int op = x.Bits(78, 81);
            bool signed = x.Bit(73);

            if (op > 5)
            {
                throw AFail(context, $"REDUX operation {op}");
            }

            Operand src = AGpr(x.Ra);
            Operand active = EmitBallot(context, Const(IrConsts.True));
            Operand acc = null;

            for (int lane = 0; lane < 32; lane++)
            {
                Operand v = AShuffle(context, src, Const(lane));
                Operand r = acc == null ? v : op switch
                {
                    0 => context.BitwiseAnd(acc, v),
                    1 => context.BitwiseOr(acc, v),
                    2 => context.BitwiseExclusiveOr(acc, v),
                    3 => context.IAdd(acc, v),
                    4 => signed ? context.IMinimumS32(acc, v) : context.IMinimumU32(acc, v),
                    _ => signed ? context.IMaximumS32(acc, v) : context.IMaximumU32(acc, v),
                };
                Operand on = context.ICompareNotEqual(context.BitwiseAnd(context.ShiftRightU32(active, Const(lane)), Const(1)), Const(0));

                // The first active lane starts the reduction; lanes that are not active leave it as it is
                acc = acc == null ? context.ConditionalSelect(on, v, Const(op == 0 ? -1 : op == 4 ? (signed ? int.MaxValue : -1) : op == 5 ? (signed ? int.MinValue : 0) : 0))
                                  : context.ConditionalSelect(on, r, acc);
            }

            if (x.Rd != RegisterConsts.UniformZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Uniform), acc);
            }
        }

        // MATCH.ANY / .ALL Rd, Ra (Mesa NAK OpMatch: .U64 73, .ANY 79, the predicate of .ALL 81..84): the active lanes whose value (Ra, or Ra and Ra + 1) equals this lane's,
        // as a lane mask; .ALL gives the active mask only when every active lane agrees, and 0 otherwise, and sets the predicate to whether they do
        public static void AMatch(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            bool u64 = x.Bit(73), any = x.Bit(79);
            Operand lo = AGpr(x.Ra), hi = u64 ? AGpr(x.Ra + 1) : null;
            Operand active = EmitBallot(context, Const(IrConsts.True));
            Operand same = Const(0);

            for (int lane = 0; lane < 32; lane++)
            {
                Operand eq = context.ICompareEqual(AShuffle(context, lo, Const(lane)), lo);

                if (u64)
                {
                    eq = context.BitwiseAnd(eq, context.ICompareEqual(AShuffle(context, hi, Const(lane)), hi));
                }

                same = context.BitwiseOr(same, context.ConditionalSelect(eq, Const(1 << lane), Const(0)));
            }

            same = context.BitwiseAnd(same, active);
            Operand all = context.ICompareEqual(same, active);
            Operand res = any ? same : context.ConditionalSelect(all, active, Const(0));

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), res);
            }

            if (!any)
            {
                ASetPred(context, x.Bits(81, 84), all);
            }
        }

        public static void RegisterAmpereHalfCompare(AmpereAluRegistrar alu)
        {
            alu(0x034, InstName.Hsetp2, AHsetp2, writesRd: false);
            alu(0x033, InstName.Hset2, AHset2);
            alu(0x040, InstName.Hadd2, AHmnmx2);
        }

        private static Operand ALaneId(EmitterContext context) => EmitLoadSubgroupLaneId(context);

        // nxnative: a value of lane `index` (0..31) of this lane's own warp. A host subgroup wider than the warp (Adreno's 64 lanes, DMSH_VK_SUBGROUP_SIZE) holds two or more
        // warps, so the index is taken inside this lane's 32-lane segment, as SHFL's helper does (HelperFunctionManager.GenerateSubgroupShuffleIndex); a bare index read the
        // first warp's lanes from every other warp: LDSM gathered another warp's row addresses, and agl's upscaler network (Donkey Kong Bananza) drew its output in
        // 16-pixel strips on Android. Metal SIMD-groups are 32 wide, as the warp, and keep the bare index
        private static Operand AShuffle(EmitterContext context, Operand value, Operand index)
        {
            return WarpShuffle(context, value, index, context.TranslatorContext.GpuAccessor.QueryHostSubgroupSize() > 32);
        }

        // AShuffle with the subgroup width given: TensorPass lowers a compute shader's LDSM (LdsmLane) through an EmitterContext of its own, which has no TranslatorContext
        private static Operand WarpShuffle(EmitterContext context, Operand value, Operand index, bool wideSubgroup)
        {
            if (wideSubgroup)
            {
                index = context.BitwiseOr(context.BitwiseAnd(context.Load(StorageKind.Input, IoVariable.SubgroupLaneId), Const(~31)), index);
            }

            return context.Shuffle(value, index);
        }

        private static Operand AGpr(int r) => r >= RegisterConsts.RegisterZeroIndex ? Const(0) : Register(r, RegisterType.Gpr);

        // The low (0) or high (1) half of a packed pair, as a float
        private static Operand AHalf(EmitterContext context, Operand packed, int half)
        {
            return half == 0 ? context.UnpackHalf2x16Low(packed) : context.UnpackHalf2x16High(packed);
        }

        // Dense SM86 BMMA.88128. Each group of four lanes holds one 128-bit
        // row of A and one 128-bit column of B. Each lane writes two columns.
        public static void ABmma(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            if (x.Bits(12, 16) != 7 || x.Bits(40, 64) != 0 || x.Field(72, 105) is not (0x104 or 0x144))
            {
                throw AFail(context, "BMMA shape or controls");
            }

            ShaderDefinitions defs = context.TranslatorContext.Definitions;
            int subgroup = context.TranslatorContext.GpuAccessor.QueryHostSubgroupSize();
            if (defs.Stage != ShaderStage.Compute || subgroup is not (32 or 64) ||
                (defs.ComputeLocalSizeX * defs.ComputeLocalSizeY * defs.ComputeLocalSizeZ) % 32 != 0)
            {
                throw AFail(context, "BMMA requires complete compute warps");
            }

            static bool Pair(int reg) => (reg & 1) == 0 && reg + 1 < RegisterConsts.RegisterZeroIndex;
            if (!Pair(x.Rd) || (x.Rc != RegisterConsts.RegisterZeroIndex && !Pair(x.Rc)))
            {
                throw AFail(context, "BMMA register group");
            }

            bool useAnd = x.Bit(78);
            Operand lane = ALaneId(context);
            Operand aBase = context.BitwiseAnd(lane, Const(28));
            Operand bBase = context.ShiftLeft(context.BitwiseAnd(lane, Const(3)), Const(3));
            Operand[] sums = { AGpr(x.Rc), AGpr(x.Rc + 1) };
            for (int j = 0; j < 4; j++)
            {
                Operand a = AShuffle(context, AGpr(x.Ra), context.IAdd(aBase, Const(j)));
                for (int col = 0; col < 2; col++)
                {
                    Operand b = AShuffle(context, AGpr(x.Rb), context.IAdd(bBase, Const(4 * col + j)));
                    Operand bits = useAnd ? context.BitwiseAnd(a, b) : context.BitwiseExclusiveOr(a, b);
                    sums[col] = context.IAdd(sums[col], context.BitCount(bits));
                }
            }

            // Sources may overlap either destination. Both results wrap modulo 2^32.
            context.Copy(Register(x.Rd, RegisterType.Gpr), sums[0]);
            context.Copy(Register(x.Rd + 1, RegisterType.Gpr), sums[1]);
        }

        // Dense SM86 IMMA. A row, B column and signed C/D accumulators are distributed
        // over a full warp. Sparse, predicated and mixed element widths stay unsupported.
        public static void AImma(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            ShaderDefinitions defs = context.TranslatorContext.Definitions;
            int subgroup = context.TranslatorContext.GpuAccessor.QueryHostSubgroupSize();
            int size = x.Bits(75, 76) | (x.Bits(85, 87) << 1);
            int bits = x.Bit(83) ? 4 : 8;
            bool valid = size switch
            {
                0 or 4 => bits == 8,
                2 or 6 => bits == 4,
                5 => true,
                _ => false,
            };

            if (!valid || x.Bit(83) != x.Bit(84) || x.Bits(12, 16) != 7 || x.Bits(40, 64) != 0 ||
                x.Bits(72, 75) != 4 || x.Bit(77) || x.Bits(79, 82) != 0 || x.Bits(87, 105) != 0)
            {
                throw AFail(context, "IMMA shape or controls");
            }

            if (defs.Stage != ShaderStage.Compute || subgroup is not (32 or 64) ||
                (defs.ComputeLocalSizeX * defs.ComputeLocalSizeY * defs.ComputeLocalSizeZ) % 32 != 0)
            {
                throw AFail(context, "IMMA requires complete compute warps");
            }

            int rows = size < 4 ? 1 : 2;
            int blocks = size == 6 || (size == 5 && bits == 8) ? 2 : 1;
            int count = rows * 2;
            bool packRows = size == 6; // m16n8k64, four-bit inputs.
            static bool Aligned(int reg, int words) => reg == RegisterConsts.RegisterZeroIndex ||
                (reg % words == 0 && reg + words <= RegisterConsts.RegisterZeroIndex);

            if (!Aligned(x.Ra, rows * blocks) || !Aligned(x.Rb, blocks) || !Aligned(x.Rc, count) ||
                !Aligned(x.Rd, count) || x.Rd == RegisterConsts.RegisterZeroIndex)
            {
                throw AFail(context, "IMMA register group");
            }

            // Lanes in a group of four own consecutive packets of K. A uses the
            // current group and B uses the two groups for this lane's output columns.
            Operand lane = ALaneId(context);
            Operand aBase = context.BitwiseAnd(lane, Const(28));
            Operand bBase = context.ShiftLeft(context.BitwiseAnd(lane, Const(3)), Const(3));
            Operand[] sums = new Operand[count];
            Operand[] a = new Operand[rows], b = new Operand[2];

            Operand Extract(Operand v, int offset, bool signed) => signed
                ? context.BitfieldExtractS32(v, Const(offset), Const(bits))
                : context.BitfieldExtractU32(v, Const(offset), Const(bits));

            for (int block = 0; block < blocks; block++)
            {
                for (int j = 0; j < 4; j++)
                {
                    Operand src = context.IAdd(aBase, Const(j));
                    for (int row = 0; row < rows; row++)
                    {
                        a[row] = AShuffle(context, AGpr(x.Ra + block * rows + row), src);
                    }
                    for (int col = 0; col < 2; col++)
                    {
                        b[col] = AShuffle(context, AGpr(x.Rb + block), context.IAdd(bBase, Const(4 * col + j)));
                    }

                    for (int offset = 0; offset < 32; offset += bits)
                    {
                        Operand b0 = Extract(b[0], offset, x.Bit(78));
                        Operand b1 = Extract(b[1], offset, x.Bit(78));
                        for (int row = 0; row < (packRows ? 1 : rows); row++)
                        {
                            Operand v = Extract(a[row], offset, x.Bit(76));
                            if (packRows)
                            {
                                // Share the multiply across rows using A0 + 2^16 * A1.
                                Operand high = Extract(a[1], offset, x.Bit(76));
                                v = context.IAdd(v, context.ShiftLeft(high, Const(16)));
                            }

                            for (int col = 0; col < 2; col++)
                            {
                                int i = 2 * row + col;
                                Operand product = context.IMultiply(v, col == 0 ? b0 : b1);
                                sums[i] = sums[i] == null ? product : context.IAdd(sums[i], product);
                            }
                        }
                    }
                }
            }

            if (packRows)
            {
                // Each dot is bounded by 64 * 15 * 15 = 14400. Biasing the
                // low dot makes it nonnegative, canceling any borrow into the
                // high dot. Recover both signed values before adding C.
                for (int col = 0; col < 2; col++)
                {
                    Operand packed = sums[col];
                    sums[col] = context.BitfieldExtractS32(packed, Const(0), Const(16));
                    sums[2 + col] = context.BitfieldExtractS32(context.IAdd(packed, Const(0x8000)), Const(16), Const(16));
                }
            }

            // A dot product fits in s32 (at most 32 * 255 * 255). Only adding
            // C can overflow. Read every source before writing overlapping D.
            for (int i = 0; i < count; i++)
            {
                Operand c = AGpr(x.Rc + i);
                Operand sum = context.IAdd(sums[i], c);
                if (x.Bit(82))
                {
                    Operand signChange = context.BitwiseAnd(context.BitwiseExclusiveOr(c, sum),
                        context.BitwiseExclusiveOr(sums[i], sum));
                    Operand limit = context.ConditionalSelect(context.ICompareLess(c, Const(0)), Const(int.MinValue), Const(int.MaxValue));
                    sum = context.ConditionalSelect(context.ICompareLess(signChange, Const(0)), limit, sum);
                }
                sums[i] = sum;
            }
            for (int i = 0; i < count; i++)
            {
                context.Copy(Register(x.Rd + i, RegisterType.Gpr), sums[i]);
            }
        }

        // HMMA.16816 / .1688 Rd, Ra, Rb, Rc: D (16 x 8) = A (16 x 16, or 16 x 8) * B (16 x 8, or 8 x 8) + C. Size 75 / 78 (0 m16n8k8, 1 m16n8k16), F32 accumulator and result
        // (76; else packed halves), source type 82..84 (0 f16). Lane L, g = L / 4, t = L % 4: A regs (row g / g + 8) x (columns 2t, 2t + 1; + 8 in the second half of k), B regs
        // (k 2t, 2t + 1; + 8) x (column g), C / D (row g / g + 8) x (columns 2t, 2t + 1).
        public static void AHmma(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int size = x.Bits(75, 76) | (x.Bits(78, 79) << 1);
            bool f32 = x.Bit(76);

            if (size > 1 || x.Bits(82, 84) != 0)
            {
                throw AFail(context, $"HMMA size {size} source type {x.Bits(82, 84)}");
            }

            // nxnative: HMMA.16816 with an f16 accumulator in a compute shader (agl's upscaler networks: every HMMA of Donkey Kong Bananza's agl_ndsr.pck) becomes
            // MatrixMultiplyAdd, then a call of dmsh_hmma16816_f16 (TensorPass), which the shader build turns into simdgroup_matrix code. Emulated per lane, it took 32
            // shuffles and 64 FMAs a lane per HMMA, 2.3-6.5 ms a frame for the upscaler's dispatch on an M4 Pro, five times the simdgroup_matrix version's cost
            ShaderDefinitions defs = context.TranslatorContext.Definitions;

            if (size == 1 && !f32 && defs.Stage == ShaderStage.Compute)
            {
                int threads = defs.ComputeLocalSizeX * defs.ComputeLocalSizeY * defs.ComputeLocalSizeZ;
                int memoryId = context.ResourceManager.GetHmmaScratchMemoryId(System.Math.Max(1, (threads + 31) / 32));

                Operand tidX = context.Load(StorageKind.Input, IoVariable.ThreadId, null, Const(0));
                Operand tidY = context.Load(StorageKind.Input, IoVariable.ThreadId, null, Const(1));
                Operand tidZ = context.Load(StorageKind.Input, IoVariable.ThreadId, null, Const(2));
                Operand flat = context.IAdd(tidX, context.IAdd(context.IMultiply(tidY, Const(defs.ComputeLocalSizeX)),
                                                              context.IMultiply(tidZ, Const(defs.ComputeLocalSizeX * defs.ComputeLocalSizeY))));
                Operand block = context.ShiftLeft(context.ShiftRightU32(flat, Const(5)), Const(8));   // the subgroup's 256 words (Metal SIMD-groups are 32 wide, as the warp)

                (Operand d0, Operand d1) = context.Add(Instruction.MatrixMultiplyAdd, (Local(), Local()), Const(memoryId), ALaneId(context), block,
                    AGpr(x.Ra), AGpr(x.Ra + 1), AGpr(x.Ra + 2), AGpr(x.Ra + 3), AGpr(x.Rb), AGpr(x.Rb + 1), AGpr(x.Rc), AGpr(x.Rc + 1));

                if (x.Rd < RegisterConsts.RegisterZeroIndex)
                {
                    context.Copy(Register(x.Rd, RegisterType.Gpr), d0);
                }

                if (x.Rd + 1 < RegisterConsts.RegisterZeroIndex)
                {
                    context.Copy(Register(x.Rd + 1, RegisterType.Gpr), d1);
                }

                return;
            }

            int k = size == 1 ? 16 : 8;
            int aRegs = k / 4;   // 4 (k16) or 2 (k8): (row g, k lo), (row g + 8, k lo), (row g, k hi), (row g + 8, k hi)
            int bRegs = k / 8;   // 2 or 1

            Operand lane = ALaneId(context);
            Operand g = context.ShiftRightU32(lane, Const(2));
            Operand t = context.BitwiseAnd(lane, Const(3));

            // A rows g and g + 8, every k: from lanes 4g + j (j = 0..3), which hold k = 2j, 2j + 1 (+ 8)
            Operand[,] a = new Operand[2, 16];

            for (int j = 0; j < 4; j++)
            {
                Operand src = context.IAdd(context.ShiftLeft(g, Const(2)), Const(j));

                for (int r = 0; r < aRegs; r++)
                {
                    Operand v = AShuffle(context, AGpr(x.Ra + r), src);
                    int row = r & 1, kb = (r >> 1) * 8 + 2 * j;
                    a[row, kb] = AHalf(context, v, 0);
                    a[row, kb + 1] = AHalf(context, v, 1);
                }
            }

            // B columns 2t and 2t + 1, every k: from lanes 4 col + j, which hold k = 2j, 2j + 1 (+ 8)
            Operand[,] b = new Operand[2, 16];

            for (int c = 0; c < 2; c++)
            {
                Operand col = context.IAdd(context.ShiftLeft(t, Const(1)), Const(c));

                for (int j = 0; j < 4; j++)
                {
                    Operand src = context.IAdd(context.ShiftLeft(col, Const(2)), Const(j));

                    for (int r = 0; r < bRegs; r++)
                    {
                        Operand v = AShuffle(context, AGpr(x.Rb + r), src);
                        int kb = r * 8 + 2 * j;
                        b[c, kb] = AHalf(context, v, 0);
                        b[c, kb + 1] = AHalf(context, v, 1);
                    }
                }
            }

            // C: (row, column) of this lane's four outputs
            Operand[] acc = new Operand[4];

            for (int i = 0; i < 4; i++)
            {
                int row = i >> 1, c = i & 1;
                acc[i] = f32 ? AGpr(x.Rc + i) : AHalf(context, AGpr(x.Rc + row), c);

                for (int kk = 0; kk < k; kk++)
                {
                    acc[i] = context.FPFusedMultiplyAdd(a[row, kk], b[c, kk], acc[i]);
                }
            }

            if (f32)
            {
                for (int i = 0; i < 4 && x.Rd + i < RegisterConsts.RegisterZeroIndex; i++)
                {
                    context.Copy(Register(x.Rd + i, RegisterType.Gpr), acc[i]);
                }
            }
            else
            {
                for (int row = 0; row < 2 && x.Rd + row < RegisterConsts.RegisterZeroIndex; row++)
                {
                    context.Copy(Register(x.Rd + row, RegisterType.Gpr), context.PackHalf2x16(acc[row * 2], acc[row * 2 + 1]));
                }
            }
        }

        // LDSM.16.M88.n / .MT88.n Rd, [Ra + UR + offset]: n (72..74: 1, 2, 4) 8 x 8 matrices of halves from shared memory; lanes 8i .. 8i + 7 give the addresses of
        // matrix i's rows. Lane L receives, of each matrix, row L / 4 at columns 2 (L % 4), + 1 (one register); transposed (78..80 = 1), column L / 4 at rows 2 (L % 4), + 1.
        public static void ALdsm(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            int count = 1 << x.Bits(72, 74);
            int mode = x.Bits(78, 80);

            if (count > 4 || mode > 1)
            {
                throw AFail(context, $"LDSM mode {mode} count {count}");
            }

            Operand addr = context.IAdd(ALocalAddress(context, x, 32, stride: false), Const((int)x.SignedField(40, 64)));
            int id = context.ResourceManager.SharedMemoryId;
            bool compute = context.TranslatorContext.Definitions.Stage == ShaderStage.Compute;
            Operand lane = compute ? null : ALaneId(context);
            Operand g = compute ? null : context.ShiftRightU32(lane, Const(2));
            Operand t = compute ? null : context.BitwiseAnd(lane, Const(3));

            // nxnative: LDSM reads rows that other lanes of the warp stored (STS) just before, often with no BAR between them (Ocarina of Time's NDVE movie networks and its
            // scene's compute). On the Switch a warp's shared memory accesses are in order; Metal orders another lane's threadgroup store and this lane's load only through a
            // barrier, and its compiler moves them past each other: dotted rows, every other pixel of a few rows wrong (the high halves of packed pairs), in other places each run.
            // LDSM is warp-collective (the whole warp runs it), so a subgroup barrier before its reads (the stores have landed) and one after (no lane's next store reaches the
            // rows before every lane has read them) is safe. In a compute shader the barriers bracket the MatrixLoads, so they bracket the per-lane code TensorPass puts in their
            // place; TensorPass does not count a subgroup barrier as a shared memory write, so an HMMA still reads its A straight from where the LDSM read it
            context.SubgroupBarrier();

            // nxnative: in a compute shader, one MatrixLoad a matrix (sources: shared memory id, mode, row address, matrix), which TensorPass lowers to the same per-lane code
            // (LdsmLane) once it knows whether the HMMAs it feeds read their A straight from where it reads (Ampere HMMA through simdgroup_matrix). One destination each:
            // the optimizer's dead code removal takes an operation whose destination nothing reads as dead, sources included
            for (int m = 0; m < count && x.Rd + m < RegisterConsts.RegisterZeroIndex; m++)
            {
                Operand result = compute ? context.Add(Instruction.MatrixLoad, Local(), Const(id), Const(mode), addr, Const(m)) : LdsmLane(context, g, t, addr, id, m, mode, context.TranslatorContext.GpuAccessor.QueryHostSubgroupSize() > 32);

                context.Copy(Register(x.Rd + m, RegisterType.Gpr), result);
            }

            context.SubgroupBarrier();
        }

        // LDSM per lane: lane L's register of matrix m (g = L / 4, t = L % 4), from the row addresses (bytes in shared memory `id`) the lanes hold in addr
        public static Operand LdsmLane(EmitterContext context, Operand g, Operand t, Operand addr, int id, int m, int mode, bool wideSubgroup)
        {
            if (mode == 0)
            {
                Operand rowAddr = WarpShuffle(context, addr, context.IAdd(g, Const(8 * m)), wideSubgroup);
                Operand byteOffset = context.IAdd(rowAddr, context.ShiftLeft(t, Const(2)));

                return context.Load(StorageKind.SharedMemory, id, context.ShiftRightU32(byteOffset, Const(2)));
            }

            Operand[] h = new Operand[2];

            for (int j = 0; j < 2; j++)
            {
                Operand row = context.IAdd(context.ShiftLeft(t, Const(1)), Const(j));
                Operand rowAddr = WarpShuffle(context, addr, context.IAdd(row, Const(8 * m)), wideSubgroup);
                Operand byteOffset = context.IAdd(rowAddr, context.ShiftLeft(g, Const(1)));
                Operand word = context.Load(StorageKind.SharedMemory, id, context.ShiftRightU32(byteOffset, Const(2)));
                h[j] = context.BitfieldExtractU32(word, context.ShiftLeft(context.BitwiseAnd(byteOffset, Const(2)), Const(3)), Const(16));
            }

            return context.BitwiseOr(h[0], context.ShiftLeft(h[1], Const(16)));
        }

        // MOVM.16.MT88 Rd, Ra: the 8 x 8 matrix of halves the warp holds (lane L: row L / 4, columns 2 (L % 4), + 1), transposed into the same layout
        public static void AMovm(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Bits(78, 80) != 0)
            {
                throw AFail(context, $"MOVM mode {x.Bits(78, 80)}");
            }

            Operand lane = ALaneId(context);
            Operand r = context.ShiftRightU32(lane, Const(2));
            Operand t = context.BitwiseAnd(lane, Const(3));
            Operand src = AGpr(x.Ra);
            Operand[] h = new Operand[2];

            for (int j = 0; j < 2; j++)
            {
                // out (r, c = 2t + j) = in (c, r): held by lane 4c + r / 2, half r % 2
                Operand c = context.IAdd(context.ShiftLeft(t, Const(1)), Const(j));
                Operand v = AShuffle(context, src, context.IAdd(context.ShiftLeft(c, Const(2)), context.ShiftRightU32(r, Const(1))));
                h[j] = context.BitfieldExtractU32(v, context.ShiftLeft(context.BitwiseAnd(r, Const(1)), Const(4)), Const(16));
            }

            if (x.Rd < RegisterConsts.RegisterZeroIndex)
            {
                context.Copy(Register(x.Rd, RegisterType.Gpr), context.BitwiseOr(h[0], context.ShiftLeft(h[1], Const(16))));
            }
        }

        // .FTZ (80) of HSETP2 / HSET2: a subnormal half compares as zero, as FSETP.FTZ's float does (AFtz). The lanes are unpacked to 32 bits, where a half's subnormals
        // are normal floats, so FlushDenormal's bound would never flush them: the half's own bound is 2^-14
        private static (Operand[] A, Operand[] B) AHalfFtz(EmitterContext context, AmpereOp x, (Operand[] A, Operand[] B) src, bool keepSign = false)
        {
            if (!x.Bit(80))
            {
                return src;
            }

            Operand[] Flush(Operand[] v) => [.. v.Select(l => context.ConditionalSelect(context.FPCompareLess(context.FPAbsolute(l), ConstF(6.1035156e-05f)), keepSign ? context.BitwiseAnd(l, Const(int.MinValue)) : ConstF(0), l))];

            return (Flush(src.A), Flush(src.B));
        }

        // HSETP2 Pd0, Pd1, a, b, P: each half's comparison (76..80) combined with P (87..90) by the operation at 69..71; with .H_AND (71) the two halves' results ANDed
        // into Pd0 and its negation into Pd1
        public static void AHsetp2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand[] a, Operand[] b) = AHalfFtz(context, x, AHalfSecond(context, x));

            Operand lo = GetFPComparison(context, (FComp)x.Bits(76, 80), a[0], b[0]);
            Operand hi = GetFPComparison(context, (FComp)x.Bits(76, 80), a[1], b[1]);

            if (x.Bit(71))
            {
                lo = context.BitwiseAnd(lo, hi);
                hi = context.BitwiseNot(lo);
            }

            Operand p = APred(context, x, 87, 90);
            BoolOp bop = (BoolOp)x.Bits(69, 71);

            ASetPredPair(context, x, GetPredLogicalOp(context, bop, lo, p), GetPredLogicalOp(context, bop, hi, p));
        }

        // HSET2 Rd, a, b, P: each half 1.0 (.BF, 71) or all ones where (comparison bop P) holds, else 0
        public static void AHset2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);
            (Operand[] a, Operand[] b) = AHalfFtz(context, x, AHalfSecond(context, x));
            Operand p = APred(context, x, 87, 90);
            BoolOp bop = (BoolOp)x.Bits(69, 71);
            Operand res = Const(0);

            for (int i = 0; i < 2; i++)
            {
                Operand cond = GetPredLogicalOp(context, bop, GetFPComparison(context, (FComp)x.Bits(76, 80), a[i], b[i]), p);
                Operand v = context.ConditionalSelect(cond, Const(x.Bit(71) ? 0x3c00 : 0xffff), Const(0));
                res = context.BitwiseOr(res, i == 0 ? v : context.ShiftLeft(v, Const(16)));
            }

            ASet(context, x, res);
        }

        // HMNMX2 Rd, a, b, P: each half's minimum where P (87..90) holds, else maximum
        public static void AHmnmx2(EmitterContext context)
        {
            AmpereOp x = new(context.CurrOp);

            if (x.Bit(78) || x.Bit(85))
            {
                throw AFail(context, "HMNMX2 .F32 / .BF16");
            }

            (Operand[] a, Operand[] b) = AHalfFtz(context, x, AHalfSecond(context, x), keepSign: true);
            Operand p = APred(context, x, 87, 90);
            Operand[] r = new Operand[2];
            (ASrc plainA, ASrc plainB) = ASecond(context, x, neg: false, abs: false);

            for (int i = 0; i < 2; i++)
            {
                int lane = i;
                r[i] = context.ConditionalSelect(p, context.FPMinimum(a[i], b[i]), context.FPMaximum(a[i], b[i]));
                r[i] = AMinMaxModes(context, x, r[i], a[i], b[i], () => context.BitwiseExclusiveOr(
                    AHalfLanes(context, plainA, x.Bits(74, 76))[lane], AHalfLanes(context, plainB, x.Bits(60, 62))[lane]));
            }

            ASet(context, x, AHalfFtzResult(context, x, context.PackHalf2x16(r[0], r[1])));
        }
    }
}
