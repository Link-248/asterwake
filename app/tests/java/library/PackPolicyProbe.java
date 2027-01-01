package dev.nxnative.android.library;

/**
 * PackPolicy on the JVM: each argument line "<battery %> <charging 0|1> <thermal status> [<game running 0|1> <only while charging 0|1>]" prints the reason
 * (or "-"), then the readings for headroom 0.5, then whether
 * Android ending the job's process then counts toward the step's failure. Run by app/tests/test_android_packpolicy.py.
 */
public final class PackPolicyProbe {
    public static void main(String[] a) {
        for (String line : a) {
            String[] f = line.split(" ");
            if (f[0].equals("retry")) {
                System.out.println(PackPolicy.retryRewrite(f[1], f[2].equals("1"), Integer.parseInt(f[3]), f[4].equals("1")));
                continue;
            }
            if (f[0].equals("queue")) {
                System.out.println(PackPolicy.queueManual(f[1].equals("1"), f[2].equals("1"), f[3].equals("-") ? null : f[3], f[4], f[5].equals("-") ? null : f[5]));
                continue;
            }
            if (f[0].equals("automatic")) {
                System.out.println(PackPolicy.queueAutomatic(f[1].equals("1"), f[2].equals("1"), f[3].equals("-") ? null : f[3], f[4]));
                continue;
            }
            if (f[0].equals("resume")) {
                System.out.println(PackPolicy.resumeInPack(Integer.parseInt(f[1]), f[2].equals("1"), f[3], f[4]));
                continue;
            }
            if (f[0].equals("charging")) {
                System.out.println(PackPolicy.goOnInJob(Integer.parseInt(f[1]), f[2], f[3].equals("-") ? null : f[3]));
                continue;
            }
            if (f[0].equals("ends")) {   // ends <reason> <RssAnon kB> <VmSwap kB> <layer>
                long kb = PackPolicy.privateKb(java.util.List.of("Name:\tx", "RssAnon:\t " + f[2] + " kB", "RssFile:\t 9999999 kB", "VmSwap:\t " + f[3] + " kB"));
                System.out.println(kb + " " + PackPolicy.endsForPlay(f[1], kb, f[4].equals("1")));
                continue;
            }
            if (f[0].equals("holds")) { System.out.println(PackPolicy.holdsForPlay(f[1], Long.parseLong(f[2]))); continue; }
            if (f[0].equals("cached")) {   // cached <files> <played>...
                java.util.List<java.io.File> played = new java.util.ArrayList<>();
                for (int i = 2; i < f.length; i++) played.add(new java.io.File(f[1], f[i]));
                for (java.io.File x : PackPolicy.cachedByJobs(new java.io.File(f[1]), played)) System.out.println(x.getPath().substring(f[1].length() + 1));
                continue;
            }
            if (f[0].equals("further")) { System.out.println(PackPolicy.further(Long.parseLong(f[1]), Long.parseLong(f[2]), Long.parseLong(f[3]))); continue; }
            if (f[0].equals("shaders")) {
                System.out.println(PackPolicy.shaderWorkers(Integer.parseInt(f[1]), Integer.parseInt(f[2]), Long.parseLong(f[3]) << 20,
                        Long.parseLong(f[4]) << 20, f[5].equals("1")));
                continue;
            }
            int pct = Integer.parseInt(f[0]), th = Integer.parseInt(f[2]);
            boolean ch = f[1].equals("1"), game = f.length > 3 && f[3].equals("1"), only = f.length > 4 && f[4].equals("1");
            String r = PackPolicy.reason(pct, ch, game, only);
            System.out.println((r == null ? "-" : r) + "\t" + PackPolicy.readings(pct, ch, th, 0.5f) + "\t" + PackPolicy.killCounts(game));
        }
        System.out.println(PackPolicy.readings(50, false, 1, Float.NaN));
    }
}
