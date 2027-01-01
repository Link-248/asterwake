package android.util;

import java.io.*;

public class AtomicFile {
    private final File file;
    public AtomicFile(File file) { this.file = file; }
    public byte[] readFully() throws IOException {
        try (FileInputStream in = new FileInputStream(file)) { return in.readAllBytes(); }
    }
    public FileOutputStream startWrite() throws IOException {
        file.getParentFile().mkdirs();
        return new FileOutputStream(file);
    }
    public void finishWrite(FileOutputStream out) throws IOException { out.close(); }
    public void failWrite(FileOutputStream out) { throw new AssertionError("failed to write " + file); }
}
