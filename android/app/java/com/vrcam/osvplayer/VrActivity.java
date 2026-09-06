package com.vrcam.osvplayer;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;

public class VrActivity extends NativeActivity {
    static {
        System.loadLibrary("openxr_loader");
        System.loadLibrary("player");
    }

    public static String videoPath = "";
    public static int videoFd = -1;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        Intent intent = getIntent();
        if (intent != null) {
            String extra = intent.getStringExtra("video_path");
            if (extra != null && !extra.isEmpty()) {
                videoPath = extra;
            }
        }
        super.onCreate(savedInstanceState);
    }

    @Override
    public void onBackPressed() {
        exitToLauncher();
    }

    /** Called from native / B button: leave VR and return to file list. */
    public void exitToLauncher() {
        runOnUiThread(() -> {
            SmbStreamingSession.releaseCurrent();
            videoFd = -1;
            Intent intent = new Intent(this, LauncherActivity.class);
            intent.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            startActivity(intent);
            finish();
        });
    }

    public String getVideoPath() {
        return videoPath != null ? videoPath : "";
    }

    public int getVideoFd() {
        return videoFd;
    }

    /** Native HUD: SMB stream buffering. */
    public boolean isBuffering() {
        return SmbStreamingSession.isBuffering();
    }

    /** Native HUD: current SMB fetch speed in MB/s. */
    public float getBufferSpeedMBps() {
        return SmbStreamingSession.getSpeedMBps();
    }
}
