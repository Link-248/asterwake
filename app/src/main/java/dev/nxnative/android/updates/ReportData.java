package dev.nxnative.android.updates;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Base64;
import java.util.List;

/** A reviewed, sanitized snapshot. Sending it never reopens a log or image URI. */
public final class ReportData {
    static final int MAX_PICTURE = 192 * 1024, MAX_NOTE = 1200;
    private static final String ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    private static final SecureRandom RANDOM = new SecureRandom();
    public final String id, title, game, what, log, digest, end, model, chip, android, driver, app;
    final int ram;
    final long played;
    final boolean auto;
    private final ReportLog filter;

    ReportData(ReportLog filter, String title, String bundledGame, String what, String sanitized, String summary, String end,
               String model, String chip, String android, String driver, int ram, long played, String app, boolean auto) {
        this.filter = filter;
        this.id = newId();
        this.title = title;
        // Only the APK's own game name (or a validated title ID) and fixed game verdicts are trusted.
        // A player's name or card alias can coincide with either, including the word "crash".
        this.game = ReportLog.limit(bundledGame, 128);
        this.what = what;
        this.log = sanitized;
        this.digest = ReportLog.limit(filter.clean(summary), 4096);
        this.end = "game".equals(what) ? end : filter.field(end, 128);
        this.model = filter.field(model, 128);
        this.chip = filter.field(chip, 128);
        this.android = filter.field(android, 64);
        this.driver = filter.field(driver, 256);
        this.ram = ram;
        this.played = played;
        this.app = app;
        this.auto = auto;
    }

    private static String newId() {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < 8; i++) {
            if (i == 4) s.append('-');
            s.append(ALPHABET.charAt(RANDOM.nextInt(ALPHABET.length())));
        }
        return s.toString();
    }

    String note(String raw) { return ReportLog.limit(filter.clean(raw), MAX_NOTE); }

    public byte[] encode(String rawNote, List<byte[]> pictures) throws IOException, JSONException {
        String note = note(rawNote);
        if (log.isEmpty() || pictures.size() > 2 || auto && (!pictures.isEmpty() || !note.isEmpty()
                || !"crash".equals(end) || !"game".equals(what))) throw new IOException();
        Base64.Encoder encoder = Base64.getEncoder();
        JSONObject data = new JSONObject().put("v", 1).put("id", id).put("app", app)
                .put("title", title).put("game", game).put("what", what)
                .put("log", encoder.encodeToString(ReportLog.gzip(log))).put("gz", true)
                .put("digest", digest).put("model", model).put("chip", chip).put("ram", ram)
                .put("android", android).put("driver", driver).put("played", played)
                .put("end", end).put("note", note).put("auto", auto);
        if (!pictures.isEmpty()) {
            JSONArray images = new JSONArray();
            for (byte[] jpeg : pictures) {
                if (jpeg.length > MAX_PICTURE) throw new IOException();
                images.put(encoder.encodeToString(jpeg));
            }
            data.put("pictures", images);
        }
        // Android JSON escapes slashes. Keep Base64 length predictable even for a noisy image.
        byte[] out = data.toString().replace("\\/", "/").getBytes(StandardCharsets.UTF_8);
        if (out.length > 800 * 1024) throw new IOException();
        return out;
    }
}
