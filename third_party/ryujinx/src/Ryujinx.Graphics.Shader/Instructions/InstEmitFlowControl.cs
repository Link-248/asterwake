using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Collections.Generic;
using System.Linq;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    static partial class InstEmit
    {
        public static void Bra(EmitterContext context)
        {
            context.GetOp<InstBra>();

            EmitBranch(context, context.CurrBlock.Successors[^1].Address);
        }

        public static void Brk(EmitterContext context)
        {
            context.GetOp<InstBrk>();

            EmitBrkContSync(context);
        }

        public static void Brx(EmitterContext context)
        {
            InstBrx op = context.GetOp<InstBrx>();
            InstOp currOp = context.CurrOp;
            int startIndex = context.CurrBlock.HasNext() ? 1 : 0;

            if (context.CurrBlock.Successors.Count <= startIndex)
            {
                context.TranslatorContext.GpuAccessor.Log($"Failed to find targets for BRX instruction at 0x{currOp.Address:X}.");
                return;
            }

            int offset = (int)currOp.GetAbsoluteAddress();

            Operand address = context.IAdd(Register(op.SrcA, RegisterType.Gpr), Const(offset));

            IEnumerable<Block> targets = context.CurrBlock.Successors.Skip(startIndex);

            bool allTargetsSinglePred = true;
            int total = context.CurrBlock.Successors.Count - startIndex;
            int count = 0;

            foreach (Block target in targets.OrderBy(x => x.Address))
            {
                if (++count < total && (target.Predecessors.Count > 1 || target.Address <= context.CurrBlock.Address))
                {
                    allTargetsSinglePred = false;
                    break;
                }
            }

            if (allTargetsSinglePred)
            {
                // Chain blocks, each target block will check if the BRX target address
                // matches its own address, if not, it jumps to the next target which will do the same check,
                // until it reaches the last possible target, which executed unconditionally.
                // We can only do this if the BRX block is the only predecessor of all target blocks.
                // Additionally, this is not supported for blocks located before the current block,
                // since it will be too late to insert a label, but this is something that can be improved
                // in the future if necessary.

                IOrderedEnumerable<Block> sortedTargets = targets.OrderBy(x => x.Address);

                Block currentTarget = null;
                ulong firstTargetAddress = 0;

                foreach (Block nextTarget in sortedTargets)
                {
                    if (currentTarget != null)
                    {
                        if (currentTarget.Address != nextTarget.Address)
                        {
                            context.SetBrxTarget(currentTarget.Address, address, (int)currentTarget.Address, nextTarget.Address);
                        }
                    }
                    else
                    {
                        firstTargetAddress = nextTarget.Address;
                    }

                    currentTarget = nextTarget;
                }

                context.Branch(context.GetLabel(firstTargetAddress));
            }
            else
            {
                // Emit the branches sequentially.
                // This generates slightly worse code, but should work for all cases.

                IOrderedEnumerable<Block> sortedTargets = targets.OrderByDescending(x => x.Address);
                ulong lastTargetAddress = ulong.MaxValue;

                count = 0;

                foreach (Block target in sortedTargets)
                {
                    Operand label = context.GetLabel(target.Address);

                    if (++count < total)
                    {
                        if (target.Address != lastTargetAddress)
                        {
                            context.BranchIfTrue(label, context.ICompareEqual(address, Const((int)target.Address)));
                        }

                        lastTargetAddress = target.Address;
                    }
                    else
                    {
                        context.Branch(label);
                    }
                }
            }
        }

        public static void Cal(EmitterContext context)
        {
            context.GetOp<InstCal>();

            DecodedFunction function = context.Program.GetFunctionByAddress(context.CurrOp.GetAbsoluteAddress());

            if (function.IsCompilerGenerated)
            {
                switch (function.Type)
                {
                    case FunctionType.BuiltInFSIBegin:
                        context.FSIBegin();
                        break;
                    case FunctionType.BuiltInFSIEnd:
                        context.FSIEnd();
                        break;
                }
            }
            else
            {
                context.Call(function.Id, false);
            }
        }

        public static void Cont(EmitterContext context)
        {
            context.GetOp<InstCont>();

            EmitBrkContSync(context);
        }

        public static void Exit(EmitterContext context)
        {
            InstExit op = context.GetOp<InstExit>();

            // ponytail: an EXIT reached both with and without a PEXIT always takes the pushed address, as RET does with PRET
            if (context.CurrBlock.SyncTargets.Count != 0)
            {
                EmitBrkContSync(context);
                return;
            }

            if (context.IsNonMain)
            {
                context.TranslatorContext.GpuAccessor.Log("Invalid exit on non-main function.");
                return;
            }

            EmitIfCondition(context, op.Ccc, () =>
            {
                if (context.PrepareForReturn())
                {
                    context.Return();
                }
            });
        }

        // EXIT, KIL, RET and the instructions that take an address off the stack also have a condition code, true in ordinary code.
        private static void EmitIfCondition(EmitterContext context, Ccc ccc, Action emit)
        {
            Operand cond = GetCondition(context, ccc, IrConsts.False);

            if (cond.Type == OperandType.Constant)
            {
                if (cond.Value != IrConsts.False)
                {
                    emit();
                }

                return;
            }

            Operand lblSkip = Label();
            context.BranchIfFalse(lblSkip, cond);
            emit();
            context.MarkLabel(lblSkip);
        }

        public static void Kil(EmitterContext context)
        {
            EmitIfCondition(context, context.GetOp<InstKil>().Ccc, () => context.Discard());
        }

        public static void Pbk(EmitterContext context)
        {
            context.GetOp<InstPbk>();

            EmitPbkPcntSsy(context);
        }

        public static void Pcnt(EmitterContext context)
        {
            context.GetOp<InstPcnt>();

            EmitPbkPcntSsy(context);
        }

        public static void Longjmp(EmitterContext context)
        {
            context.GetOp<InstLongjmp>();

            EmitBrkContSync(context);
        }

        // PEXIT pushes the address the next EXIT goes to instead of ending the program
        public static void Pexit(EmitterContext context)
        {
            context.GetOp<InstPexit>();

            EmitPbkPcntSsy(context);
        }

        public static void Plongjmp(EmitterContext context)
        {
            context.GetOp<InstPlongjmp>();

            EmitPbkPcntSsy(context);
        }

        // PRET pushes the address the next RET goes to, as SSY's for SYNC
        public static void Pret(EmitterContext context)
        {
            if (context.GetOp<InstPret>().Ca)
            {
                throw new NotSupportedException("Maxwell PRET of an address in a constant buffer.");
            }

            EmitPbkPcntSsy(context);
        }

        public static void Ret(EmitterContext context)
        {
            InstRet op = context.GetOp<InstRet>();

            // ponytail: a RET reached both with and without a PRET always takes the pushed address; a selector for the caller's, if a shader ever does so
            if (context.CurrBlock.SyncTargets.Count != 0)
            {
                EmitBrkContSync(context);
            }
            else if (context.IsNonMain)
            {
                EmitIfCondition(context, op.Ccc, () => context.Return());
            }
            else
            {
                context.TranslatorContext.GpuAccessor.Log("Invalid return on main function.");
            }
        }

        public static void Ssy(EmitterContext context)
        {
            context.GetOp<InstSsy>();

            EmitPbkPcntSsy(context);
        }

        public static void Sync(EmitterContext context)
        {
            context.GetOp<InstSync>();

            EmitBrkContSync(context);
        }

        private static void EmitPbkPcntSsy(EmitterContext context)
        {
            HashSet<Block> consumers = context.CurrBlock.PushOpCodes.First(x => x.Op.Address == context.CurrOp.Address).Consumers;

            foreach (Block consumerBlock in consumers.Where(x => x.SyncSelector != null))
            {
                context.Copy(consumerBlock.SyncSelector, Const(consumerBlock.SyncTargets[context.CurrOp.Address].PushOpId));
            }
        }

        private static void EmitBrkContSync(EmitterContext context)
        {
            Dictionary<ulong, SyncTarget> targets = context.CurrBlock.SyncTargets;

            if (targets.Count == 1)
            {
                // If we have only one target, then the SSY/PBK is basically
                // a branch, we can produce better codegen for this case.
                EmitBranch(context, targets.Values.First().PushOpInfo.Op.GetAbsoluteAddress());
            }
            else
            {
                EmitIfCondition(context, new InstConditional(context.CurrOp.RawOpCode).Ccc, () =>
                {
                    foreach (SyncTarget target in targets.Values)
                    {
                        Operand label = context.GetLabel(target.PushOpInfo.Op.GetAbsoluteAddress());

                        context.BranchIfTrue(label, context.ICompareEqual(context.CurrBlock.SyncSelector, Const(target.PushOpId)));
                    }
                });
            }
        }

        private static void EmitBranch(EmitterContext context, ulong address)
        {
            InstOp op = context.CurrOp;
            InstConditional opCond = new(op.RawOpCode);

            // If we're branching to the next instruction, then the branch
            // is useless and we can ignore it.
            if (address == op.Address + 8)
            {
                return;
            }

            Operand label = context.GetLabel(address);

            Operand pred = Register(opCond.Pred, RegisterType.Predicate);

            if (opCond.Ccc != Ccc.T)
            {
                Operand cond = GetCondition(context, opCond.Ccc);

                if (opCond.Pred == RegisterConsts.PredicateTrueIndex)
                {
                    pred = cond;
                }
                else if (opCond.PredInv)
                {
                    pred = context.BitwiseAnd(context.BitwiseNot(pred), cond);
                }
                else
                {
                    pred = context.BitwiseAnd(pred, cond);
                }

                context.BranchIfTrue(label, pred);
            }
            else if (opCond.Pred == RegisterConsts.PredicateTrueIndex)
            {
                context.Branch(label);
            }
            else if (opCond.PredInv)
            {
                context.BranchIfFalse(label, pred);
            }
            else
            {
                context.BranchIfTrue(label, pred);
            }
        }
    }
}
