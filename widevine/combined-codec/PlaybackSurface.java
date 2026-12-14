package org.b8000.combinedcodec;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Bundle;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public final class PlaybackSurface extends Activity {
    private final CountDownLatch ready = new CountDownLatch(1);
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private SurfaceHolder holder;
    private Bitmap picture;
    private int[] rgba;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                | WindowManager.LayoutParams.FLAG_SECURE);
        SurfaceView view = new SurfaceView(this);
        view.setSecure(true);
        holder = view.getHolder();
        holder.addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) { ready.countDown(); }
            @Override public void surfaceChanged(SurfaceHolder holder, int f, int w, int h) {}
            @Override public void surfaceDestroyed(SurfaceHolder holder) {}
        });
        setContentView(view);
    }

    void awaitSurface() throws Exception {
        if (!ready.await(8, TimeUnit.SECONDS)) throw new IllegalStateException("No Android surface");
    }

    private static int channel(int value) {
        return Math.max(0, Math.min(255, value));
    }

    void present(byte[] frame) {
        if (frame.length < 16) throw new IllegalArgumentException("Incomplete decoded frame");
        ByteBuffer meta = ByteBuffer.wrap(frame).order(ByteOrder.LITTLE_ENDIAN);
        meta.position(8);
        int width = meta.getInt(), height = meta.getInt();
        if (width < 1 || width > 320 || height < 1 || height > 240)
            throw new IllegalArgumentException("Unexpected frame dimensions");
        int uvWidth = (width + 1) / 2, uvHeight = (height + 1) / 2;
        int uStart = 16 + width * height, vStart = uStart + uvWidth * uvHeight;
        if (frame.length != vStart + uvWidth * uvHeight)
            throw new IllegalArgumentException("Invalid decoded frame layout");
        if (picture == null || picture.getWidth() != width || picture.getHeight() != height) {
            if (picture != null) picture.recycle();
            picture = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
            rgba = new int[width * height];
        }
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                int pixel = y * width + x;
                int uv = (y / 2) * uvWidth + x / 2;
                int luma = Math.max(0, (frame[16 + pixel] & 0xff) - 16);
                int u = (frame[uStart + uv] & 0xff) - 128;
                int v = (frame[vStart + uv] & 0xff) - 128;
                int base = 298 * luma;
                int r = channel((base + 409 * v + 128) >> 8);
                int g = channel((base - 100 * u - 208 * v + 128) >> 8);
                int b = channel((base + 516 * u + 128) >> 8);
                rgba[pixel] = 0xff000000 | (r << 16) | (g << 8) | b;
            }
        }
        picture.setPixels(rgba, 0, width, 0, 0, width, height);
        Canvas canvas = holder.lockCanvas();
        if (canvas == null) throw new IllegalStateException("Android surface is unavailable");
        try {
            canvas.drawColor(0xff000000);
            float scale = Math.min(canvas.getWidth() / (float) width, canvas.getHeight() / (float) height);
            int w = Math.round(width * scale), h = Math.round(height * scale);
            int left = (canvas.getWidth() - w) / 2, top = (canvas.getHeight() - h) / 2;
            canvas.drawBitmap(picture, null, new Rect(left, top, left + w, top + h), paint);
        } finally {
            holder.unlockCanvasAndPost(canvas);
        }
    }
}
