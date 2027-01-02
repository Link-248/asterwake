using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    // nxnative: image handles loaded directly, through spills, or through a compute uniform slot address.
    //
    // NVN2 compute shaders can read a uniform buffer with global loads: c[0] has an entry with the address of each uniform slot (InstEmitAmpere.cs AMapC0), and the handle of an
    // image comes from LDG [entry + offset]. Unreal Engine 4.27 names nearly every image its compute shaders write that way. GlobalToStorage makes a storage buffer load of it, which
    // bindless elimination can only index a 32-entry array with, an array the host has nothing to bind to; an atomic was refused. The word lies at a fixed place of a slot the host
    // knows, so it is the same word as c[3 + slot][offset], a handle in the game's own uniform buffer, which the host reads when it binds.
    class UniformSlotImages
    {
        private const int EntryWord = 0x210 / 4;   // dmsh_abi.h DMSH_C0_CS_UBO: uniform slot r's address at 0x210 + 0x10 r
        private const int EntryWords = 4;
        private const int PushBank = 24;            // dmsh_abi.h DMSH_PUSH_BANK
        private const int HandleWords = 0x4000;    // a handle's word index has 14 bits

        private readonly BasicBlock[] _blocks;
        private readonly IGpuAccessor _gpuAccessor;
        private readonly bool _slotAddresses;
        private readonly SpilledValues _spills;

        private UniformSlotImages(TransformContext context)
        {
            _blocks = context.Blocks;
            _gpuAccessor = context.GpuAccessor;
            _spills = new SpilledValues(_blocks);
            _slotAddresses = context.Ampere && context.Stage == ShaderStage.Compute;
        }

        public static void RunPass(TransformContext context) => new UniformSlotImages(context).Run(context);

        private void Run(TransformContext context)
        {
            foreach (BasicBlock block in _blocks)
            {
                LinkedListNode<INode> next;
                for (LinkedListNode<INode> node = block.Operations.First; node != null; node = next)
                {
                    next = node.Next;
                    if (node.Value is not TextureOperation image || !image.Inst.IsImage() || !image.Flags.HasFlag(TextureFlags.Bindless) ||
                        image.GetSource(0).Type == OperandType.ConstantBuffer || !TryFindWords(image.GetSource(0), block, out List<Operand> words))
                    {
                        continue;
                    }

                    if (words.Count == 1)
                    {
                        image.SetSource(0, words[0]);
                    }
                    else
                    {
                        ImageChoice.Replace(context, node, image, words);
                    }
                }
            }
        }

        // A slot load and a direct read of c[3 + slot] can name the very same word. Only fold a
        // choice when every path agrees. Keep LDG.P's absent path separate from an explicit zero handle.
        private bool TryFindWords(Operand handle, BasicBlock block, out List<Operand> words)
        {
            words = new();
            HashSet<Operand> visited = new();
            Stack<Operand> pending = new();
            List<Operand> sources = new();
            bool sawZero = false, guardedLoad = true;
            pending.Push(Utils.FindLastOperation(handle, block));

            while (pending.TryPop(out Operand value))
            {
                if (value.Type == OperandType.Undefined || !visited.Add(value))
                {
                    continue;
                }

                if (value.Type == OperandType.Constant && value.Value == 0)
                {
                    sawZero = true;
                    continue;
                }

                if (_spills.TryStep(value, sources))
                {
                    guardedLoad &= value.AsgOp is not Operation { Inst: Instruction.ConditionalSelect };
                    sources.ForEach(pending.Push);
                    continue;
                }

                if (value.Type == OperandType.ConstantBuffer && IsImageWord(value.GetCbufSlot(), value.GetCbufOffset()))
                {
                    guardedLoad = false;
                }
                else if (_slotAddresses && value.AsgOp is Operation { Inst: Instruction.Load, StorageKind: StorageKind.GlobalMemory } load &&
                    TryFindSlotWord(load.GetSource(0), block, out int slot, out int offset))
                {
                    value = Cbuf(Constants.NxFirstUniformSlot + slot, offset);
                }
                else if (IsComputed(value))
                {
                    continue;
                }
                else
                {
                    return false;
                }

                AddWord(words, value);
            }

            return words.Count != 0 && (!sawZero || (guardedLoad && words.Count == 1));
        }

        // What the register held before a guarded load: the access runs under the same guard, so its handle is never this value (as BindlessElimination.TryTableHandle takes it for reads).
        // One of the 32 stores of Unreal's GPU sort (2bf575c1811a62a3) has such a handle. It was removed, and every eighth key of the sort with it.
        private static bool IsComputed(Operand value)
        {
            return value.AsgOp is Operation { StorageKind: StorageKind.None, Inst: not (Instruction.Copy or Instruction.Load or Instruction.Call) } and not TextureOperation;
        }

        private static void AddWord(List<Operand> words, Operand value)
        {
            foreach (Operand word in words)
            {
                if (word.Value == value.Value)
                {
                    return;
                }
            }

            words.Add(value);
        }

        // Only words the host can bind as a storage image (vk_layout.py ubo_img and shader_job.py decode_tex).
        private static bool IsImageWord(int bank, int word)
        {
            if (bank == 2)
            {
                return word >= 0x120 / 4 && word < 0x120 / 4 + 8 * 2 && (word & 1) == 0;
            }

            return ((uint)(bank - Constants.NxFirstUniformSlot) < Constants.NxUniformSlots || bank == PushBank) && (uint)word < HandleWords;
        }

        // The low half of an address: a uniform slot's entry in c[0], plus constants, in the instruction or in c[1], the shader's own (nearly every image atomic of Stellar Blade).
        // Every way the shader can come by the address has to lead to the same word.
        private bool TryFindSlotWord(Operand address, BasicBlock block, out int slot, out int word)
        {
            (slot, word) = (-1, 0);
            Dictionary<Operand, int> visited = new();
            Stack<(Operand Value, int Offset)> pending = new();
            List<Operand> sources = new();
            pending.Push((address, 0));

            while (pending.TryPop(out (Operand Value, int Offset) next))
            {
                Operand value = Utils.FindLastOperation(next.Value, block);

                if (value.Type == OperandType.Undefined)
                {
                    continue;
                }

                if (visited.TryGetValue(value, out int before))
                {
                    if (before != next.Offset)
                    {
                        return false;   // moves on with each turn of a loop
                    }

                    continue;
                }

                visited.Add(value, next.Offset);

                if (_spills.TryStep(value, sources))
                {
                    sources.ForEach(source => pending.Push((source, next.Offset)));
                }
                else if (TrySplitConstant(value, block, out Operand rest, out int constant))
                {
                    pending.Push((rest, next.Offset + constant));
                }
                else if (!TryReadEntry(value, next.Offset, out int valueSlot, out int valueWord) || (slot >= 0 && (slot, word) != (valueSlot, valueWord)))
                {
                    return false;
                }
                else
                {
                    (slot, word) = (valueSlot, valueWord);
                }
            }

            return slot >= 0;
        }

        private static bool TryReadEntry(Operand value, int offset, out int slot, out int word)
        {
            (slot, word) = (-1, offset / 4);

            if (value.Type != OperandType.ConstantBuffer || value.GetCbufSlot() != 0 || offset < 0 || (offset & 3) != 0 || word >= HandleWords)
            {
                return false;
            }

            int entry = value.GetCbufOffset() - EntryWord;
            slot = entry / EntryWords;

            return entry >= 0 && entry % EntryWords == 0 && slot < Constants.NxUniformSlots;
        }

        private bool TrySplitConstant(Operand value, BasicBlock block, out Operand rest, out int constant)
        {
            (rest, constant) = (null, 0);

            if (value.AsgOp is not Operation { Inst: Instruction.Add } add)
            {
                return false;
            }

            int index = TryReadConstant(add.GetSource(1), block, out constant) ? 1 : 0;
            rest = add.GetSource(1 - index);

            return index == 1 || TryReadConstant(add.GetSource(0), block, out constant);
        }

        private bool TryReadConstant(Operand operand, BasicBlock block, out int value)
        {
            operand = Utils.FindLastOperation(operand, block);
            value = 0;

            if (operand.Type == OperandType.Constant)
            {
                value = operand.Value;
                return true;
            }

            if (operand.Type != OperandType.ConstantBuffer || operand.GetCbufSlot() != 1 || (operand.GetCbufOffset() + 1) * 4 > _gpuAccessor.QueryConstantBuffer1Size())
            {
                return false;
            }

            value = (int)_gpuAccessor.ConstantBuffer1Read(operand.GetCbufOffset() * 4);
            return true;
        }
    }
}
