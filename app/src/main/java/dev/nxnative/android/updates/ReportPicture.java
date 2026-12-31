package dev.nxnative.android.updates;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageDecoder;
import android.net.Uri;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;

/** Only a picture chosen in the system picker. Re-encode the pixels, discarding the original metadata. */
final class ReportPicture {
    final byte[] jpeg;
    final Bitmap preview;

    private ReportPicture(byte[] jpeg, Bitmap preview) {
        this.jpeg = jpeg;
        this.preview = preview;
    }

    // Decode directly from the buffered input. A copy can be another 12 MiB.
    private static final class SourceBytes extends ByteArrayOutputStream {
        ByteBuffer view() { return ByteBuffer.wrap(buf, 0, count).slice(); }
    }

    static ReportPicture read(Context c, Uri uri) throws IOException {
        if (uri == null || !"content".equals(uri.getScheme())) throw new IOException();
        SourceBytes bytes = new SourceBytes();
        try (InputStream in = c.getContentResolver().openInputStream(uri)) {
            if (in == null) throw new IOException();
            byte[] buf = new byte[16384];
            for (int n; (n = in.read(buf)) > 0; ) {
                if (Thread.currentThread().isInterrupted() || bytes.size() + n > 12 * 1024 * 1024) throw new IOException();
                bytes.write(buf, 0, n);
            }
        }
        ImageDecoder.Source source = ImageDecoder.createSource(bytes.view());
        Bitmap bitmap = ImageDecoder.decodeBitmap(source, (decoder, info, src) -> {
            int w = info.getSize().getWidth(), h = info.getSize().getHeight();
            if (w < 1 || h < 1 || (long) w * h > 48000000 || info.isAnimated()) throw new IllegalArgumentException();
            double scale = Math.min(1, 1280.0 / Math.max(w, h));
            decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
            decoder.setTargetSize(Math.max(1, (int) (w * scale)), Math.max(1, (int) (h * scale)));
        });
        return of(bitmap, bytes);
    }

    /** A picture of at most 1280 pixels a side, which this call takes over */
    static ReportPicture of(Bitmap bitmap, ByteArrayOutputStream bytes) throws IOException {
        byte[] jpeg;
        BitmapFactory.Options options = new BitmapFactory.Options();
        try {
            if (Math.max(bitmap.getWidth(), bitmap.getHeight()) > 640) options.inSampleSize = 2;
            jpeg = encode(bitmap, bytes);
        } finally { bitmap.recycle(); }
        Bitmap preview = BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, options);
        if (preview == null) throw new IOException();
        return new ReportPicture(jpeg, preview);
    }

    private static byte[] encode(Bitmap bitmap, ByteArrayOutputStream bytes) throws IOException {
        for (int quality : new int[]{86, 72, 58, 42, 28}) {
            if (Thread.currentThread().isInterrupted()) throw new IOException();
            bytes.reset();
            if (!bitmap.compress(Bitmap.CompressFormat.JPEG, quality, bytes)) throw new IOException();
            if (bytes.size() <= ReportData.MAX_PICTURE) return bytes.toByteArray();
        }
        throw new IOException();
    }
}
