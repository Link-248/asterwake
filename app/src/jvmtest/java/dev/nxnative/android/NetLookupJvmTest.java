package dev.nxnative.android;

import com.sun.net.httpserver.HttpServer;

import java.io.File;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.Executors;

/** A missing picture and name from the internet (NetLookup) against a server on this computer; prints "ok &lt;n&gt;". Run by app/tests/test_android_netlookup.py */
public final class NetLookupJvmTest {
    private static final String ID = "0100000000AB0000", OTHER = "0400000000CD0000", KNOWN = "0400000000EF0000";
    private static int n;
    private static long now = 1_800_000_000_000L;
    private static volatile int code = 200;
    private static volatile byte[] answer = {};
    private static volatile byte[] second;   // the second picture source's, when it has one of its own
    private static volatile long delay;
    private static final List<String> asked = new ArrayList<>();

    private static void eq(Object want, Object got, String what) {
        n++;
        if (!Objects.equals(want, got)) { System.out.println("FAIL " + what + ": want " + want + ", got " + got); System.exit(1); }
    }

    private static void answer(int c, byte[] b) { code = c; answer = b; }
    private static void answer(int c, String s) { answer(c, s.getBytes(StandardCharsets.UTF_8)); }

    public static void main(String[] a) throws Exception {
        HttpServer s = HttpServer.create(new InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0);
        s.setExecutor(Executors.newCachedThreadPool(r -> { Thread t = new Thread(r); t.setDaemon(true); return t; }));
        s.createContext("/", x -> {
            synchronized (asked) { asked.add(x.getRequestURI() + " " + x.getRequestHeaders().getFirst("User-Agent") + " " + x.getRequestHeaders().containsKey("Cookie")); }
            try { Thread.sleep(delay); } catch (InterruptedException e) { return; }
            if (code == 302) x.getResponseHeaders().set("Location", "/elsewhere");
            boolean own = second != null && x.getRequestURI().getPath().startsWith("/two/");
            byte[] b = own ? second : answer;
            x.sendResponseHeaders(own ? 200 : code, b.length == 0 ? -1 : b.length);
            x.getResponseBody().write(b);
            x.close();
        });
        s.start();
        File dir = new File(a[0], "net-icons");
        String base = "http://127.0.0.1:" + s.getAddress().getPort();
        NetLookup l = make(dir, base);

        // A name: asked for once, with the title ID alone, and kept
        answer(200, "{\"id\":\"" + ID + "\",\"name\":\"A \\u00e9 \\\"B\\\"\\nC\"}");
        eq(null, l.name(ID, false), "switched off: nothing");
        eq(0, asked.size(), "switched off: no request");
        eq("A é \"B\" C", l.name(ID, true), "name");
        eq(List.of("/name/" + ID + " Asterwake false"), asked, "the title ID is all that is sent");
        eq("A é \"B\" C", make(dir, base).name(ID, true), "kept across a restart");
        eq("A é \"B\" C", l.name(ID, false), "kept with the switch off");
        eq(1, asked.size(), "one request for a name");
        eq(null, l.name("../../x", true), "not a title ID");

        // A name the source does not have now is asked for again after five minutes, never after days
        for (int c : new int[] {404, 500, 302}) {
            reset(dir);
            answer(c, "{}");
            eq(null, l.name(OTHER, true), "no name: " + c);
            now += NetLookup.PAUSE - 1000;
            eq(null, l.name(OTHER, true), "not before its time: " + c);
            eq(1, asked.size(), "one request in five minutes: " + c);
            now += 1001;
            answer(200, "{\"name\":\"Found\",\"id\":\"" + OTHER + "\"}");
            eq("Found", l.name(OTHER, true), "found later: " + c);
        }
        // An answer that is not this game's name
        for (String bad : new String[] {"", "<html>", "{\"id\":\"" + ID + "\",\"name\":\"Other game\"}", "{\"id\":\"" + OTHER + "\",\"name\":\"  \"}",
                "{\"id\":\"" + OTHER + "\",\"name\":\"" + OTHER + "\"}", "{\"id\":\"" + OTHER + "\",\"name\":\"" + "x".repeat(201) + "\"}",
                "{\"id\":\"" + OTHER + "\",\"name\":\"\\u12\"}", "{\"id\":\"" + OTHER + "\",\"name\":\"" + "x".repeat(70_000) + "\"}"}) {
            reset(dir);
            answer(200, bad);
            eq(null, l.name(OTHER, true), "bad name");
            eq(1, asked.size(), "a bad name was an answer");
            eq(false, new File(dir, OTHER + ".name").exists(), "a bad name is not kept");
        }

        // Pictures: the sources one after the other, until one has a usable one
        byte[] jpeg = new byte[64];
        jpeg[0] = (byte) 0xff; jpeg[1] = (byte) 0xd8;
        reset(dir);
        answer(200, jpeg);
        eq(true, Arrays.equals(jpeg, pic(l, ID)), "picture");
        eq(List.of("/pic/" + ID + " Asterwake false"), asked, "the first source has it: no other is asked");
        for (String first : new String[] {"404", "500", "429", "html", "huge", "refused"}) {
            reset(dir);
            second = jpeg;
            answer(first.matches("\\d+") ? Integer.parseInt(first) : 200, first.equals("html") ? "<html>not a picture</html>".getBytes(StandardCharsets.UTF_8)
                    : first.equals("huge") ? Arrays.copyOf(jpeg, (2 << 20) + 1) : first.equals("refused") ? Arrays.copyOf(jpeg, 65) : new byte[0]);
            eq(true, Arrays.equals(jpeg, l.picture(ID, x -> x.length == 65 ? null : x)), "the second source has it: " + first);
            eq(2, asked.size(), "each is asked once: " + first);
            second = null;
        }
        // A title with a known picture: that one first
        reset(dir);
        answer(200, jpeg);
        eq(true, pic(l, KNOWN) != null, "known");
        eq(List.of("/known.jpg Asterwake false"), asked, "the known address");

        // None has it: looked for again after five minutes, also after a restart, and due says when, once
        reset(dir);
        answer(500, "");
        eq(null, pic(l, OTHER), "none");
        eq(false, l.due(), "not yet");
        now += NetLookup.PAUSE - 1000;
        eq(null, pic(l, OTHER), "still none");
        eq(2, asked.size(), "one request of each source in five minutes");
        now += 1001;
        eq(true, l.due(), "due");
        eq(false, l.due(), "said once");
        answer(200, jpeg);
        eq(true, pic(l, OTHER) != null, "found later");
        eq(false, l.due(), "nothing is missing");

        // Too many requests: that source rests, for every title; the other goes on
        reset(dir);
        second = jpeg;
        answer(429, "");
        eq(true, pic(l, ID) != null, "429, then the other source");
        answer(200, jpeg);
        eq(true, pic(l, OTHER) != null, "from the other source");
        eq("/two/" + OTHER + " Asterwake false", asked.get(2), "the first rests");
        second = null;

        // A source that hangs on a title: that title waits an hour there, the source five minutes
        reset(dir);
        delay = 1500;
        eq(null, pic(l, ID), "timeout");
        delay = 0;
        now += NetLookup.PAUSE + 1000;
        eq(null, pic(l, ID), "the title still waits");
        eq(true, pic(l, OTHER) != null, "another title does not");
        now += NetLookup.HOUR;
        eq(true, pic(l, ID) != null, "an hour later");

        eq(false, NetLookup.PICTURES.isEmpty(), "sources");
        for (String p : NetLookup.PICTURES) eq(true, p.startsWith("https://") && p.contains("%s"), "by title ID over https: " + p);
        for (String k : NetLookup.KNOWN.keySet()) eq(true, NetLookup.isTitleId(k), "a title ID: " + k);

        // Offline: no record, asked again once the phone is back
        reset(dir);
        s.stop(0);
        long t = System.nanoTime();
        for (int i = 0; i < 100; i++) eq(null, l.name(ID, true), "offline");
        eq(true, System.nanoTime() - t < 1_000_000_000L, "offline costs no time");
        eq(null, pic(l, ID), "offline: no picture");
        now += NetLookup.PAUSE + 1000;
        eq(true, l.due(), "looked for again when the phone may be back");
        System.out.println("ok " + n);
        System.exit(0);
    }

    private static NetLookup make(File dir, String base) { return new NetLookup(dir, List.of(base + "/pic/%s", base + "/two/%s"), Map.of(KNOWN, base + "/known.jpg"), base + "/name/%s", () -> now, 500); }

    private static byte[] pic(NetLookup l, String id) { return l.picture(id, x -> x); }

    private static void reset(File dir) throws Exception {
        File[] l = dir.listFiles();
        if (l != null) for (File f : l) Files.delete(f.toPath());
        synchronized (asked) { asked.clear(); }
        now += 2 * NetLookup.HOUR;   // no wait of an earlier part is left
    }
}
