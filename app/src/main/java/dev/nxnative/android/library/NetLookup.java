package dev.nxnative.android.library;

import dev.nxnative.android.formats.Nacp;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.function.Function;
import java.util.function.LongSupplier;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * A game's picture and name from the internet by title ID, for a game whose own files have none: where they come from, and when they are asked for again.
 * {@link #PICTURES} are asked one after the other until one has a usable picture, {@link #KNOWN} first; {@link #NAME} is the only source of names. All take a title ID
 * and need no account or key, so a picture is never guessed from a name. No usage terms were found for them (docs/reference/packing.md). A request is a plain https GET
 * with the title ID in the path and a fixed User-Agent (not Android's default, which names the phone's model and Android version), no cookies, nothing else about the
 * player. What was found is kept by the caller (NetIcons) or here (a name, as &lt;title ID&gt;.name), so it is asked for once. What was not found is looked for again
 * whenever Home or the game's page asks, at most every five minutes (PAUSE), so that no source gets a flood of requests; a title a source hangs on waits an hour there.
 * Has no Android classes: NetLookupJvmTest runs it.
 */
final class NetLookup {
    static final List<String> PICTURES = List.of("https://tinfoil.media/ti/%s/512/512/", "https://api.nlib.cc/nx/%s/icon/512/512");
    static final String NAME = "https://api.nlib.cc/nx/%s?fields=name";
    /** Pictures by title ID that no source above has (IGDB's cover art, as in 1.3.4) */
    static final Map<String, String> KNOWN = Map.of(
            "0400486024DEC000", "https://images.igdb.com/igdb/image/upload/t_cover_big_2x/cocv5r.jpg");   // The Legend of Zelda: Ocarina of Time (Switch 2)

    static final long PAUSE = 300_000L, HOUR = 3_600_000L;
    private static final int MAX_PICTURE = 2 << 20, MAX_NAME_ANSWER = 64 << 10, MAX_NAME = 200;

    private final File dir;
    private final List<String> pictures;
    private final Map<String, String> known;
    private final String name;
    private final LongSupplier clock;
    private final int timeout;
    private final Map<String, Long> again = new ConcurrentHashMap<>();     // a source, or an address of it → when it may be asked again
    private final Map<String, Long> missing = new ConcurrentHashMap<>();   // a title without a picture → when looking again makes sense

    NetLookup(File dir) { this(dir, PICTURES, KNOWN, NAME, System::currentTimeMillis, 8000); }

    NetLookup(File dir, List<String> pictures, Map<String, String> known, String name, LongSupplier clock, int timeout) {
        this.dir = dir;
        this.pictures = pictures;
        this.known = known;
        this.name = name;
        this.clock = clock;
        this.timeout = timeout;
    }

    static boolean isTitleId(String id) { return id != null && id.matches("[0-9A-F]{16}"); }

    /** The first source's JPEG or PNG that decode takes (it answers null for one that is no good); null when there is none to be had now. Blocks */
    <T> T picture(String id, Function<byte[], T> decode) {
        if (!isTitleId(id)) return null;
        List<String> sources = new ArrayList<>(pictures);
        if (known.containsKey(id)) sources.add(0, known.get(id));
        for (String source : sources) {
            byte[] b = ask(source, id, MAX_PICTURE);
            T t = b != null && Nacp.isImage(b, 0, b.length) ? decode.apply(b) : null;
            if (t != null) return t;
        }
        missing.putIfAbsent(id, clock.getAsLong() + PAUSE);
        return null;
    }

    /** Whether a picture was missing and may be looked for again by now; says so once. Never blocks */
    boolean due() {
        long now = clock.getAsLong();
        return missing.values().removeIf(t -> t <= now);
    }

    /** The kept name, else (online) the source's, which is then kept; null when there is none to be had now. Blocks */
    String name(String id, boolean online) {
        if (!isTitleId(id)) return null;
        File kept = new File(dir, id + ".name");
        try {
            if (kept.isFile()) return new String(Files.readAllBytes(kept.toPath()), StandardCharsets.UTF_8);
        } catch (IOException e) { /* asked for again */ }
        byte[] b = online ? ask(name, id, MAX_NAME_ANSWER) : null;
        if (b == null) return null;
        String n = parseName(new String(b, StandardCharsets.UTF_8), id);
        if (n != null) keep(kept, n.getBytes(StandardCharsets.UTF_8));
        return n;
    }

    private static final Pattern FIELD = Pattern.compile("\"(id|name)\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*+)\"");

    /** The name in {"id": "…", "name": "…"}, on one line; null when the answer is of another title or has no usable name */
    static String parseName(String json, String id) {
        String of = null, name = null;
        for (Matcher m = FIELD.matcher(json); m.find(); ) {
            if (m.group(1).equals("id")) of = m.group(2);
            else name = m.group(2);
        }
        if (name == null || !id.equalsIgnoreCase(of)) return null;
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c != '\\') { s.append(c); continue; }
            c = name.charAt(++i);
            if (c != 'u') { s.append(c == 'n' || c == 't' || c == 'r' || c == 'b' || c == 'f' ? ' ' : c); continue; }
            if (i + 5 > name.length() || !name.substring(i + 1, i + 5).matches("[0-9A-Fa-f]{4}")) return null;
            s.append((char) Integer.parseInt(name.substring(i + 1, i + 5), 16));
            i += 4;
        }
        String line = GameNames.line(s.toString());
        return line.isEmpty() || line.length() > MAX_NAME || line.equalsIgnoreCase(id) ? null : line;
    }

    /** The source's answer about a title, null when it has none, when it was asked too recently, or when it cannot be reached (the phone is offline) */
    private byte[] ask(String source, String id, int max) {
        if (!isTitleId(id)) return null;
        String address = String.format(source, id);
        long now = clock.getAsLong();
        if (again.getOrDefault(address, 0L) > now || again.getOrDefault(source, 0L) > now) return null;
        again.put(address, now + PAUSE);
        try {
            HttpURLConnection c = (HttpURLConnection) new URL(address).openConnection();
            try {
                c.setRequestProperty("User-Agent", "Asterwake");
                c.setUseCaches(false);
                c.setConnectTimeout(timeout);
                c.setReadTimeout(timeout);
                c.setInstanceFollowRedirects(false);
                int code = c.getResponseCode();
                if (code == 429 || code == 503) again.put(source, now + PAUSE);   // too many requests, or down for now: no other title either
                return code == 200 ? read(c, max) : null;
            } finally { c.disconnect(); }
        } catch (SocketTimeoutException e) {
            again.put(source, now + PAUSE);
            again.put(address, now + HOUR);
        } catch (IOException | RuntimeException e) {   // offline or the host is down: the card stays as it is
            again.put(source, now + PAUSE);
        }
        return null;
    }

    /** The answer's bytes; null when there are more than max */
    private static byte[] read(HttpURLConnection c, int max) throws IOException {
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream(1 << 14);
            byte[] buf = new byte[1 << 14];
            for (int k; (k = in.read(buf)) > 0; ) {
                if (out.size() + k > max) return null;
                out.write(buf, 0, k);
            }
            return out.toByteArray();
        }
    }

    /** Written whole or not at all; what cannot be kept is asked for again */
    private void keep(File f, byte[] b) {
        File tmp = new File(dir, f.getName() + ".tmp");
        try {
            Files.createDirectories(dir.toPath());
            Files.write(tmp.toPath(), b);
            Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            tmp.delete();
        }
    }
}
