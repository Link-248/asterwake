import java.nio.file.*;
import java.util.Set;
import jdk.internal.org.objectweb.asm.*;
import static jdk.internal.org.objectweb.asm.Opcodes.*;

/** Insert stop points after successful filesystem calls in a temporary desktop build.
 * No save method is selected by name or copied into the test. */
public class SaveFaults extends ClassVisitor {
    static final String PROBE = "dev/nxnative/android/library/SaveProbe";

    SaveFaults(ClassVisitor writer) { super(ASM8, writer); }

    public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        return new MethodVisitor(ASM8, super.visitMethod(access, name, desc, signature, exceptions)) {
            public void visitMethodInsn(int opcode, String owner, String method, String type, boolean itf) {
                if (owner.equals("java/io/File") && method.equals("list") && type.equals("()[Ljava/lang/String;")) {
                    super.visitMethodInsn(INVOKESTATIC, PROBE, "list", "(Ljava/io/File;)[Ljava/lang/String;", false);
                    return;
                }
                boolean sync = owner.endsWith("/SaveStore") && method.equals("dirSync");
                if (sync) visitInsn(DUP);
                super.visitMethodInsn(opcode, owner, method, type, itf);
                if (sync) {
                    super.visitMethodInsn(INVOKESTATIC, PROBE, "afterSync", "(Ljava/io/File;)V", false);
                } else if (owner.equals("java/io/File") && Set.of("delete", "mkdir", "mkdirs", "renameTo").contains(method)) {
                    visitLdcInsn(method);
                    super.visitMethodInsn(INVOKESTATIC, PROBE, "changed", "(ZLjava/lang/String;)Z", false);
                } else if (owner.equals("java/io/FileOutputStream") && !method.equals("getFD") || owner.equals("java/io/FileDescriptor") && method.equals("sync")
                        || owner.equals("java/io/RandomAccessFile") && method.equals("getChannel")
                        || owner.equals("java/nio/channels/FileChannel") && method.equals("force")) {
                    visitLdcInsn(method);
                    super.visitMethodInsn(INVOKESTATIC, PROBE, "tick", "(Ljava/lang/String;)V", false);
                }
            }
        };
    }

    public static void main(String[] args) throws Exception {
        Path root = Path.of(args[0], "dev/nxnative/android");
        for (String subject : Set.of("library/SaveStore", "library/SaveMigrate", "play/SaveChoice")) {
            Path path = root.resolve(subject + ".class");
            ClassReader reader = new ClassReader(Files.readAllBytes(path));
            ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
            reader.accept(new SaveFaults(writer), 0);
            Files.write(path, writer.toByteArray());
        }
    }
}
