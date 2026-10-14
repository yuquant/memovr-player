package com.vrcam.osvplayer;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;

public class VrActivity extends NativeActivity {
    public static final String EXTRA_VIDEO_PATH = "video_path";

    static {
        System.loadLibrary("openxr_loader");
        System.loadLibrary("player");
    }

    /** Set by Launcher before startActivity (same process). */
    public static String videoPath = "";
    public static int videoFd = -1;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        Intent intent = getIntent();
        if (intent != null) {
            String extra = intent.getStringExtra(EXTRA_VIDEO_PATH);
            if (extra != null && !extra.isEmpty()) {
                videoPath = extra;
            }
        }
        // Do not clear videoFd here — Launcher already set the static FD.
        super.onCreate(savedInstanceState);
    }

    @Override
    public void onBackPressed() {
        exitToLauncher();
    }

    public void exitToLauncher() {
        runOnUiThread(() -> {
            // Keep SMB session until onStop/onDestroy — decoder may still read ProxyFD.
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
        // Native player is paused/stopping; safe to drop streaming pipes.
        try {
            SmbStreamingSession.releaseCurrent();
        } catch (Exception ignored) {
        }
        videoFd = -1;
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        try {
            SmbStreamingSession.releaseCurrent();
        } catch (Exception ignored) {
        }
        videoFd = -1;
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
