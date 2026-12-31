package dev.nxnative.android.play;

import dev.nxnative.android.GameActivity;
import dev.nxnative.android.Native;
import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.formats.Nup;
import dev.nxnative.android.ui.Ui;

import android.app.Dialog;
import android.graphics.Color;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.webkit.ConsoleMessage;
import android.webkit.JsPromptResult;
import android.webkit.MimeTypeMap;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.FrameLayout;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Map;

/**
 * The game's own web pages (nn::web::ShowOfflineHtmlPage and the legal information page; the host's nxhost_web_page_callback, through nxlaunch.c): the page over the game,
 * read from the folders html and legal an import keeps in the game's package (Nsp.PAGES). Nothing comes from the internet: whatever is not in the package is not found.
 * As on the console B goes a page back and closes the first one, X closes, and a link to localhost closes with that address (SwitchBrew, Internet Browser). The page is laid
 * out for the console's 1280 x 720. {@link #ask} runs on a host thread and blocks until the page is closed; the page shows again when the screen is recreated.
 */
public final class WebPage {
    private WebPage() {}

    private static final int X = 0, B = 1, LINK = 3, WINDOW = 4;   // nn::web's exit reasons
    private static final Handler UI = new Handler(Looper.getMainLooper());

    private static final class Request {
        final PageFiles tree; final String start; final boolean linkEnds;
        byte[] result; boolean done; Dialog dialog; WebView view;
        Request(PageFiles tree, String start, boolean linkEnds) { this.tree = tree; this.start = start; this.linkEnds = linkEnds; }
    }

    private static GameActivity screen;   // UI thread
    private static Request pending;        // guarded by the class
    private static volatile String titleId, romfs;
    private static boolean active, ended;   // UI thread: the screen is in front; the game's screen is closed for good
    private static final Object ONE = new Object();   // one page at a time

    /** The game that starts: its title ID and its RomFS folder as the host gets it, null when it is not in a package */
    public static void of(String id, String spec) { titleId = id; romfs = spec; }

    static String mime(String name) {
        String ext = name.substring(name.lastIndexOf('.') + 1).toLowerCase(java.util.Locale.ROOT);
        String known = Map.of("html", "text/html", "htm", "text/html", "css", "text/css", "js", "text/javascript", "json", "application/json", "svg", "image/svg+xml",
                "woff", "font/woff", "woff2", "font/woff2", "mp4", "video/mp4").get(ext);
        if (known != null) return known;
        known = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
        return known != null ? known : "application/octet-stream";
    }

    /** Called by nxlaunch.c on a thread of its own: the reason the page was closed for and the last address in UTF-8, or null when there is no such page */
    static byte[] ask(int kind, byte[] path, boolean linkEnds) { synchronized (ONE) { return wait(kind, path, linkEnds); } }

    private static byte[] wait(int kind, byte[] path, boolean linkEnds) {
        String p = new String(path, StandardCharsets.UTF_8);
        while (p.startsWith("/")) p = p.substring(1);
        PageFiles tree;
        try { tree = PageFiles.of(romfs, kind, p); }
        catch (IOException | RuntimeException e) { Native.note("[RED] web page: the package cannot be read: " + e.getMessage()); return null; }
        if (tree == null) { Native.note("web page: not in the game's package (an import from before the pages were kept, or a dump without them)"); return null; }
        Request r = new Request(tree, p, linkEnds);
        synchronized (WebPage.class) { pending = r; }
        UI.post(WebPage::show);
        synchronized (r) {
            while (!r.done) {
                try { r.wait(); } catch (InterruptedException e) { Thread.currentThread().interrupt(); break; }
            }
        }
        synchronized (WebPage.class) { if (pending == r) pending = null; }
        return r.result;
    }

    private static void take(Request r) {   // UI thread: the window goes, the request stays
        if (r.dialog != null) {
            r.dialog.setOnDismissListener(null);
            try { r.dialog.dismiss(); } catch (IllegalArgumentException e) { Native.note("web page: its window was gone already"); }
            r.dialog = null;
        }
        if (r.view != null) { WebView v = r.view; r.view = null; if (v.getParent() != null) ((FrameLayout) v.getParent()).removeView(v); v.destroy(); }
    }

    private static void finish(Request r, int reason, String url) {   // UI thread; reason -1: it could not be shown
        if (r.done) return;
        take(r);
        synchronized (WebPage.class) { if (pending == r) pending = null; }
        byte[] u = url.getBytes(StandardCharsets.UTF_8), out = new byte[u.length + 1];
        out[0] = (byte) reason;
        System.arraycopy(u, 0, out, 1, u.length);
        synchronized (r) { r.result = reason < 0 ? null : out; r.done = true; r.notifyAll(); }
    }

    private static Request current() { synchronized (WebPage.class) { return pending; } }

    public static void screen(GameActivity a) {
        screen = a;
        ended = false;
        Request r = current();
        if (r != null) take(r);   // a window of the screen before this one, which Android may end later
        show();
    }

    public static void gone(GameActivity a) {
        if (screen != a) return;
        screen = null;
        ended = a.isFinishing();
        Request r = current();
        if (r == null) return;
        take(r);
        if (ended) finish(r, B, "");
    }

    /** The game's screen is in front or not: a page's sound and films stop with it */
    public static void running(boolean on) {
        active = on;
        Request r = current();
        if (r == null || r.view == null) return;
        if (on) r.view.onResume(); else r.view.onPause();
    }

    private static void show() {   // UI thread
        Request r = current();
        GameActivity a = screen;
        if (r != null && ended) { finish(r, B, ""); return; }
        if (r == null || r.done || r.dialog != null || a == null || a.isFinishing() || a.isDestroyed()) return;
        try { open(a, r); }
        catch (RuntimeException | LinkageError e) {   // no WebView on this device, or Android is just replacing it
            Native.note("[RED] web page: cannot be shown: " + e);
            finish(r, -1, "");
        }
    }

    private static void back(Request r) { if (r.view != null && r.view.canGoBack()) r.view.goBack(); else finish(r, B, ""); }

    private static void open(GameActivity a, Request r) {
        String host = "p" + String.valueOf(titleId).toLowerCase(java.util.Locale.ROOT).replaceAll("[^0-9a-z]", "") + ".invalid";   // what a page keeps is its game's own; .invalid is no address on the internet
        WebView v = r.view = new WebView(a);
        WebSettings s = v.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setMediaPlaybackRequiresUserGesture(false);
        s.setUseWideViewPort(true);
        s.setLoadWithOverviewMode(true);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setTextZoom(100);   // the console's page, whatever the phone's text size is
        v.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView w, WebResourceRequest q) {
                Uri u = q.getUrl();
                if (host.equals(u.getHost())) return false;
                if (q.isForMainFrame() && "localhost".equals(u.getHost()) && r.linkEnds) finish(r, LINK, u.toString());
                else Native.note("web page: a link that leads out of the game is not followed");
                return true;
            }

            @Override public WebResourceResponse shouldInterceptRequest(WebView w, WebResourceRequest q) {   // a thread of the WebView's
                Uri u = q.getUrl();
                String why = "an address outside the game";
                if (host.equals(u.getHost()) && u.getPath() != null) try {
                    Nup.Node f = r.tree.file(u.getPath());
                    if (f != null) {
                        byte[] b = r.tree.read(f);
                        String type = mime(f.name);
                        if (type.equals("text/html")) b = PageFiles.withShim(b);
                        return new WebResourceResponse(type, null, 200, "OK", Map.of("Content-Security-Policy",
                                "default-src 'self' 'unsafe-inline' 'unsafe-eval' data: blob:"), new ByteArrayInputStream(b));
                    }
                    why = "not in the game: " + u.getPath();
                } catch (IOException | RuntimeException e) { why = String.valueOf(e.getMessage()); }
                if (!"/favicon.ico".equals(u.getPath())) Native.note("web page: " + why);
                return new WebResourceResponse("text/plain", "utf-8", 404, "Not Found", Map.of(), new ByteArrayInputStream(new byte[0]));
            }

            @Override public boolean onRenderProcessGone(WebView w, RenderProcessGoneDetail d) {
                Native.note("[RED] web page: Android ended its process: closed as with B");
                finish(r, B, "");
                return true;
            }
        });
        v.setWebChromeClient(new WebChromeClient() {
            private int said;

            @Override public boolean onJsPrompt(WebView w, String url, String message, String value, JsPromptResult result) {
                if (!"nx.end".equals(message)) return super.onJsPrompt(w, url, message, value, result);
                result.confirm("");
                UI.post(() -> { if (w == r.view) finish(r, "4".equals(value) ? WINDOW : X, ""); });   // after this call: finish destroys the view
                return true;
            }

            @Override public boolean onConsoleMessage(ConsoleMessage m) {
                if (m.messageLevel() == ConsoleMessage.MessageLevel.ERROR && said++ < 20) Native.note("web page: line " + m.lineNumber() + ": " + m.message());
                return true;
            }
        });

        FrameLayout box = new FrameLayout(a) {
            @Override protected void onMeasure(int w, int h) {   // the console's shape, as large as the screen lets it be
                super.onMeasure(w, h);
                int k = Math.min(getMeasuredWidth() / 16, getMeasuredHeight() / 9);
                v.measure(MeasureSpec.makeMeasureSpec(k * 16, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(k * 9, MeasureSpec.EXACTLY));
            }
        };
        box.setBackgroundColor(Color.BLACK);
        box.addView(v, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));
        Button close = new Button(a);
        close.setText("\u2715");
        close.setContentDescription(Tx.s(R.string.common_close));
        close.setFocusable(false);   // the controller closes with X
        close.setAlpha(0.7f);
        close.setOnClickListener(x -> finish(r, X, ""));
        int side = Ui.dp(a, 48);
        box.addView(close, new FrameLayout.LayoutParams(side, side, Gravity.TOP | Gravity.END));

        Dialog d = r.dialog = new Dialog(a, android.R.style.Theme_Black_NoTitleBar_Fullscreen);
        d.setContentView(box);
        d.setOnKeyListener((x, code, e) -> {

            switch (code) {
                case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE:
                    if (e.getAction() == KeyEvent.ACTION_UP && !e.isCanceled()) back(r);   // on the way up, so that the game does not see the release
                    return true;
                case KeyEvent.KEYCODE_BUTTON_X:
                    if (e.getAction() == KeyEvent.ACTION_UP) finish(r, X, "");
                    return true;
                case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER:   // Enter presses the link that has the focus
                    if (r.view != null && e.getRepeatCount() == 0) r.view.dispatchKeyEvent(new KeyEvent(e.getAction(), KeyEvent.KEYCODE_ENTER));
                    return true;
                default: return false;
            }
        });
        d.setOnDismissListener(x -> finish(r, B, ""));
        d.getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN);
        d.show();
        v.requestFocus();
        if (!active) v.onPause();
        v.loadUrl("https://" + host + "/" + r.start.replace(" ", "%20"));
    }
}
