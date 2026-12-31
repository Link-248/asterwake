package dev.nxnative.android;

/** PadMap on the JVM (app/tests/test_android_padmap.py): the defaults, the spec read and written, the editor's swap. Prints "ok" or throws */
public final class PadMapJvmTest {
    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }

    public static void main(String[] args) {
        PadMap d = PadMap.defaults(0);
        check(d.target[PadMap.source("BUTTON_A")] == 1 && d.target[PadMap.source("BUTTON_B")] == 0, "by position: bottom is B, right is A");
        check(d.target[PadMap.source("BUTTON_X")] == 3 && d.target[PadMap.source("BUTTON_Y")] == 2, "left is Y, top is X");
        check(!d.edited() && d.spec().isEmpty(), "the default is no map");
        PadMap l = PadMap.defaults(2);
        check(l.target[0] == 0 && l.target[1] == 1 && l.target[2] == 3, "labelled 2: A / B by label, X / Y by position");
        check(PadMap.thorByLabel("AYN Thor", 0x2020, 0x0111), "built-in Thor pad uses labels");
        check(!PadMap.thorByLabel("AYN Thor", 0x045e, 0x0b13)
                && !PadMap.thorByLabel("AYN Thor", 0x2020, 0x0112)
                && !PadMap.thorByLabel("AYN Odin", 0x2020, 0x0111), "other inputs keep their defaults");
        PadMap thor = PadMap.defaults(1);
        for (int i = 0; i < 4; i++) check(thor.target[i] == i, "built-in Thor maps " + PadMap.SOURCES[i] + " by label");
        for (int i = 4; i < PadMap.SOURCES.length; i++) check(thor.target[i] == d.target[i], "same default for " + PadMap.SOURCES[i]);
        PadMap thorCustom = PadMap.parse("BUTTON_A=ZL,BUTTON_X=NONE", 1);
        check(thorCustom.target[0] == 8 && thorCustom.target[1] == 1 && thorCustom.target[2] == PadMap.NONE && thorCustom.target[3] == 3,
                "custom bindings win and unassigned inputs keep the Thor defaults");
        for (int i = 0; i < PadMap.KEYCODES.length; i++) check(PadMap.sourceOfKey(PadMap.KEYCODES[i]) == i, "keycode of " + PadMap.SOURCES[i]);
        check(PadMap.sourceOfKey(4) == -1 && PadMap.sourceOfKey(110) == -1, "Back and Home are not sources");

        PadMap m = PadMap.parse("BUTTON_A=A, BUTTON_B=B,BUTTON_Q=X,BUTTON_C=NONE,BUTTON_X=FOO", 0);
        check(m.target[0] == 0 && m.target[1] == 1 && m.set[0] && m.set[1], "entries read");
        check(!m.set[2] && m.target[2] == 3, "an unreadable entry is left out");
        check(m.spec().equals("BUTTON_A=A,BUTTON_B=B,BUTTON_C=NONE"), "spec: " + m.spec());
        check(PadMap.parse(m.spec(), 0).spec().equals(m.spec()), "round trip");

        PadMap e = PadMap.defaults(0);
        e.assign(PadMap.source("BUTTON_A"), 0);   // bottom presses A: the right button, A before, takes B
        check(e.target[0] == 0 && e.target[1] == 1, "swap: " + e.spec());
        for (int sw = 0; sw < 16; sw++) { int n = 0; for (int t : e.target) if (t == sw) n++; check(n == 1, "every Switch button on one button: " + sw); }
        check(e.spec().split(",").length == PadMap.STANDARD, "an edited map names all sixteen standard sources: " + e.spec());
        e.assign(PadMap.source("BUTTON_C"), 8);   // C presses ZL: L2 gives it up and takes C's NONE
        check(e.target[PadMap.source("BUTTON_L2")] == PadMap.NONE && e.spec().contains("BUTTON_C=ZL") && e.spec().contains("BUTTON_L2=NONE"), "C takes ZL: " + e.spec());
        e.assign(PadMap.source("BUTTON_L2"), 8);   // and back: C gives it up, unlisted again
        check(e.target[PadMap.source("BUTTON_L2")] == 8 && !e.set[16] && !e.spec().contains("BUTTON_C"), "C unlisted: " + e.spec());
        check(e.pressedBy(0).equals("A") && e.pressedBy(9).equals("R2"), "pressedBy: " + e.pressedBy(0) + " " + e.pressedBy(9));

        check(PadMap.summary("", 0).equals("Default"), "summary default");
        check(PadMap.summary("BUTTON_A=A,BUTTON_B=B", 0).equals("Custom (2 buttons moved)"), "summary by position");
        check(PadMap.summary("BUTTON_A=A,BUTTON_B=B", 1).equals("Custom (as the default)"), "summary by label");
        check(PadMap.summary("BUTTON_A=B", 0).equals("Custom (as the default)"), "summary unchanged");
        check(PadMap.gameLabel(false, "", 0).equals("As in Settings: no buttons moved")
                && PadMap.gameLabel(false, "BUTTON_A=A,BUTTON_B=B", 0).equals("As in Settings: Custom (2 buttons moved)")
                && PadMap.gameLabel(true, "", 0).equals("Default"), "a game's row names where its mapping comes from, never Default · Default");
        System.out.println("ok");
    }
}
