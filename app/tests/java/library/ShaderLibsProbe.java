package dev.nxnative.android.library;

import dev.nxnative.android.base.Words;

import java.io.File;
import java.util.List;

/**
 * ShaderLibs on the JVM, driven by app/tests/test_shader_library.py (which writes the libraries with the tools' own header layout). Commands, one per run:
 * <pre>
 * failures &lt;failed.tsv&gt;                               → its groups, a line each (ShaderFailures)
 * header &lt;dmsh_vk.lib&gt;                                → "header version game inputs abi" (fields tab-separated; "null" when not a library)
 * playable &lt;pack&gt; &lt;title ID&gt; &lt;current&gt; &lt;abi&gt;            → "playable &lt;the v-V folder's name&gt;" or "playable none"
 * optional &lt;pack&gt; &lt;title ID&gt; &lt;current&gt; &lt;abi&gt; &lt;inputs&gt; [env]  → "optional &lt;the v-V folder's name&gt;" or "optional none" (ShaderLibs.optionalUpdate)
 * samplecand &lt;pack&gt; &lt;title ID&gt; &lt;current&gt; &lt;abi&gt; &lt;inputs&gt; [env]  → "samplecand &lt;v-V folder&gt;" or "samplecand none" (ShaderLibs.sampleCandidate); samplesize [env]; sampleresult &lt;pack&gt; &lt;current&gt;
 * layer &lt;title ID&gt; [env]                               → "layer true|false" (ShaderLibs.layerCovers)
 * ondemand &lt;pack&gt; &lt;title ID&gt; &lt;current&gt; &lt;abi&gt; [env]  → "ondemand true|false" (ShaderLibs.onDemand)
 * updating &lt;done&gt; &lt;total&gt; &lt;eta or -&gt; &lt;paused 0|1&gt;   → "updating &lt;the game card's state&gt;" (Locale.ROOT)
 * minutes &lt;n&gt;                                           → "minutes &lt;lo&gt; &lt;hi&gt; &lt;text&gt;"; job &lt;n&gt; → "job &lt;a whole Prepare's text&gt;"
 * selection &lt;profile dir&gt;                               → "selection &lt;keys, comma-separated&gt;" or "selection none" (no shader_seen.tsv)
 * absent &lt;profile dir&gt; &lt;split's shader_map.tsv&gt;         → "absent &lt;keys, comma-separated&gt;" or "absent none" (ShaderLibs.absentOptional)
 * versions &lt;profile dir&gt; &lt;split's shader_map.tsv&gt; &lt;dump version&gt; → "versions &lt;absent keys or none&gt; | &lt;other listed versions&gt; | &lt;their keys&gt; | &lt;the log line or none&gt;"
 * </pre>
 */
public final class ShaderLibsProbe {
    public static void main(String[] a) {
        switch (a[0]) {
            case "updating":
                System.out.println("updating " + ShaderLibs.updatingText(java.util.Locale.ROOT, Long.parseLong(a[1]), Long.parseLong(a[2]), a[3].equals("-") ? "" : a[3], a[4].equals("1")));
                break;
            case "header": {
                ShaderLibs.Header h = ShaderLibs.header(new File(a[1]));
                System.out.println(h == null ? "header null" : "header " + String.join("\t", h.vkChain, h.game, h.inputs, h.abi));
                break;
            }
            case "failures":
                System.out.println("failures " + String.join("\n", ShaderFailures.lines(new File(a[1]))));
                break;
            case "scan": {
                File f = ShaderLibs.playableScan(new File(a[1]), a[2], a[3], a[4], a[5], Integer.parseInt(a[6]));
                System.out.println("scan " + (f == null ? "none" : f.getParentFile().getName()));
                break;
            }
            case "playable": {
                File f = ShaderLibs.playable(new File(a[1]), a[2], a[3], a[4]);
                System.out.println("playable " + (f == null ? "none" : f.getParentFile().getName()));
                break;
            }
            case "optional": {
                File f = ShaderLibs.optionalUpdate(new File(a[1]), a[2], a[3], a[4], a[5], a.length > 6 ? a[6] : null);
                System.out.println("optional " + (f == null ? "none" : f.getParentFile().getName()));
                break;
            }
            case "samplecand": {   // samplecand <pack> <title ID> <current> <abi> <inputs> [env] → the older library a sampled keep may take over (ShaderLibs.sampleCandidate)
                File f = ShaderLibs.sampleCandidate(new File(a[1]), a[2], a[3], a[4], a[5], a.length > 6 ? a[6] : null);
                System.out.println("samplecand " + (f == null ? "none" : f.getParentFile().getName()));
                break;
            }
            case "samplesize": System.out.println("samplesize " + ShaderLibs.sampleSize(a.length > 1 ? a[1] : null)); break;
            case "samplefirst": System.out.println("samplefirst " + ShaderLibs.sampleFirst(a.length > 1 ? a[1] : null)); break;
            case "sampleresult": {
                String[] r = ShaderLibs.sampleResult(new File(a[1]), a[2]);
                System.out.println("sampleresult " + (r == null ? "none" : r[0] + " " + r[1]));
                break;
            }
            case "ondemand":
                System.out.println("ondemand " + ShaderLibs.onDemand(new File(a[1]), a[2], a[3], a[4], a.length > 5 ? a[5] : null));
                break;
            case "layer":
                System.out.println("layer " + ShaderLibs.layerCovers(a[1], a.length > 2 ? a[2] : null));
                break;
            case "job":
                System.out.println("job " + ShaderLibs.jobMinutesText(Integer.parseInt(a[1])));
                break;
            case "minutes": {
                int[] m = ShaderLibs.minutes(Integer.parseInt(a[1]));
                System.out.println("minutes " + m[0] + " " + m[1] + " " + ShaderLibs.minutesText(Integer.parseInt(a[1])));
                break;
            }
            case "selection": {
                List<String> k;
                try {
                    k = ShaderLibs.selection(new File(a[1]));
                } catch (java.io.IOException e) {
                    throw new RuntimeException(e);
                }
                System.out.println("selection " + (k == null ? "none" : String.join(",", k)));
                break;
            }
            case "absent": {
                List<String> k;
                try {
                    k = ShaderLibs.absentOptional(new File(a[1]), new File(a[2]));
                } catch (java.io.IOException e) {
                    throw new RuntimeException(e);
                }
                System.out.println("absent " + (k == null ? "none" : String.join(",", k)));
                break;
            }
            case "same": {
                try {
                    System.out.println("same " + ShaderLibs.sameMap(new File(a[1]), new File(a[2])));
                } catch (java.io.IOException e) {
                    throw new RuntimeException(e);
                }
                break;
            }
            case "versions": {   // a dump of one of the versions the profile's tables are the union of (ShaderLibs.absentOptional with a version)
                try {
                    File prof = new File(a[1]);
                    long v = Long.parseLong(a[3]);
                    List<String> absent = ShaderLibs.absentOptional(prof, new File(a[2]), v), others = ShaderLibs.otherVersions(prof, v);
                    java.util.Set<String> theirs = new java.util.TreeSet<>(ShaderLibs.otherVersionKeys(prof, v));
                    java.util.Set<String> hit = new java.util.TreeSet<>(theirs);
                    if (absent != null) hit.retainAll(absent); else hit.clear();
                    System.out.println("versions " + (absent == null ? "none" : String.join(",", absent)) + " | " + String.join(",", others) + " | " + String.join(",", theirs) + " | "
                            + (hit.isEmpty() ? "none" : ShaderLibs.otherVersionsLine(hit.size(), ShaderLibs.mapKeys(new File(prof, "shader_map.tsv")).size(), others, v)));
                } catch (java.io.IOException e) {
                    throw new RuntimeException(e);
                }
                break;
            }
            default:
                throw new IllegalArgumentException(a[0]);
        }
    }
}
