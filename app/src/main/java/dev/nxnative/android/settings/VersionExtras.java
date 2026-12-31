package dev.nxnative.android.settings;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Choices that only one exact version of a game can have, offered when that version runs without a profile: a render size its code has a place for, a picture shape of its own
 * engine, a 4:3 layout made for it, a cheat file. Each stays at the game's own until the player picks it (Prefs.picked); no game needs one to start or to look right.
 * How a version starts without a pick (sizes, inHand, window) is the size it was tuned to, where the first start of Fast or Sharp would draw a larger or a much smaller one.
 * The table comes from the games' profiles (prepare/survey/version_extras.py), by the main module's build ID. No Android classes.
 */
public final class VersionExtras {
    // <table: prepare/survey/version_extras.py>
    private static final String[][] TABLE = {
        {"94ceae325c205c4b9d6f7235552f28fd", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // Pokémon Brilliant Diamond
        {"38f59cbda2eb9c44b72f94c4d25935a2", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // Pokémon Shining Pearl
        {"799d1061182c1302e08e706b84ce76e5", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // Need For Speed™ Hot Pursuit Remastered
        {"c3cf52bf2b05d7310884971b50bcccb8", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60 DM_FPS_HOLD=off", "", ""},   // Hyrule Warriors: Age of Calamity
        {"f5ab74b9d45f955de2dc91da8e039c57", "", "", "", "", "", "", "touch", "", "", "", "", ""},   // Taiko Risshiden V DX
        {"a6bd61cfb142e663f59f4d92b4ed0474", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // DRAGON QUEST III HD-2D Remake
        {"df3766a2bb651a3e822828abf10b6f7b", "", "", "", "", "", "", "", "", "", "main fixed DM_FPS_TARGET=60", "", ""},   // DARK SOULS: REMASTERED
        {"b337cdea2be300e638a0dfb74e9115a9", "", "", "", "", "", "", "", "", "", "DM_PRESENT_INTERVAL=display", "", ""},   // Monster Train 2
        {"9fe60a212cff9b9a3656ab63d4f882e5", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // OCTOPATH TRAVELER 0
        {"89048449ba238c8cf565518b83bf02d3", "", "", "", "", "", "", "", "", "", "hand main fixed DM_FPS_TARGET=60", "", ""},   // Fire Emblem: Three Houses
        {"3c10ec35c5ef4c3686b4053afb0e58e7", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // NieR:Automata The End of YoRHa Edition
        {"d4b150b29a931cd381e2a30318fc299f", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // Persona 5 Royal
        {"84e182f72ee1da4f477804bd05b54c15", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // FINAL FANTASY RESONANCE
        {"0a4f14a5c12f470a4d3168a8f2ae6005", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_UE_FPS_CVAR=Project.FrameRateLimit", "", ""},   // SHIN MEGAMI TENSEI V: Vengeance
        {"909e904af78ac1b8deefe97ab2ccdb51", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // The Legend of Zelda: Link's Awakening
        {"1719aabfa5eae42b132b65770b871288", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // DRAGON QUEST XI S: Echoes of an Elusive Age – Definitive Edition
        {"4b159f0f7a360669738390ee8657b4f0", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60", "", ""},   // ASTRAL CHAIN
        {"cd57b23fa4bbad65803d9788c01821ee", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60", "", ""},   // The Legend of Zelda: Breath of the Wild
        {"9f221e1afa65ba5443e955158ab97da8", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // The Legend of Zelda: Echoes of Wisdom
        {"a16802625e7826bf83b6f9708e475b91", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // Pokémon Shield
        {"646761f643afebb379edd5e6a5151af2", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60", "", ""},   // Metroid Dread
        {"9d08cadcbcc1cea428381745291f8bc2", "", "", "", "", "", "", "touch", "", "", "", "", ""},   // Super Mario Galaxy
        {"41eae379c103e9a512cfa931ba400e93", "", "", "", "", "", "", "touch", "", "", "", "", ""},   // Captain Toad: Treasure Tracker
        {"0d9649011312f62e93f6a5673a09d7e9", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // OCTOPATH TRAVELER II
        {"f7ec03e4cb9de3bd8319d4e899d2e9cc", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // DRAGON QUEST VII Reimagined
        {"a3b75bcd3311385aeed67fbeeb79cbb7", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // Pokémon Sword
        {"c9a3dd7702075ecd90101f4555389582", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // Monster Hunter Rise
        {"b74dfd27fc9da1b4e19d06e3d40dd370", "", "", "", "", "", "", "", "", "", "DM_PRESENT_INTERVAL=display DM_FPS_LIMIT=60", "", ""},   // My Time at Sandrock
        {"b7f965b9d7227db8e29f04e84ea7331b", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // FINAL FANTASY RESONANCE (Asian release)
        {"98397a10419894652f372d4dc1b6fc2c", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // NieR:Automata The End of YoRHa Edition
        {"a48c0de3bc353efa0e4d359bde05ef24", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // EA SPORTS FC 27
        {"9cb4490e8a718bae392c59b0368d7c4e", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // TRIANGLE STRATEGY
        {"294d920907e888814f9040550861fdf5", "", "", "", "", "", "", "touch", "", "", "", "", ""},   // Balatro
        {"ddb633241838c09038ff06706f68aecc", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60", "", ""},   // DRAGON QUEST I & II HD-2D Remake
        {"79e5950ffa85acf63e28c9aec051eac2", "", "", "", "", "", "", "", "", "", "DM_FPS_TARGET=60 DM_PRESENT_INTERVAL=display", "", ""},   // Luigi's Mansion 3
        {"0effe4af1dec3a7966b934d4a7c3d2bf", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60 DM_FPS_HOLD=off", "", ""},   // Paper Mario: The Thousand-Year Door
        {"277178b7dba1b6d4949a84778d4abc58", "", "", "", "", "", "", "", "", "", "main DM_FPS_TARGET=60", "", ""},   // The Legend of Zelda: Tears of the Kingdom
        {"1c689518406930512c13ddf4217e7676", "", "", "", "", "", "", "", "", "", "DM_PRESENT_INTERVAL=display DM_FPS_LIMIT=60", "", ""},   // Crash Team Racing Nitro-Fueled
        {"4c4513d976582b4a7a766401a8ea6dbf", "", "", "", "", "", "", "touch", "", "", "", "", ""},   // Super Mario Galaxy 2
        {"663c2e087a083f05307f229dfc4042d5", "", "", "", "", "", "1", "", "", "", "", "", ""},   // Splatoon Raiders
        {"e76e60ef4fe21decb40223b5de5e6396", "", "", "", "", "", "", "518400/230400", "", "", "", "", ""},   // Fast Fusion
        {"e0f3ccfaf50065ae4ea01eb5aeb13b1a", "", "", "", "", "main|21:9,4:3,10:9,1:1", "", "", "", "[Ocarina of Time v131072 game data; notes: README Cheats]\n[Chains confirmed by disassembly; Health and Magic open]\n[Key list from NX2navi-Trainer by Miragui (MIT licence)]\n[--SectionStart:Player--]\n[Infinite Rupees (999)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 0000966C\n640F0000 00000000 000003E7\n[Infinite Health (experimental)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009694\n540E2F00 00000028\nA4EF0000\n[Infinite Magic (experimental)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 000096E4\n540E2F00 00000050\nA4EF0000\n[--SectionEnd:Player--]\n[--SectionStart:Ammo--]\n[Infinite Arrows (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009D4C\n640F0000 00000000 00000063\n[Infinite Bombs (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009D74\n640F0000 00000000 00000063\n[Infinite Bombchus (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009E14\n640F0000 00000000 00000063\n[Infinite Deku Nuts (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009F54\n640F0000 00000000 00000063\n[Infinite Deku Seeds (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009F7C\n640F0000 00000000 00000063\n[Infinite Deku Sticks (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 00009FA4\n640F0000 00000000 00000063\n[--SectionEnd:Ammo--]\n[--SectionStart:Items--]\n[Infinite Magic Beans (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 0000A15C\n640F0000 00000000 00000063\n[Infinite Business Scrub Seeds (99)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 0000A544\n640F0000 00000000 00000063\n[Gold Skulltula Tokens (100)]\n580F0000 04E842A8\n580F1000 000000D8\n780F0000 0000A684\n640F0000 00000000 00000064\n[--SectionEnd:Items--]\n", "", "DM_OOT_MAX_RESOLUTION|Max resolution|Keeps the 3D scene at full size: sharper, more GPU work. Best with Resolution › Quality|restart|DM_OOT_TEXTURE_POOL_X2|OOT_PATCHES|;DM_OOT_TEXTURE_POOL_X2|Texture pool ×2|Twice the game's starting graphics memory. Max resolution needs it|restart||OOT_PATCHES|;DM_OOT_FPS_UNLOCK|Unlocked frame rate|Game logic follows real time, so speed holds when fps changes. Does not raise fps|restart||OOT_PATCHES|", "1"},   // The Legend of Zelda: Ocarina of Time
        {"e25c90c1c136638885659fd55bf8a03b", "window", "1", "", "", "main|21:9,4:3,10:9,1:1", "1", "1920x1080", "", "", "", "", ""},   // Donkey Kong Bananza
        {"9ede03836568bcd34434dfc29bc61e04", "", "", "", "", "", "", "1327104/2073600", "", "", "", "", ""},   // Kirby Air Riders
        {"db93b0125f4850601d61c3edde012f8e", "render:720:2048x1152:1280x720:1008:1536=1920x1080/2048=2560x1440:1440", "", "", "43=4:3,43=screen", "", "", "hand", "DM_AV1_DAV1D_FP=1", "[Fortune's Weave v131072 unit table; notes: README Cheats]\n[Every cheat here: chains confirmed by code, no phone run yet]\n[--SectionStart:Army--]\n[Gold: confirmed by code]\n[Gold 9,999,999]\n580F0000 0220AB10\nC086F400 00000000 00000000\n780F0000 00000048\n640F0000 00000000 0098967F\n20000000\n[--SectionEnd:Army--]\n[--SectionStart:Party--]\n[Stats: confirmed by code]\n[Party: all stats at cap]\n580F0000 0220A350\n580F1000 00000038\nC086F400 00000000 00000000\n300E0000 000000FA\nC1010030\n58012F00 000001B8\nC1070030\nC0861400 00000000 00000000\n40020000 00000000 000000FF\n51022100 00000010\nC0152400 00000000\n40070000 00000000 00000001\n20000000\nC0122400 00000004\nC0142400 00000007\n40070000 00000000 00000001\n20000000\n20000000\n20000000\nC0457400 00000001\n58032F00 00000188\nC0863400 00000000 00000000\n52062300 00000232\nA26F0200 000001D4\n52062300 00000234\nA26F0200 000001D6\n52062300 00000236\nA26F0200 000001D8\n52062300 00000238\nA26F0200 000001DA\n52062300 0000023A\nA26F0200 000001DC\n52062300 0000023C\nA26F0200 000001DE\n52062300 0000023E\nA26F0200 000001E0\n52062300 00000240\nA26F0200 000001E2\n52062300 00000242\nA26F0200 000001E4\n20000000\n20000000\n780F0000 000008B0\n310E0000\n20000000\n[Level: unverified (open: class level caps, level-up gains)]\n[Party: max level and EXP (experimental)]\n580F0000 0220A350\n580F1000 00000038\nC086F400 00000000 00000000\n58040000 02219A18\n58050000 02219A20\n98155040\n78054000 00000002\nC0815400 00000000 00000063\n40050000 00000000 00000063\n20000000\nC0865400 00000000 00000000\n98185100 00000000 00000001\n78083000 00000002\n98088040\n54062800 00000000\n300E0000 000000FA\nC1010030\n58012F00 000001B8\nC1070030\nC0861400 00000000 00000000\n40020000 00000000 000000FF\n51022100 00000010\nC0152400 00000000\n40070000 00000000 00000001\n20000000\nC0122400 00000004\nC0142400 00000007\n40070000 00000000 00000001\n20000000\n20000000\n20000000\nC0457400 00000001\nA15F0200 000001F2\nA46F0200 000001F8\n20000000\n780F0000 000008B0\n310E0000\n20000000\n20000000\n[Weapon EXP: unverified (open: slot names, rank effects)]\n[Party: max weapon/class EXP (experimental)]\n580F0000 0220A350\n580F1000 00000038\nC086F400 00000000 00000000\n58040000 02219A58\n58050000 02219A60\n98155040\n78054000 00000002\nC0815400 00000000 0000000C\n40050000 00000000 0000000C\n20000000\nC0865400 00000000 00000000\n98185100 00000000 00000001\n78083000 00000002\n98088040\n54062800 00000000\n300E0000 000000FA\nC1010030\n58012F00 000001B8\nC1070030\nC0861400 00000000 00000000\n40020000 00000000 000000FF\n51022100 00000010\nC0152400 00000000\n40070000 00000000 00000001\n20000000\nC0122400 00000004\nC0142400 00000007\n40070000 00000000 00000001\n20000000\n20000000\n20000000\nC0457400 00000001\n58032F00 00000188\nC0863400 00000000 00000000\nC1090030\n52092300 00000262\n980AF100 00000000 00000202\n980BF100 00000000 0000021C\n300D0000 0000000D\n945C9100 00000001\nC046C400 00000000\nA26A0000\nA15B0000\n20000000\n780A0000 00000002\n780B0000 00000001\n78094000 00000001\n310D0000\n20000000\n20000000\n780F0000 000008B0\n310E0000\n20000000\n20000000\n[--SectionEnd:Party--]\n", "", "", ""},   // Fire Emblem Fortune's Weave
        {"76a489f3bd3642fa5e18bd83d32c98ba", "window", "", "", "43=4:3", "main|screen", "", "", "", "", "", "", ""},   // Pokemon Pokopia
        {"104bce6874603701935eb76cb7d8b59e", "scale:original=1/console,2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld,960x540=2/handheld", "", "", "", "nro0|21:9,4:3,10:9,1:1", "", "", "", "", "", "", ""},   // Mario Tennis Fever
        {"a7730d0f74d168d90422354c8317f76f", "", "", "s060|60%: 3D up to 1152x648|0.6|arg|-render_resolution_scale_console=0.6 -render_resolution_scale_handheld=0.6;s075|75%: 3D up to 1440x810|0.75|arg|-render_resolution_scale_console=0.75 -render_resolution_scale_handheld=0.75;s100|100%: 3D up to 1920x1080|1.0|arg|-render_resolution_scale_console=1.0 -render_resolution_scale_handheld=1.0;nodynres|The game's 50%, no dynamic resolution: 3D 960x540|-|arg|-no_render_dynres_enabled", "", "", "", "518400/1440000", "", "", "", "", ""},   // Star Fox
    };
    // </table>

    final String resolution, scenes, variants, gates, aspects, cheats;   // as Profile's fields of these names; gates: the module whose fixups say that the shapes' gates are in place
    final String options; final boolean vegetation;   // choices the preparation patches in for this build (Profile.parseOptions), and less grass and bushes
    public final String env;             // an environment line of every start, no choice: a film decoder; empty: none
    public final String sizes, window;   // sizes: "<Sharp>/<Fast>" 3D scene pixels, for DM_AUTO_SIZES; window: DM_WINDOW_SIZE; empty: none
    public final boolean inHand, touch;  // starts in handheld mode: with its sizes (DM_OPMODE=0), or for its touch screen at the docked size (DM_START_IN_HAND)
    public final String fps60;          // the environment of a start at 60 fps where the game itself holds 30; empty: the version has none
    public final boolean hand60;        // and that start is in handheld mode
    public final boolean main60;        // and it needs a second main, made by the preparation (fps60Ready)
    public final boolean fixed60;       // whose patches hold 60 only: another rate is a start from the game's own main. The others change their rate while they run
    public final boolean drs, measured;   // measured: the game steps its world by the frame rate it is told, so it can hold 45 and 40 fps (DM_SEAD_STEP=rate)

    private VersionExtras(String[] c) {
        resolution = c[1]; drs = !c[2].isEmpty(); scenes = c[3]; variants = c[4]; measured = !c[6].isEmpty(); env = c[8]; cheats = c[9]; options = c[11]; vegetation = !c[12].isEmpty(); hand60 = c[10].startsWith("hand "); main60 = c[10].contains("main "); fixed60 = c[10].contains("fixed "); fps60 = c[10].substring(Math.max(0, c[10].indexOf("DM_")));
        inHand = c[7].equals("hand"); touch = c[7].equals("touch"); sizes = c[7].indexOf('/') > 0 ? c[7] : ""; window = c[7].indexOf('x') > 0 ? c[7] : "";
        int bar = c[5].indexOf('|');
        gates = bar < 0 ? "" : c[5].substring(0, bar);
        aspects = c[5].substring(bar + 1);
    }

    /** The extras of a main build ID (its first 32 digits count), null for any other build */
    static VersionExtras of(String build) {
        if (build != null) for (String[] c : TABLE) if (build.startsWith(c[0])) return new VersionExtras(c);
        return null;
    }

    private static final Map<String, String[]> PACKS = new ConcurrentHashMap<>();

    /** The extras of the first of a game's packs that has some: pack.tsv names the main build it was made from */
    static VersionExtras ofPacks(File[] packs) {
        if (packs != null) for (File d : packs) {
            VersionExtras e = of(facts(d)[0]);
            if (e != null) return e;
        }
        return null;
    }

    /** Whether this version can start at 60 fps now: it needs no second main, or a pack of it holds that main (pack_android.py rewrite_fps60), made from the same file and by the same rewriter as the main it plays */
    boolean fps60Ready(File[] packs) {
        if (!main60) return !fps60.isEmpty();
        if (packs != null) for (File d : packs) try {
            File k = new File(d, "main.android.key"), k60 = new File(d, "fps60/main.android.key");
            if (k.isFile() && k60.isFile() && new File(d, "fps60/main.patched.bin").isFile()
                    && new String(Files.readAllBytes(k60.toPath()), StandardCharsets.UTF_8).startsWith(new String(Files.readAllBytes(k.toPath()), StandardCharsets.UTF_8).trim() + " variant=fps60 ")) return true;
        } catch (IOException e) { /* not readable now: the game's own rate */ }
        return false;
    }

    /** Whether the preparation found the game's code using DLSS (pack.tsv's dlss row, prepare/rewrite/dlss_use.py) */
    static boolean dlss(File[] packs) {
        if (packs != null) for (File d : packs) if (!facts(d)[1].isEmpty()) return true;
        return false;
    }

    /** What a pack.tsv says that a game's choices follow: its main build ID, its dlss row; empty: not there */
    private static String[] facts(File dir) {
        File f = new File(dir, "pack.tsv");
        return PACKS.computeIfAbsent(f + "\t" + f.lastModified() + '\t' + f.length(), k -> {
            String[] v = {"", ""};
            if (f.isFile()) try {
                List<String> rows = Files.readAllLines(f.toPath(), StandardCharsets.UTF_8);
                for (String r : rows) {
                    String[] c = r.split("\t");
                    if (c.length > 1 && c[0].equals("build") && c[1].startsWith("main=")) v[0] = c[1].substring(5).trim();
                    if (c.length > 1 && c[0].equals("dlss")) v[1] = c[1].trim();
                }
            } catch (IOException | java.io.UncheckedIOException e) { /* not readable now: the game's own choices only */ }
            return v;
        });
    }

    /** The cheat file of a pack (Cheats.packFile), or the one known for this build, put where a pack has it; null when there is none */
    public static File cheatFile(File packDir, String build16) {
        if (packDir == null || build16 == null) return null;
        File f = new File(new File(packDir, "cheats"), build16 + ".txt");
        if (f.isFile()) return f;
        for (String[] c : TABLE) if (!c[9].isEmpty() && c[0].regionMatches(true, 0, build16, 0, 16)) try {
            Files.createDirectories(f.getParentFile().toPath());
            File part = new File(f.getPath() + ".part");   // killed while writing, a cut file would stay for good
            Files.write(part.toPath(), c[9].getBytes(StandardCharsets.UTF_8));
            Files.move(part.toPath(), f.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            return f;
        } catch (IOException e) { return null; }
        return null;
    }
}
