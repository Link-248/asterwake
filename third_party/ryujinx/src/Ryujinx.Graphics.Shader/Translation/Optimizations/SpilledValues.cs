using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Collections.Generic;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    // nxnative: the values a register can hold, through phis and through the compiler's spills.
    //
    // A shader that runs out of registers parks some in local memory, or in a part of shared memory each invocation has for itself, and loads them back later. A load is a spill's
    // when the shader stores to the same place, written as the same expression, on the way to it. One place serves several values in turn, so only the last store on each way counts.
    class SpilledValues
    {
        private const int MaxDepth = 16;   // of an offset's expression: an invocation's index times a stride, plus constants

        private readonly Dictionary<INode, (BasicBlock Block, LinkedListNode<INode> Node)> _loads = new();

        public SpilledValues(BasicBlock[] blocks)
        {
            foreach (BasicBlock block in blocks)
            {
                for (LinkedListNode<INode> node = block.Operations.First; node != null; node = node.Next)
                {
                    if (node.Value is Operation { Inst: Instruction.Load, StorageKind: StorageKind.LocalMemory or StorageKind.SharedMemory })
                    {
                        _loads.Add(node.Value, (block, node));
                    }
                }
            }
        }

        // The values one step behind this one: a phi's sources, or what was last stored where a load reads. False when the value is neither.
        public bool TryStep(Operand value, List<Operand> sources)
        {
            sources.Clear();

            if (value.AsgOp is PhiNode phi)
            {
                for (int index = 0; index < phi.SourcesCount; index++)
                {
                    sources.Add(phi.GetSource(index));
                }

                return true;
            }

            return value.AsgOp is Operation load && _loads.TryGetValue(load, out (BasicBlock Block, LinkedListNode<INode> Node) place) &&
                TryFindStores(load, place.Block, place.Node, sources);
        }

        private static bool TryFindStores(Operation load, BasicBlock loadBlock, LinkedListNode<INode> loadNode, List<Operand> values)
        {
            HashSet<BasicBlock> visited = new();
            Stack<(BasicBlock Block, LinkedListNode<INode> Last)> pending = new();
            pending.Push((loadBlock, loadNode.Previous));

            while (pending.TryPop(out (BasicBlock Block, LinkedListNode<INode> Last) way))
            {
                LinkedListNode<INode> node = way.Last;

                while (node != null && !IsWriteTo(node.Value, load))
                {
                    node = node.Previous;
                }

                if (node == null)
                {
                    foreach (BasicBlock before in way.Block.Predecessors)
                    {
                        if (visited.Add(before))
                        {
                            pending.Push((before, before.Operations.Last));
                        }
                    }
                }
                else if (((Operation)node.Value).Inst == Instruction.Store)
                {
                    values.Add(node.Value.GetSource(2));
                }
                else
                {
                    return false;   // an atomic: a word invocations share, not a spill
                }
            }

            return values.Count != 0;
        }

        private static bool IsWriteTo(INode node, Operation load) => node is Operation write && write.StorageKind == load.StorageKind && write.Inst != Instruction.Load &&
            IsSame(write.GetSource(0), load.GetSource(0), 0) && IsSame(write.GetSource(1), load.GetSource(1), 0);

        private static bool IsSame(Operand a, Operand b, int depth)
        {
            if (ReferenceEquals(a, b))
            {
                return true;
            }

            if (a.Type != b.Type || depth == MaxDepth)
            {
                return false;
            }

            if (a.Type is OperandType.Constant or OperandType.ConstantBuffer)
            {
                return a.Value == b.Value;
            }

            if (a.AsgOp is not Operation x || b.AsgOp is not Operation y || x is TextureOperation || !IsRepeatable(x) ||
                x.Inst != y.Inst || x.StorageKind != y.StorageKind || x.Index != y.Index || x.SourcesCount != y.SourcesCount)
            {
                return false;
            }

            for (int index = 0; index < x.SourcesCount; index++)
            {
                if (!IsSame(x.GetSource(index), y.GetSource(index), depth + 1))
                {
                    return false;
                }
            }

            return true;
        }

        // Gives the same result each time an invocation runs it
        private static bool IsRepeatable(Operation operation) => operation.StorageKind is StorageKind.None or StorageKind.Input && operation.Inst != Instruction.Call;
    }
}
