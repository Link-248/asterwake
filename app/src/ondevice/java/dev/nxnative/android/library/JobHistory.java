package dev.nxnative.android.library;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/** The last changes of a preparation, for a report: how long each step took, what paused it, and which line of the app sent a finished step back to its start */
final class JobHistory {
    private JobHistory() {}

    private static final int KEPT = 40;

    static void add(JSONObject job, String change) throws JSONException {
        JSONArray old = job.optJSONArray("history"), next = new JSONArray();
        String line = new SimpleDateFormat("MM-dd HH:mm:ss", Locale.ROOT).format(new Date()) + " " + change + " " + caller();
        if (old != null) for (int i = Math.max(0, old.length() + 1 - KEPT); i < old.length(); i++) next.put(old.get(i));
        job.put("history", next.put(line));
    }

    static String lines(JSONObject job) {
        StringBuilder out = new StringBuilder();
        JSONArray history = job.optJSONArray("history");
        if (history != null) for (int i = 0; i < history.length(); i++) out.append("\nhistory ").append(history.optString(i));
        return out.toString();
    }

    private static String caller() {
        for (StackTraceElement e : new Throwable().getStackTrace()) {
            String name = e.getClassName().substring(e.getClassName().lastIndexOf('.') + 1);
            if (!name.equals("JobHistory") && !name.equals("Job")) return name + ":" + e.getLineNumber();
        }
        return "Job";
    }
}
