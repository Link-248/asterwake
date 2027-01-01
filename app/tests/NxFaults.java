import java.nio.file.*;
import java.util.Set;
import jdk.internal.org.objectweb.asm.*;
import static jdk.internal.org.objectweb.asm.Opcodes.*;

/** Run publication with verified inputs and inject a stop after each successful change. */
public class NxFaults extends ClassVisitor {
    static final String PLAYER = "dev/nxnative/android/NxPlayback";
    static final String PROBE = "dev/nxnative/android/PlaybackProbe";

    NxFaults(ClassVisitor writer) { super(ASM8, writer); }

    public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        return new MethodVisitor(ASM8, super.visitMethod(access, name, desc, signature, exceptions)) {
            public void visitMethodInsn(int opcode, String owner, String method, String type, boolean itf) {
                if (owner.equals(PLAYER) && Set.of("checkConverted", "standaloneChecks").contains(method)) owner = PROBE;
                super.visitMethodInsn(opcode, owner, method, type, itf);
                if (owner.equals("java/nio/file/Files") && Set.of("move", "delete", "deleteIfExists").contains(method)
                        || owner.equals("android/util/AtomicFile") && Set.of("finishWrite", "delete").contains(method)
                        || owner.equals("java/nio/channels/FileChannel") && method.equals("force")) {
                    visitLdcInsn(method);
                    super.visitMethodInsn(INVOKESTATIC, PROBE, "step", "(Ljava/lang/String;)V", false);
                }
            }
        };
    }

    public static void main(String[] args) throws Exception {
        Path path = Path.of(args[0], PLAYER + ".class");
        ClassReader reader = new ClassReader(Files.readAllBytes(path));
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new NxFaults(writer), 0);
        Files.write(path, writer.toByteArray());
    }
}
