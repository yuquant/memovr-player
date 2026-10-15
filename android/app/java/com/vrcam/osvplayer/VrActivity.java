package com.vrcam.osvplayer;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;

import java.util.concurrent.atomic.AtomicBoolean;

public class VrActivity extends NativeActivity {
    private static final String TAG = "OsvVr";
    public static final String EXTRA_VIDEO_PATH = "video_path";
    public static final String EXTRA_VIDEO_FD = "video_fd";

    static {
        System.loadLibrary("openxr_loader");
        System.loadLibrary("player");
    }

    /** Set by Launcher before startActivity (same process). */
    public static String videoPath = "";
    public static int videoFd = -1;

    /** Native android_main still running — Launcher must wait before next startVr. */
    private static final AtomicBoolean sNativeLoopRunning = new AtomicBoolean(false);

    /** SMB session this activity opened; only this instance may release it. */
    private SmbStreamingSession mOwnedSmbSession;

    public static boolean isNativeLoopRunning() {
        return sNativeLoopRunning.get();
    }

    /** Called from native android_main. */
    public static void setNativeLoopRunning(boolean running) {
        sNativeLoopRunning.set(running);
        Log.i(TAG, "nativeLoopRunning=" + running);
    }

    /** Wait until previous native VR loop exits (or timeout). */
    public static boolean awaitNativeLoopIdle(long timeoutMs) {
        long deadline = System.currentTimeMillis() + Math.max(0, timeoutMs);
        while (sNativeLoopRunning.get()) {
            if (System.currentTimeMillis() >= deadline) {
                Log.w(TAG, "awaitNativeLoopIdle timeout");
                return false;
            }
            try {
                Thread.sleep(40);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return false;
            }
        }
        return true;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        Intent intent = getIntent();
        if (intent != null) {
            String extra = intent.getStringExtra(EXTRA_VIDEO_PATH);
            if (extra != null && !extra.isEmpty()) {
                videoPath = extra;
            }
            ParcelFileDescriptor pfd = intent.getParcelableExtra(EXTRA_VIDEO_FD);
            if (pfd != null) {
                videoFd = pfd.detachFd();
            }
        }
        // Capture the session Launcher just started — do not release via delayed onStop.
        mOwnedSmbSession = SmbStreamingSession.peekCurrent();
        super.onCreate(savedInstanceState);
    }

    @Override
    public void onBackPressed() {
        exitToLauncher();
    }

    public void exitToLauncher() {
        runOnUiThread(() -> {
            // Never finishAndRemoveTask(): it leaves Quest shell with a zombie process
            // that cannot relaunch until force-stop.
            Intent intent = new Intent(this, LauncherActivity.class);
            intent.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP
                    | Intent.FLAG_ACTIVITY_SINGLE_TOP
                    | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
            startActivity(intent);
            finish();
        });
    }

    @Override
    protected void onStop() {
        videoFd = -1;
        // Do NOT release SMB here — races with the next video's SmbStreamingSession.start().
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        videoFd = -1;
        final SmbStreamingSession owned = mOwnedSmbSession;
        mOwnedSmbSession = null;
        if (owned != null) {
            new Thread(() -> {
                try {
                    SmbStreamingSession.releaseOwned(owned);
                } catch (Exception ignored) {
                }
            }, "osv-smb-rel").start();
        }
        super.onDestroy();
    }

    public String getVideoPath() {
        return videoPath != null ? videoPath : "";
    }

    public int getVideoFd() {
        return videoFd;
    }

    public boolean isBuffering() {
        return SmbStreamingSession.isBuffering();
    }

    public float getBufferSpeedMBps() {
        return SmbStreamingSession.getSpeedMBps();
    }
}
