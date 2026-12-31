package dev.nxnative.android.saves;

import dev.nxnative.android.R;
import dev.nxnative.android.base.Tx;
import dev.nxnative.android.library.HomeScreen;
import dev.nxnative.android.ui.CropMath;
import dev.nxnative.android.ui.Ui;

import android.app.AlertDialog;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ImageDecoder;
import android.graphics.Paint;
import android.graphics.Rect;
import android.net.Uri;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ScaleGestureDetector;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.Toast;

import java.io.IOException;

/** Frames a profile picture before saving it as a square JPEG. */
final class PictureCrop extends View {
    private final Bitmap source;
    private final CropMath crop;
    private final Rect image;
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final ScaleGestureDetector pinch;
    private float lastX, lastY;
    private boolean drag;

    private PictureCrop(HomeScreen a, Bitmap source) {
        super(a);
        this.source = source;
        image = new Rect(0, 0, source.getWidth(), source.getHeight());
        crop = new CropMath(image.width(), image.height());
        setFocusable(true);
        setContentDescription(Tx.s(R.string.settings_choose_a_picture));
        pinch = new ScaleGestureDetector(a, new ScaleGestureDetector.SimpleOnScaleGestureListener() {
            @Override public boolean onScale(ScaleGestureDetector detector) {
                crop.zoomBy(detector.getScaleFactor(), detector.getFocusX() - getWidth() / 2f,
                        detector.getFocusY() - getHeight() / 2f);
                invalidate();
                return true;
            }
        });
    }

    static boolean show(HomeScreen a, String uid, Uri uri) {
        Bitmap source;
        try {
            source = ImageDecoder.decodeBitmap(ImageDecoder.createSource(a.getContentResolver(), uri),
                    (decoder, info, ignored) -> {
                        decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
                        int w = info.getSize().getWidth(), h = info.getSize().getHeight();
                        int side = Math.max(w, h);
                        if (side > 1600) decoder.setTargetSize(Math.max(1, (int) (w * 1600L / side)), Math.max(1, (int) (h * 1600L / side)));
                    });
        } catch (IOException | RuntimeException | OutOfMemoryError e) {
            return false;
        }
        PictureCrop preview = new PictureCrop(a, source);
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        int side = Ui.dp(a, Math.max(80, Math.min(240, Math.min(a.getResources().getConfiguration().screenWidthDp - 64,
                a.getResources().getConfiguration().screenHeightDp - 160))));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(side, side);
        lp.gravity = android.view.Gravity.CENTER_HORIZONTAL;
        box.addView(preview, lp);
        Ui.add(box, Ui.small(a, Tx.s(R.string.picture_crop_hint)), 8);
        AlertDialog dialog = Ui.sheet(a, Tx.s(R.string.settings_choose_a_picture), box)
                .setPositiveButton(Tx.s(R.string.game_cover_use), (d, w) -> {
                    if (UserImages.save(a, uid, source, preview.rect())) {
                        UsersUi.invalidatePhoto(uid);
                        a.userChanged();
                        a.rebuildUsers();
                    } else {
                        Toast.makeText(a, Tx.s(R.string.settings_that_picture_could_not_be_read), Toast.LENGTH_LONG).show();
                    }
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        preview.setOnKeyListener((v, key, event) -> {
            if (key != KeyEvent.KEYCODE_BUTTON_A && key != KeyEvent.KEYCODE_BUTTON_START) return false;
            if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled())
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick();
            return true;
        });
        dialog.setOnDismissListener(d -> source.recycle());
        return true;
    }

    @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        crop.frame(w, h);
    }

    private Rect rect() {
        float[] r = crop.rect();
        int x = Math.max(0, Math.min(source.getWidth() - 1, Math.round(r[0])));
        int y = Math.max(0, Math.min(source.getHeight() - 1, Math.round(r[1])));
        return new Rect(x, y, Math.min(source.getWidth(), Math.max(x + 1, Math.round(r[2]))),
                Math.min(source.getHeight(), Math.max(y + 1, Math.round(r[3]))));
    }

    @Override protected void onDraw(Canvas canvas) {
        canvas.drawColor(Color.WHITE);
        canvas.save();
        canvas.translate(crop.left(), crop.top());
        canvas.scale(crop.scale(), crop.scale());
        canvas.drawBitmap(source, null, image, paint);
        canvas.restore();
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) getParent().requestDisallowInterceptTouchEvent(true);
        pinch.onTouchEvent(e);
        float x = e.getX(), y = e.getY();
        if (e.getActionMasked() == MotionEvent.ACTION_MOVE && drag && e.getPointerCount() == 1) {
            crop.pan(x - lastX, y - lastY);
            invalidate();
        }
        drag = e.getPointerCount() == 1;
        lastX = x;
        lastY = y;
        return true;
    }

    @Override public boolean onKeyDown(int key, KeyEvent event) {
        int step = Ui.dp(getContext(), 8);
        switch (key) {
            case KeyEvent.KEYCODE_DPAD_LEFT: crop.pan(step, 0); break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: crop.pan(-step, 0); break;
            case KeyEvent.KEYCODE_DPAD_UP: crop.pan(0, step); break;
            case KeyEvent.KEYCODE_DPAD_DOWN: crop.pan(0, -step); break;
            case KeyEvent.KEYCODE_BUTTON_L1: crop.zoomBy(1 / 1.08f, 0, 0); break;
            case KeyEvent.KEYCODE_BUTTON_R1: crop.zoomBy(1.08f, 0, 0); break;
            default: return super.onKeyDown(key, event);
        }
        invalidate();
        return true;
    }
}
