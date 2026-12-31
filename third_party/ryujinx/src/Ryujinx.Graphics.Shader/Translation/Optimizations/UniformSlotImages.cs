using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    // nxnative: image handles a compute shader loads from one of its uniform buffers through that buffer's address.
    //
    // NVN2 compute shaders can read a uniform buffer with global loads: c[0] has an entry with the address of each uniform slot (InstEmitAmpere.cs AMapC0), and the handle of an
    // image comes from LDG [entry + offset]. Unreal Engine 4.27 names nearly every image its compute shaders write that way. GlobalToStorage makes a storage buffer load of it, which
    // bindless elimination can only index a 32-entry array with, an array the host has nothing to bind to; an atomic was refused. The word lies at a fixed place of a slot the host
    // knows, so it is the same word as c[3 + slot][offset], a handle in the game's own uniform buffer, which the host reads when it binds.
    class UniformSlotImages
    {
        private const int EntryWord = 0x210 / 4;   // dmsh_abi.h DMSH_C0_CS_UBO: uniform slot r's address at 0x210 + 0x10 r
        private const int EntryWords = 4;
        private const int Slots = 14;              // c[3] to c[16], the banks a handle can name (vk_layout.py ubo_img)
        private const int HandleWords = 0x4000;    // a handle's word index has 14 bits

        private readonly BasicBlock[] _blocks;
        private readonly IGpuAccessor _gpuAccessor;
        private readonly SpilledValues _spills;

        private UniformSlotImages(BasicBlock[] blocks, IGpuAccessor gpuAccessor)
        {
            (_blocks, _gpuAccessor, _spills) = (blocks, gpuAccessor, new SpilledValues(blocks));
        }

        public static void RunPass(BasicBlock[] blocks, IGpuAccessor gpuAccessor) => new UniformSlotImages(blocks, gpuAccessor).Run();

        private void Run()
        {
            foreach (BasicBlock block in _blocks)
            {
                foreach (INode node in block.Operations)
                {
                    if (node is TextureOperation texOp && texOp.Inst.IsImage() && texOp.Flags.HasFlag(TextureFlags.Bindless) &&
                        TryFindWord(texOp.GetSource(0), block, out int slot, out int word))
                    {
                        texOp.SetSource(0, Cbuf(Constants.NxFirstUniformSlot + slot, word));
                    }
                }
            }
        }

        // The one uniform buffer word a handle can be. A load under a guard leaves 0 on the other path (LDG.P), or nothing: neither names an image.
        private bool TryFindWord(Operand handle, BasicBlock block, out int slot, out int word)
        {
            (slot, word) = (-1, 0);
            HashSet<Operand> visited = new();
            Stack<Operand> pending = new();
            List<Operand> sources = new();
            pending.Push(Utils.FindLastOperation(handle, block));

            while (pending.TryPop(out Operand value))
            {
                if (value.Type == OperandType.Undefined || (value.Type == OperandType.Constant && value.Value == 0) || !visited.Add(value))
                {
                    continue;
                }

                if (_spills.TryStep(value, sources))
                {
                    sources.ForEach(pending.Push);
                    continue;
                }

                if (value.AsgOp is not Operation { Inst: Instruction.Load, StorageKind: StorageKind.GlobalMemory } load ||
                    !TryFindSlotWord(load.GetSource(0), block, out int valueSlot, out int valueWord) ||
                    (slot >= 0 && (slot, word) != (valueSlot, valueWord)))
                {
                    return false;
                }

                (slot, word) = (valueSlot, valueWord);
            }

            return slot >= 0;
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

            return entry >= 0 && entry % EntryWords == 0 && slot < Slots;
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
