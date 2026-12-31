package dev.nxnative.android;

import dev.nxnative.android.settings.VersionExtras;
import dev.nxnative.android.settings.Profile;
import java.io.File;
import java.nio.file.Files;
import java.util.List;
import java.util.TreeMap;

/** VersionExtras and Profile's use of it: offered for the exact build alone, and for the shapes only where the pack has the gates (app/tests/test_version_extras.py) */
public final class VersionExtrasJvmTest {
    private static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
    private static File pack(File packs, String id, String build, String fixups, String module) throws Exception {
        File d = new File(packs, id);
        Files.createDirectories(d.toPath());
        Files.writeString(new File(d, "pack.tsv").toPath(), "format\t1\nbuild\tmain=" + build + "\nbuild\tsdk=00\n");
        Files.writeString(new File(d, module + ".fixups.tsv").toPath(), fixups);
        return d;
    }
    private static Profile game(File reg, String id) throws Exception {
        Files.createDirectories(new File(reg, id).toPath());
        Files.writeString(new File(new File(reg, id), "title").toPath(), "A game");
        return Profile.of(id);
    }
    public static void main(String[] a) throws Exception {
        File t = new File(a[0]), reg = new File(t, "profiles"), packs = new File(t, "packs");
        Profile.registry = reg; Profile.packs = packs;
        String dkb = "040074A01BF12000", few = "04007EF01F8AE000", mtf = "0400D4201C6EA000", star = "0400E88025B1A000", pkp = "0400A3A01EE4C000", gates = "# VERSION_GATES\t1\n";
        Profile p = game(reg, dkb);
        check(p.generated && p.extras == null && !p.hasResolution() && !p.drs && p.shapes().isEmpty(), "not prepared yet: nothing known");
        pack(packs, dkb, "00112233445566778899aabbccddeeff", gates, "main");
        p = game(reg, dkb);
        check(p.extras == null && !p.hasResolution() && !p.drs && p.shapes().isEmpty(), "another version of the game: nothing of this one's");
        File d = pack(packs, dkb, "e25c90c1c136638885659fd55bf8a03b", "# TEXT_END\t0x1\n", "main");
        p = game(reg, dkb);
        check(p.resolution.equals("window") && p.extras.window.equals("1920x1080") && !p.extras.inHand && p.drs && p.extras.measured && p.shapes().isEmpty(), "this version, a pack from before the gates: no shapes");
        pack(packs, dkb, "e25c90c1c136638885659fd55bf8a03b", "# TEXT_END\t0x1\n" + gates, "main");
        check(game(reg, dkb).shapes().equals("21:9,4:3,10:9,1:1"), "its shapes");
        pack(packs, mtf, "104bce6874603701935eb76cb7d8b59e", gates, "nro0");
        p = game(reg, mtf);
        check(p.shapes().equals("21:9,4:3,10:9,1:1"), "the gates are in the game's NRO");
        check(p.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0", "DM_GRAPHICS_SIZE=960x540")), "" + p.resolutionEnv("960x540"));
        pack(packs, few, "db93b0125f4850601d61c3edde012f8e", "", "main");
        p = game(reg, few);
        check(p.extras.env.equals("DM_AV1_DAV1D_FP=1") && p.extras.inHand && p.extras.window.isEmpty() && p.renderCfg() && "43".equals(p.aspectVariant("4:3")) && "43".equals(p.aspectVariant("screen")) && p.shapes().isEmpty() && p.cheats, "Fortune's Weave's three rows, layouts and cheat file");
        check(p.renderPool(new Profile.Render("2560x1440", 100, true), true) == 2048 && p.renderPool(new Profile.Render("1920x1080", 50, true), true) == 1008, "its pool sizes");
        File f = VersionExtras.cheatFile(new File(packs, few), "DB93B0125F485060");
        check(f != null && f.getPath().endsWith("cheats/DB93B0125F485060.txt") && f.length() > 1000 && VersionExtras.cheatFile(new File(packs, dkb), "E25C90C1C1366388") == null, "the cheat file");
        pack(packs, pkp, "76a489f3bd3642fa5e18bd83d32c98ba", gates, "main");
        p = game(reg, pkp);
        check(p.shapes().equals("screen") && "43".equals(p.aspectVariant("4:3")) && p.resolutionEnv("1280x720").equals(List.of("DM_WINDOW_SIZE=1280x720")), "Pokopia");
        pack(packs, star, "a7730d0f74d168d90422354c8317f76f", "", "main");
        p = game(reg, star);
        check(p.extras.sizes.equals("518400/1440000") && p.scenes.split(";").length == 4 && !p.hasResolution() && p.shapes().isEmpty(), "Star Fox's scene sizes");
        VersionExtras smg = VersionExtras.of("9d08cadcbcc1cea428381745291f8bc2"), th = VersionExtras.of("89048449ba238c8cf565518b83bf02d3");
        check(smg.touch && !smg.inHand && smg.fps60.isEmpty(), "in hand for touch keeps the docked size");
        check(!th.inHand && !th.touch && th.sizes.isEmpty() && th.hand60 && th.main60 && th.fps60.equals("DM_FPS_TARGET=60"), "Three Houses at its own 30 fps needs no smaller size; at 60 it starts in hand");
        check(VersionExtras.of("3c10ec35c5ef4c3686b4053afb0e58e7").fps60.equals("DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display"), "NieR's 60 fps");
        check(th.fixed60 && VersionExtras.of("df3766a2bb651a3e822828abf10b6f7b").fixed60, "Three Houses and Dark Souls: the next start");
        for (String b : new String[] {"c3cf52bf2b05d7310884971b50bcccb8", "cd57b23fa4bbad65803d9788c01821ee", "277178b7dba1b6d4949a84778d4abc58", "0effe4af1dec3a7966b934d4a7c3d2bf", "3c10ec35c5ef4c3686b4053afb0e58e7",
                "98397a10419894652f372d4dc1b6fc2c", "799d1061182c1302e08e706b84ce76e5", "646761f643afebb379edd5e6a5151af2", "4b159f0f7a360669738390ee8657b4f0"})
            check(VersionExtras.of(b).main60 && !VersionExtras.of(b).fixed60, b + " changes its rate while it runs");
        VersionExtras lm = VersionExtras.of("79e5950ffa85acf63e28c9aec051eac2");
        check(!lm.main60 && !lm.hand60 && lm.fps60.equals("DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display") && lm.fps60Ready(null), "Luigi's Mansion 3: the host raises its limiter, nothing to prepare");
        String three = "010055D009F78000", key = "ab12 target=android";
        File td = pack(packs, three, "89048449ba238c8cf565518b83bf02d3", "", "main"), s60 = new File(td, "fps60");
        check(!game(reg, three).fps60Ready(), "prepared before there was a choice of 60");
        s60.mkdirs(); Files.writeString(new File(td, "main.android.key").toPath(), key + "\n"); Files.writeString(new File(s60, "main.patched.bin").toPath(), "x");
        Files.writeString(new File(s60, "main.android.key").toPath(), key + " variant=fps60 0123456789abcdef\n");
        check(Profile.of(three).fps60Ready(), "its 60 fps main is there");
        Files.writeString(new File(td, "main.android.key").toPath(), "cd34 target=android\n");
        check(!Profile.of(three).fps60Ready(), "one left from another rewriter or file is not used");
        check(!p.dlss, "no DLSS seen yet"); Profile.dlssSeen(star); check(Profile.of(star).dlss && !Profile.of(few).dlss, "seen: its upscaler's modes from now on");
        File other = pack(new File(t, "elsewhere"), star, "00112233445566778899aabbccddeeff", "", "main");
        Profile.pack(star, other.getPath()); check(Profile.of(star).extras == null, "another version is started: the prepared known one has no say");
        Profile.pack(star, null); check(Profile.of(star).extras != null, "none named: as before");
        Files.delete(new File(new File(reg, star), "dlss").toPath()); check(!Profile.of(star).dlss, "a pack without a dlss row");
        Files.writeString(new File(other, "pack.tsv").toPath(), "format\t1\nbuild\tmain=00\ndlss\t1\n");
        Profile.pack(star, other.getPath()); check(Profile.of(star).dlss, "the preparation found DLSS in the code: its choices are there before the first start");
        Profile.pack(star, null);
        TreeMap<String, String> mods = new TreeMap<>();
        mods.put("main", "00112233445566778899aabbccddeeff"); mods.put("sdk", "00112233445566778899aabbccddeeff");
        check(Profile.register(new File(t, "dump"), dkb, "A game", 1, mods).extras == null, "the version named by the import decides, not another pack of the game");
        System.out.println("ok");
    }
}
