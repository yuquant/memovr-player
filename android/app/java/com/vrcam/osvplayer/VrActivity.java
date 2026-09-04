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

    public String getVideoPath() {
        return videoPath != null ? videoPath : "";
    }

    public int getVideoFd() {
        return videoFd;
    }
}

