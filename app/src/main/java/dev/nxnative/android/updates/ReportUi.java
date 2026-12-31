package dev.nxnative.android.updates;

import dev.nxnative.android.R;
import dev.nxnative.android.ReportService;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.DumpCheck;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.library.Job;
import dev.nxnative.android.ui.PadFocus;
import dev.nxnative.android.ui.Ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.text.InputFilter;
import android.text.InputType;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import org.json.JSONException;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** One review per manual submission. The picker never grants the uploader access to a URI. */
public final class ReportUi {
    public static final int PICK = 207;
    private final Activity a;
    private Draft picker;
    private AlertDialog busy;

    public ReportUi(Activity a) { this.a = a; }
    public static ReportUi of(HomeScreen a) { return a.part(ReportUi.class, () -> new ReportUi(a)); }

    private boolean alive() { return !a.isFinishing() && !a.isDestroyed(); }

    private void message(String text) {
        new PadFocus.Builder(a).setMessage(text).setPositiveButton(android.R.string.ok, null).show();
    }

    private LinearLayout box() {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        return box;
    }

    private Button button(LinearLayout box, int text, Ui.Kind kind, Runnable click) {
        Button b = Ui.add(box, Ui.button(a, Tx.s(text), kind, v -> click.run()), 8);
        b.setSingleLine(false);
        b.setEllipsize(null);
        return b;
    }

    /** job: the preparation Home shows, null for none */
    public void help(Job job) {
        LinearLayout box = box();
        ReportQueue q = ReportService.queue(a);
        Ui.add(box, Ui.body(a, Tx.s(R.string.report_privacy)), 8);
        AlertDialog dialog = Ui.sheet(a, Tx.s(R.string.report_problem), box)
                .setNegativeButton(Tx.s(R.string.common_close), null).create();
        List<String> ids = new ArrayList<>();
        for (File entry : q.pending()) ids.add(ReportQueue.id(entry));
        if (!ids.isEmpty()) {
            Ui.add(box, Ui.small(a, Tx.s(R.string.report_pending, String.join(", ", ids))), 12).setTextIsSelectable(true);
        }
        for (boolean sent : new boolean[]{true, false}) {
            String id = q.last(sent);
            if (!id.isEmpty()) Ui.add(box, Ui.small(a, Tx.s(sent ? R.string.report_sent : R.string.report_failed, id)), 8)
                    .setTextIsSelectable(true);
        }
        button(box, R.string.report_game, Ui.Kind.TONAL, () -> { dialog.dismiss(); newest(null); });
        if (job != null) button(box, R.string.common_prepare, Ui.Kind.TONAL, () -> { dialog.dismiss(); prepare(job); });
        CheckBox automatic = Ui.add(box, new CheckBox(a), 12);
        automatic.setText(Tx.s(R.string.report_auto));
        automatic.setChecked(q.optedIn(System.currentTimeMillis()));
        automatic.setOnClickListener(v -> {
            try { q.optIn(automatic.isChecked()); }
            catch (IOException e) {
                automatic.setChecked(q.optedIn(System.currentTimeMillis()));
                message(Tx.s(R.string.report_error));
            }
            dialog.dismiss();
            help(job);
        });
        if (!ids.isEmpty()) {
            button(box, R.string.report_clear, Ui.Kind.QUIET, () -> Ui.confirmDanger(a, Tx.s(R.string.report_clear),
                    Tx.s(R.string.report_confirm), Tx.s(R.string.common_remove), () -> {
                        try { q.clear(); }
                        catch (IOException e) { message(Tx.s(R.string.report_error)); }
                        dialog.dismiss();
                        help(job);
                    }));
        }
        dialog.show();
        ReportService.resume(a);
    }

    public void newest(String title) {
        load(() -> Reports.newest(a, title), title == null ? R.string.home_no_log_yet : R.string.home_no_log_of_this_game);
    }

    public void current(String title, String failure) {
        load(() -> Reports.current(a, title, failure), R.string.report_error);
    }

    /** From the running game: with the picture it shows now, which the player sees and can remove */
    public void inGame(String title, SurfaceView screen) {
        int w = screen.getWidth(), h = screen.getHeight();
        if (w < 1 || h < 1 || !screen.getHolder().getSurface().isValid()) { current(title, null); return; }
        double scale = Math.min(1, 1280.0 / Math.max(w, h));
        Bitmap picture = Bitmap.createBitmap(Math.max(1, (int) (w * scale)), Math.max(1, (int) (h * scale)), Bitmap.Config.ARGB_8888);
        try {
            PixelCopy.request(screen, picture, result -> {
                shown = result == PixelCopy.SUCCESS ? picture : null;
                current(title, null);
            }, new Handler(Looper.getMainLooper()));
        } catch (IllegalArgumentException e) { current(title, null); }   // the surface went meanwhile
    }
    private Bitmap shown;   // the game's picture for the next draft

    public void prepare(Job job) {
        if (job == null) return;
        // The live card can advance to a different job while the user reviews the snapshot.
        Job snapshot = Job.of(job.file, job.json());
        if (snapshot != null) load(() -> Reports.prepare(a, snapshot), R.string.report_error);
    }

    public AlertDialog.Builder beforeJob(DumpCheck.Result result, String title, String phase, String message, String detail) {
        Button action = null;
        if (Reports.enabled()) {
            action = Ui.button(a, Tx.s(R.string.report_problem), Ui.Kind.SOFT,
                    v -> load(() -> Reports.beforeJob(a, result, phase, message, detail), R.string.report_error));
            action.setSingleLine(false);
            action.setEllipsize(null);
        }
        return Ui.explain(a, title, message, detail, action);
    }

    void crash(AlertDialog.Builder b, LinearLayout actions, File log, Map<String, String> record, ExitWatch.End end) {
        if (!Reports.enabled() || !Reports.validTitle(record.get("title"))) return;
        if (actions == null) {
            actions = box();
            int pad = Ui.dp(a, 20);
            actions.setPadding(pad, 0, pad, 0);
            b.setView(actions);
        }
        button(actions, R.string.report_problem, Ui.Kind.SOFT, () -> exitPrompt(log, record, end));
    }

    public void exitPrompt(File log, Map<String, String> record, ExitWatch.End end) {
        load(() -> Reports.game(a, log, record, end, ReportEvidence.Source.EXIT_PROMPT), R.string.report_error);
    }

    private interface Source { ReportData read() throws IOException; }

    private void load(Source source, int error) {
        Bitmap screen = shown;
        shown = null;
        if (!Reports.enabled() || busy != null) return;
        AlertDialog loading = Ui.sheet(a, Tx.s(R.string.report_preparing), new ProgressBar(a))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        busy = loading;
        Thread worker = new Thread(() -> {
            ReportData data;
            try { data = source.read(); }
            catch (IOException | RuntimeException e) { data = null; }
            ReportData result = data;
            ReportPicture picture = null;
            try { if (screen != null) picture = ReportPicture.of(screen, new ByteArrayOutputStream()); }
            catch (IOException | RuntimeException e) { /* the report goes without it */ }
            ReportPicture now = picture;
            a.runOnUiThread(() -> {
                if (!alive() || !loading.isShowing()) return;
                loading.dismiss();
                if (result == null) message(Tx.s(error));
                else new Draft(result).show(now);
            });
        }, "report-preview");
        loading.setOnDismissListener(d -> {
            worker.interrupt();
            if (busy == loading) busy = null;
        });
        worker.start();
    }

    public void picked(Uri uri) {
        Draft owner = picker;
        picker = null;
        if (owner == null || uri == null || !owner.dialog.isShowing()) return;
        owner.enabled(false);
        owner.pictureWorker = new Thread(() -> {
            ReportPicture image;
            try { image = ReportPicture.read(a, uri); }
            catch (IOException | RuntimeException e) { image = null; }
            ReportPicture result = image;
            a.runOnUiThread(() -> {
                owner.pictureWorker = null;
                if (!alive() || !owner.dialog.isShowing()) return;
                owner.enabled(true);
                if (result == null) message(Tx.s(R.string.settings_that_picture_could_not_be_read));
                else owner.add(result);
            });
        }, "report-picture");
        owner.pictureWorker.start();
    }

    // In the order of ReportEvidence.GAME_PROBLEMS and PREPARE_PROBLEMS
    private static final int[] GAME_PROBLEMS = {R.string.report_closed, R.string.report_froze, R.string.report_black, R.string.report_picture, R.string.report_slow,
            R.string.report_sound, R.string.report_controls, R.string.report_save, R.string.report_other};
    private static final int[] PREPARE_PROBLEMS = {R.string.report_stuck, R.string.report_again, R.string.report_stops, R.string.report_other};

    private final class Draft {
        final ReportData data;
        final Map<Button, byte[]> pictures = new LinkedHashMap<>();
        final LinearLayout box = box(), images = box();
        final EditText note = new EditText(a);
        final AlertDialog dialog;
        final Button choose, ask;
        String problem = "";   // the player's answer, in English for the maintainers
        Thread pictureWorker;

        Draft(ReportData data) {
            this.data = data;
            Ui.add(box, Ui.body(a, Tx.s(R.string.report_privacy)), 8);
            Ui.add(box, Ui.small(a, session() + data.end + " · " + data.id), 8);
            boolean needsContext = data.what.equals("game") && ReportEvidence.needsContext(data.end);
            ask = ReportEvidence.asks(data.what, data.end) ? button(box, R.string.report_ask, Ui.Kind.TONAL, () -> ask(() -> { })) : null;
            note.setHint(Tx.s(needsContext ? R.string.report_context : R.string.report_note));
            note.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
            note.setFilters(new InputFilter[]{new InputFilter.LengthFilter(ReportData.MAX_NOTE - 64)});
            note.setMinLines(3);
            note.setMaxLines(8);
            Ui.add(box, note, 12);
            Ui.add(box, images, 0);
            choose = button(box, R.string.settings_choose_a_picture, Ui.Kind.SOFT, this::pick);
            // Keep the decision visible even in landscape with a long note or two pictures.
            dialog = Ui.sheet(a, Tx.s(R.string.report_problem), box)
                    .setPositiveButton(Tx.s(R.string.report_send), null)
                    .setNeutralButton(Tx.s(R.string.report_preview), null)
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).create();
            dialog.setOnDismissListener(d -> {
                if (picker == this) picker = null;
                if (pictureWorker != null) pictureWorker.interrupt();
            });
        }

        String session() {
            if (data.title.isEmpty()) return "";
            return (data.game.isEmpty() || data.game.equals(data.title) ? "" : data.game + " ") + data.title + " · ";
        }

        /** What went wrong, one choice: most reports had no fault in the log and no word about it */
        void ask(Runnable then) {
            boolean game = data.what.equals("game");
            int[] texts = game ? GAME_PROBLEMS : PREPARE_PROBLEMS;
            String[] names = game ? ReportEvidence.GAME_PROBLEMS : ReportEvidence.PREPARE_PROBLEMS, rows = new String[texts.length];
            for (int i = 0; i < rows.length; i++) rows[i] = Tx.s(texts[i]);
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.report_ask)).setItems(rows, (d, i) -> {
                problem = names[i];
                ask.setText(rows[i]);
                then.run();
            }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        String note() {
            String text = note.getText().toString();
            return problem.isEmpty() ? text : "Problem: " + problem + (text.isBlank() ? "" : "\n" + text);
        }

        void show(ReportPicture screen) {
            dialog.show();
            if (screen != null) add(screen);
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> preview());
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> { if (ask != null && problem.isEmpty()) ask(this::send); else send(); });
        }

        void enabled(boolean on) {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(on);
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setEnabled(on);
            choose.setEnabled(on);
            if (ask != null) ask.setEnabled(on);
            for (Button remove : pictures.keySet()) remove.setEnabled(on);
        }

        void pick() {
            if (pictures.size() >= 2) return;
            picker = this;
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("image/*");
            try { a.startActivityForResult(intent, PICK); }
            catch (RuntimeException e) { picker = null; message(Tx.s(R.string.settings_that_picture_could_not_be_read)); }
        }

        void add(ReportPicture picture) {
            byte[] jpeg = picture.jpeg;
            LinearLayout row = Ui.add(images, box(), 8);
            ImageView view = new ImageView(a);
            view.setAdjustViewBounds(true);
            view.setMaxHeight(Ui.dp(a, 180));
            view.setImageBitmap(picture.preview);
            view.setContentDescription(Tx.s(R.string.game_picture));
            Ui.add(row, view, 0);
            Button remove = button(row, R.string.common_remove, Ui.Kind.QUIET, () -> {
                pictures.values().remove(jpeg);
                images.removeView(row);
                choose.setVisibility(View.VISIBLE);
            });
            pictures.put(remove, jpeg);
            if (pictures.size() == 2) choose.setVisibility(View.GONE);
        }

        void preview() {
            String comment = data.note(note());
            String text = data.id + " · " + data.app + " · " + data.what + " · " + data.end
                    + "\n" + session() + data.played + " s"
                    + "\n" + data.model + " · " + data.chip + " · " + data.ram + " MiB · Android " + data.android
                    + "\n" + data.driver + (comment.isEmpty() ? "" : "\n\n" + comment)
                    + (data.digest.equals(data.log) ? "" : "\n\n" + data.digest) + "\n\n" + data.log;
            // Paginate to keep a large log from blocking layout on a small screen.
            final int size = 12000, pages = (text.length() + size - 1) / size;
            LinearLayout content = box();
            TextView page = Ui.add(content, Ui.small(a, ""), 4);
            page.setTextIsSelectable(true);
            AlertDialog.Builder viewer = Ui.sheet(a, Tx.s(R.string.report_preview), content)
                    .setPositiveButton(Tx.s(R.string.common_close), null);
            if (pages == 1) {
                page.setText(text);
                viewer.show();
                return;
            }
            AlertDialog preview = viewer.setNegativeButton(Tx.s(R.string.report_previous), null)
                    .setNeutralButton(Tx.s(R.string.report_next), null).show();
            Button prev = preview.getButton(AlertDialog.BUTTON_NEGATIVE), next = preview.getButton(AlertDialog.BUTTON_NEUTRAL);
            int[] index = {0};
            Runnable update = () -> {
                int i = index[0];
                preview.setTitle(Tx.s(R.string.report_preview) + " · " + (i + 1) + "/" + pages);
                prev.setEnabled(i > 0);
                next.setEnabled(i + 1 < pages);
                prev.setAlpha(prev.isEnabled() ? 1f : .45f);
                next.setAlpha(next.isEnabled() ? 1f : .45f);
                int first = i * size, last = Math.min(text.length(), first + size);
                if (first > 0 && Character.isLowSurrogate(text.charAt(first))) first--;
                if (last < text.length() && Character.isLowSurrogate(text.charAt(last))) last--;
                page.setText(text.substring(first, last));
                ((View) content.getParent()).scrollTo(0, 0);
            };
            prev.setOnClickListener(v -> { index[0]--; update.run(); });
            next.setOnClickListener(v -> { index[0]++; update.run(); });
            update.run();
        }

        void send() {
            enabled(false);
            dialog.setCancelable(false);
            dialog.getButton(AlertDialog.BUTTON_NEGATIVE).setEnabled(false);
            note.setEnabled(false);
            String raw = note();
            List<byte[]> selected = new ArrayList<>(pictures.values());
            new Thread(() -> {
                try {
                    ReportService.queue(a).add(data.id, data.encode(raw, selected), false, 0);
                    ReportService.resume(a);
                    a.runOnUiThread(() -> {
                        if (!alive()) return;
                        dialog.dismiss();
                        message(Tx.s(R.string.report_queued, data.id));
                    });
                } catch (IOException | JSONException | RuntimeException e) {
                    a.runOnUiThread(() -> {
                        if (!alive()) return;
                        enabled(true);
                        dialog.setCancelable(true);
                        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).setEnabled(true);
                        note.setEnabled(true);
                        message(Tx.s(R.string.report_error));
                    });
                }
            }, "queue-report").start();
        }
    }
}
