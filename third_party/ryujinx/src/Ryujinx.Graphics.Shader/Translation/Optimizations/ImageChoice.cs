using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Collections.Generic;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    // nxnative: a choice of known image handles. A storage image cannot be read through the
    // sampled texture pool. Keep the actual handle and execute precisely one access, including
    // for an atomic without a destination. The caller has proved that the list is exhaustive.
    static class ImageChoice
    {
        public static void Replace(TransformContext context, LinkedListNode<INode> node, TextureOperation image, List<Operand> words)
        {
            int inputs = image.SourcesCount;
            int outputs = image.DestsCount;
            EmitterContext body = new();

            for (int index = 0; index < words.Count; index++)
            {
                Operand next = index == words.Count - 1 ? null : Label();
                if (next != null)
                {
                    body.BranchIfFalse(next, body.ICompareEqual(Argument(0), words[index]));
                }

                Operand[] args = new Operand[inputs];
                Operand[] result = new Operand[outputs];
                args[0] = words[index];
                for (int i = 1; i < inputs; i++)
                {
                    args[i] = Argument(i);
                }
                for (int i = 0; i < outputs; i++)
                {
                    result[i] = Local();
                }

                TextureOperation access = new(image.Inst, image.Type, image.Format, image.Flags, image.Set, image.Binding, image.Index, result, args);
                BindlessElimination.BindImage(context.ResourceManager, context.GpuAccessor, access, words[index]);
                body.Add(access);
                if (outputs == 0)
                {
                    body.Return();
                }
                else
                {
                    // A function returns the first word. Additional components are out arguments.
                    for (int i = 1; i < outputs; i++)
                    {
                        body.Copy(Argument(inputs + i - 1), result[i]);
                    }
                    body.Return(result[0]);
                }

                if (next != null)
                {
                    body.MarkLabel(next);
                }
            }

            Function function = new(ControlFlowGraph.Create(body.GetOperations()).Blocks, "image_choice", outputs != 0, inputs, outputs == 0 ? 0 : outputs - 1);
            Operand[] sources = new Operand[inputs + 1];
            Operand[] dests = new Operand[outputs];
            sources[0] = Const(context.Hfm.AddFunction(function));
            for (int i = 0; i < inputs; i++)
            {
                sources[i + 1] = image.GetSource(i);
            }
            for (int i = 0; i < outputs; i++)
            {
                dests[i] = image.GetDest(i);
            }

            node.List.AddBefore(node, new Operation(Instruction.Call, 0, dests, sources));
            Utils.DeleteNode(node, image);
        }
    }
}
