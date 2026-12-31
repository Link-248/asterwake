package dev.nxnative.android.settings;

/** The choices of the "Building shaders" label (Prefs.layerLabel, LayerStatus.label) */
public final class LayerLabel {
    private LayerLabel() {}

    /** The label's three choices (Prefs.layerLabel): hidden, the count alone, the full words */
    public static final int LABEL_OFF = 0, LABEL_NUMBER = 1, LABEL_FULL = 2;
}
