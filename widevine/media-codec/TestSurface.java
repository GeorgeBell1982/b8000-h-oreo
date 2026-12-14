package org.b8000.widevineprobe;

import android.app.Activity;
import android.os.Bundle;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public final class TestSurface extends Activity {
    private final CountDownLatch created = new CountDownLatch(1);
    private Surface surface;

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                | WindowManager.LayoutParams.FLAG_SECURE);
        SurfaceView view = new SurfaceView(this);
        view.setSecure(true);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) {
                surface = holder.getSurface();
                created.countDown();
            }
            @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {}
            @Override public void surfaceDestroyed(SurfaceHolder holder) {}
        });
        setContentView(view);
    }

    Surface awaitSurface() throws Exception {
        if (!created.await(8, TimeUnit.SECONDS) || surface == null || !surface.isValid())
            throw new IllegalStateException("Android test Surface unavailable");
        return surface;
    }
}
