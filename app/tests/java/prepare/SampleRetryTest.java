package dev.nxnative.android.prepare;

import dev.nxnative.android.BuildConfig;
import dev.nxnative.android.library.*;
import dev.nxnative.android.settings.Prefs;
import java.io.File;
import static dev.nxnative.android.library.GameListProbe.*;

public class SampleRetryTest {
    public static void main(String[] args) throws Exception {
        String title = "0400000000AA0000";
        BuildConfig.NX_PROFILES = title + "\tTest\t3\t123456abcdef\t0";
        Screen screen = new Screen();
        Prefs.gameEnv(screen, title, "DM_SHADER_SAMPLE=50");
        File pack = new File("pack"), other = new File("other");
        File dump = dump(new File("dump"), 2);
        for (File f : new File[]{pack, other}) {
            write(new File(f, "shaders/v-abcdef000000/dmsh_vk.lib"), library(title, 3, "abcdef000000", BuildConfig.NX_DMSH_VK_ABI));
            assert Ondevice.sampledKeep(screen, dump, f, title);
            Ondevice.sampleSkip(screen, f);
            assert Ondevice.sampleSkipHolds(f) && !Ondevice.sampledKeep(screen, dump, f, title);
        }
        Ondevice.sampleAgain(screen, new File("gone"), pack, title);
        assert Ondevice.sampleSkipHolds(pack) && !Ondevice.sampleAny();
        Ondevice.sampleAgain(screen, dump, pack, title);
        assert !Ondevice.sampleSkipHolds(pack) && Ondevice.sampling(pack);
        String before = Ondevice.sampleSignature();
        Ondevice.sampleAgain(screen, dump, pack, title);
        assert before.equals(Ondevice.sampleSignature()) && Ondevice.sampleSkipHolds(other);
    }
}
