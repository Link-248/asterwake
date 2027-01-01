package dev.nxnative.android.play;

import static dev.nxnative.android.play.SkipNotice.*;

public class SkipNoticeTest {
    public static void main(String[] args) {
        String mesh = "mesh draws without VK_EXT_mesh_shader 900";
        String missing = "shaders missing from the pack 488394";
        String refused = "shaders refused 12";
        String unmade = "22 shaders that could not be made 400, pipelines not made 9";
        String memory = "guest memory the GPU cannot see 4";
        for (String bad : new String[]{null, "", "0 x", "abc", "101 x", "-3 x"}) assert percent(bad) == 0 && !reportable(bad);
        assert percent("7") == 7 && causes("7").isEmpty();
        assert percent(unmade) == 22 && causes(unmade).equals(unmade.substring(3));
        assert noMesh("30 " + mesh + ", " + refused);
        assert textFor("30 " + mesh).startsWith("This GPU has no mesh shading, so some models are missing");
        assert !noMesh("9 pipelines not made 50, " + mesh);
        assert !missingShaders("20 " + refused + ", " + missing);
        assert textFor("99 " + missing + ", " + refused).equals("Part of the picture is not drawn: this game's pack lacks shaders the game uses "
                + "(99 % of draws skipped). Another GPU driver will not change this. Prepare the game again from a complete dump: its page › Prepare again.");
        assert textFor(unmade).startsWith("Part of the picture is not drawn: this app can't convert") && textFor(unmade).contains("22 %");
        assert textFor("9 " + refused).equals("Part of the picture is not drawn (9 % of draws skipped).");
        assert reportable(unmade) && reportable("3 " + refused + ", " + memory) && reportable("9 pipelines not made 50");
        assert !reportable("30 " + mesh) && !reportable("99 " + missing) && !reportable("99 " + memory);

        String line = "DM_VK_DRIVER=/drivers/custom";
        assert driverName(null, null).equals("System") && driverName("DM_VK_DRIVER=system", null).equals("System");
        assert driverName(line, d -> d.equals("/drivers/custom") ? "Installed" : null).equals("Installed");
        assert driverName(line, d -> null).equals("custom");
    }
}
