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
    static class UniformSlotImages
    {
        private const int EntryWord = 0x210 / 4;   // dmsh_abi.h DMSH_C0_CS_UBO: uniform slot r's address at 0x210 + 0x10 r
        private const int EntryWords = 4;
        private const int Slots = 14;              // c[3] to c[16], the banks a handle can name (vk_layout.py ubo_img)
        private const int HandleWords = 0x4000;    // a handle's word index has 14 bits

        public static void RunPass(BasicBlock[] blocks, IGpuAccessor gpuAccessor)
        {
            foreach (BasicBlock block in blocks)
            {
                foreach (INode node in block.Operations)
                {
                    if (node is TextureOperation texOp && texOp.Inst.IsImage() && texOp.Flags.HasFlag(TextureFlags.Bindless) &&
                        TryFindWord(texOp.GetSource(0), block, gpuAccessor, out int slot, out int word))
                    {
                        texOp.SetSource(0, Cbuf(Constants.NxFirstUniformSlot + slot, word));
                    }
                }
            }
        }

        // The one uniform buffer word a handle can be. A load under a guard leaves 0 on the other path (LDG.P), or nothing: neither names an image.
        private static bool TryFindWord(Operand handle, BasicBlock block, IGpuAccessor gpuAccessor, out int slot, out int word)
        {
            (slot, word) = (-1, 0);

            foreach (Operand leaf in BindlessElimination.PhiLeaves(Utils.FindLastOperation(handle, block)))
            {
                if (leaf.Type == OperandType.Undefined || (leaf.Type == OperandType.Constant && leaf.Value == 0))
                {
                    continue;
                }

                if (leaf.AsgOp is not Operation { Inst: Instruction.Load, StorageKind: StorageKind.GlobalMemory } load ||
                    !TryFindSlotWord(load.GetSource(0), block, gpuAccessor, out int leafSlot, out int leafWord) ||
                    (slot >= 0 && (slot, word) != (leafSlot, leafWord)))
                {
                    return false;
                }

                (slot, word) = (leafSlot, leafWord);
            }

            return slot >= 0;
        }

        // The low half of an address: a uniform slot's entry in c[0], plus constants, in the instruction or in c[1], the shader's own (nearly every image atomic of Stellar Blade)
        private static bool TryFindSlotWord(Operand address, BasicBlock block, IGpuAccessor gpuAccessor, out int slot, out int word)
        {
            (slot, word) = (-1, 0);
            int offset = 0;
            address = Utils.FindLastOperation(address, block);

            while (address.AsgOp is Operation { Inst: Instruction.Add } add)
            {
                int index = TryReadConstant(add.GetSource(1), block, gpuAccessor, out int constant) ? 1 : 0;

                if (index == 0 && !TryReadConstant(add.GetSource(0), block, gpuAccessor, out constant))
                {
                    return false;
                }

                offset += constant;
                address = Utils.FindLastOperation(add.GetSource(1 - index), block);
            }

            if (address.Type != OperandType.ConstantBuffer || address.GetCbufSlot() != 0 || offset < 0 || (offset & 3) != 0 || offset / 4 >= HandleWords)
            {
                return false;
            }

            int entry = address.GetCbufOffset() - EntryWord;
            (slot, word) = (entry / EntryWords, offset / 4);

            return entry >= 0 && entry % EntryWords == 0 && slot < Slots;
        }

        private static bool TryReadConstant(Operand operand, BasicBlock block, IGpuAccessor gpuAccessor, out int value)
        {
            operand = Utils.FindLastOperation(operand, block);
            value = 0;

            if (operand.Type == OperandType.Constant)
            {
                value = operand.Value;
                return true;
            }

            if (operand.Type != OperandType.ConstantBuffer || operand.GetCbufSlot() != 1 || (operand.GetCbufOffset() + 1) * 4 > gpuAccessor.QueryConstantBuffer1Size())
            {
                return false;
            }

            value = (int)gpuAccessor.ConstantBuffer1Read(operand.GetCbufOffset() * 4);
            return true;
        }
    }
}
