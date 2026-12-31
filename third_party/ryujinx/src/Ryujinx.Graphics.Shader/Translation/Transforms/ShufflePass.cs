using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation.Optimizations;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Transforms
{
    class ShufflePass : ITransformPass
    {
        public static bool IsEnabled(IGpuAccessor gpuAccessor, ShaderStage stage, TargetLanguage targetLanguage, FeatureFlags usedFeatures)
        {
            return usedFeatures.HasFlag(FeatureFlags.Shuffle);
        }

        public static LinkedListNode<INode> RunPass(TransformContext context, LinkedListNode<INode> node)
        {
            Operation operation = (Operation)node.Value;

            HelperFunctionName functionName = operation.Inst switch
            {
                Instruction.Shuffle => HelperFunctionName.Shuffle,
                Instruction.ShuffleDown => HelperFunctionName.ShuffleDown,
                Instruction.ShuffleUp => HelperFunctionName.ShuffleUp,
                Instruction.ShuffleXor => HelperFunctionName.ShuffleXor,
                _ => HelperFunctionName.Invalid,
            };

            if (functionName == HelperFunctionName.Invalid || operation.SourcesCount != 3 || operation.DestsCount != 2)
            {
                return node;
            }

            Operand result = operation.GetDest(0);
            Operand valid = operation.GetDest(1);
            Operand value = operation.GetSource(0);
            Operand index = operation.GetSource(1);
            Operand mask = operation.GetSource(2);

            operation.Dest = null;

            if (GetQuadInst(context, functionName, index, mask) is { } quadInst)
            {
                node.List.AddBefore(node, new Operation(Instruction.Copy, valid, Const(IrConsts.True)));

                LinkedListNode<INode> quadNode = node.List.AddBefore(node, new Operation(quadInst, result, value, index));

                Utils.DeleteNode(node, operation);

                return quadNode;
            }

            int functionId = context.Hfm.GetOrCreateShuffleFunctionId(functionName, context.GpuAccessor.QueryHostSubgroupSize());

            Operand[] callArgs = [Const(functionId), value, index, mask, valid];

            LinkedListNode<INode> newNode = node.List.AddBefore(node, new Operation(Instruction.Call, 0, result, callArgs));

            Utils.DeleteNode(node, operation);

            return newNode;
        }

        // nxnative: a pixel's read of a neighbour in its own 2x2 quad (SHFL.BFLY by 1..3 or SHFL.IDX in segments of 4, always valid), as a quad
        // operation.
        // A subgroup shuffle need not see helper invocations, and Turnip ends them before it: at triangle edges the read returned garbage.
        // Wide hosts (Vulkan) only; Metal's simd_shuffle keeps its helper threads.
        private static Instruction? GetQuadInst(TransformContext context, HelperFunctionName functionName, Operand index, Operand mask)
        {
            if (context.Stage != ShaderStage.Fragment ||
                context.GpuAccessor.QueryHostSubgroupSize() <= 32 ||
                index.Type != OperandType.Constant || index.Value is < 0 or > 3 ||
                mask.Type != OperandType.Constant || (mask.Value & 0x1c03) != 0x1c03)
            {
                return null;
            }

            return functionName switch
            {
                HelperFunctionName.Shuffle => Instruction.QuadBroadcast,
                HelperFunctionName.ShuffleXor when index.Value != 0 => Instruction.ShuffleXor,
                _ => null,
            };
        }
    }
}
