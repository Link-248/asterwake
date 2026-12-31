package dev.nxnative.android.formats;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** A program's main.npdm: its program ID, and the cores, priorities and stack it asks for */
public final class Npdm {
    private Npdm() {}

    /** The ACI0 program ID of a main.npdm, as 16 upper-case hex digits (prepare/formats/gamedump.py program_id). */
    public static String programId(File npdm) throws IOException {
        try (RandomAccessFile r = new RandomAccessFile(npdm, "r")) {
            byte[] h = new byte[0x80];
            r.readFully(h);
            if (h[0] != 'M' || h[1] != 'E' || h[2] != 'T' || h[3] != 'A') throw new Nsp.Refused(Nsp.CUT_OFF, npdm + ": not an NPDM");
            long off = le32(h, 0x70);
            byte[] aci = new byte[0x18];
            r.seek(off);
            r.readFully(aci);
            return aciProgramId(aci, npdm.toString());
        }
    }

    /** The same, of a main.npdm's bytes (a .nup's: Nup.programId); name says which in an error */
    public static String programId(byte[] npdm, String name) throws IOException {
        if (npdm.length < 0x80 || npdm[0] != 'M' || npdm[1] != 'E' || npdm[2] != 'T' || npdm[3] != 'A') throw new Nsp.Refused(Nsp.CUT_OFF, name + ": not an NPDM");
        long off = le32(npdm, 0x70);
        if (off + 0x18 > npdm.length) throw new IOException(name + ": no ACI0 section");
        return aciProgramId(java.util.Arrays.copyOfRange(npdm, (int) off, (int) off + 0x18), name);
    }

    public static String checkedProgramId(byte[] npdm, String name) throws IOException {
        String id = programId(npdm, name);
        long off = le32(npdm, 0x70), size = le32(npdm, 0x74);
        if (off < 0x80 || size < 0x18 || off + size > npdm.length) throw new IOException(name + ": invalid ACI0 section bounds");
        return id;
    }

    /** The cores a main.npdm lets the program's threads use, as a mask (bit n: core n), from its kernel capabilities' ThreadInfo; 0 when it does not say or is damaged */
    public static int coreMask(byte[] npdm) {
        long w = threadInfo(npdm);
        int first = (int) (w >> 16 & 0xff), last = (int) (w >> 24 & 0xff);
        return w != 0 && first <= last && last < 8 ? (1 << last + 1) - (1 << first) : 0;
    }

    /** The thread priorities it lets them use, as a mask (bit n: priority n); 0 as above */
    public static long prioMask(byte[] npdm) {
        long w = threadInfo(npdm);
        int lowest = (int) (w >> 4 & 0x3f), highest = (int) (w >> 10 & 0x3f);   // the highest priority is the smallest number
        return w != 0 && highest <= lowest ? -1L >>> 63 - lowest & -1L << highest : 0;
    }

    /** The host's settings from a main.npdm: the cores and priorities the program may use, the main thread's priority and core (hle_svc.c core_mask, priority_mask; hle_thread.c main_thread_place) */
    public static List<String> env(byte[] npdm) {
        List<String> env = new ArrayList<>();
        int cores = coreMask(npdm); long prios = prioMask(npdm);
        if (cores != 0) env.add("DM_NPDM_CORES=0x" + Integer.toHexString(cores));
        if (prios != 0) env.add("DM_NPDM_PRIO=0x" + Long.toHexString(prios));
        if (cores == 0 || prios == 0) return env;
        int prio = npdm[0xe] & 0xff, core = npdm[0xf] & 0xff;
        if (prio < 64 && core < 8 && (prios >>> prio & 1) != 0 && (cores >> core & 1) != 0) env.add("DM_NPDM_MAIN=" + prio + "," + core);
        long stack = le32(npdm, 0x1c) & 0xffffffffL;
        // META Is64BitInstruction. Translated code uses a separate stack in the guest window.
        int initial = (npdm[0xc] & 1) != 0 ? 8 << 20 : 4 << 20;   // nxlaunch.c HOST_STACK, arm32.h ARM32_MAIN_STACK
        if (stack > initial && stack <= 256 << 20) env.add("DM_NPDM_STACK=" + stack);
        return env;
    }

    /** The ThreadInfo word of a main.npdm's kernel capabilities, 0 for none */
    private static long threadInfo(byte[] npdm) {
        if (npdm.length < 0x80 || npdm[0] != 'M' || npdm[1] != 'E' || npdm[2] != 'T' || npdm[3] != 'A') return 0;
        long aci = le32(npdm, 0x70), size = le32(npdm, 0x74);
        if (aci < 0x80 || size < 0x40 || aci + size > npdm.length) return 0;
        long caps = le32(npdm, (int) aci + 0x30), n = le32(npdm, (int) aci + 0x34);
        if (caps < 0x40 || caps + n > size) return 0;
        for (long o = aci + caps; o + 4 <= aci + caps + n; o += 4) {
            long w = le32(npdm, (int) o);
            if ((w & 0xf) == 7) return w;   // ThreadInfo: three one bits, then lowest and highest priority (6 bits each), first and last core (8 bits each)
        }
        return 0;
    }

    private static String aciProgramId(byte[] aci, String name) throws IOException {
        if (aci[0] != 'A' || aci[1] != 'C' || aci[2] != 'I' || aci[3] != '0') throw new IOException(name + ": no ACI0 section");
        long id = le32(aci, 0x10) | (le32(aci, 0x14) << 32);
        return String.format(Locale.ROOT, "%016X", id);
    }

    private static long le32(byte[] b, int o) {
        return (b[o] & 0xffL) | (b[o + 1] & 0xffL) << 8 | (b[o + 2] & 0xffL) << 16 | (b[o + 3] & 0xffL) << 24;
    }
}
