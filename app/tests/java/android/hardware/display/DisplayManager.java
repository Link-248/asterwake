package android.hardware.display;

import android.view.Display;

public class DisplayManager {
    public final Display top = new Display(0, "Main"), bottom = new Display(1, "Screen-2");
    public Display getDisplay(int id) { return id == 0 ? top : bottom; }
    public Display[] getDisplays(String category) { return new Display[]{bottom}; }
}
