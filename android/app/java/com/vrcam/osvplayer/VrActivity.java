package com.vrcam.osvplayer;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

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
    /** Stable prefs key: (smb|local):path|size — set by Launcher before VR. */
    public static String videoKey = "";
    /**
     * Content URI from the system file browser ({@code content://…}).
     * Stab / side readers reopen this; the display name in {@link #videoPath} is not a path.
     */
    public static String contentUri = "";
    /** 190-FISHEYE (.osv), 200-FISHEYE-TB (Q3U), SBS-ERP-VR180 (~2:1), 2D (other MP4/JPEG). */
    public static String videoMode = "190-FISHEYE";
    /** Still photo browse (SBS ERP or flat 2D by aspect) instead of a video decoder. */
    public static boolean photoMode = false;

    /** Current-folder .osv playlist (browse order). Set by Launcher before VR. */
    public static final List<BrowserEntry> playQueue = new ArrayList<>();
    public static int playQueueIndex = -1;
    /**
     * Non-zero after HUD prev/next: Launcher should play queue[index + delta].
     * Written from VR thread / UI; consumed on launcher resume.
     */
    public static final AtomicInteger pendingPlayDelta = new AtomicInteger(0);

    /** Native android_main still running — Launcher must wait before next startVr. */
    private static final AtomicBoolean sNativeLoopRunning = new AtomicBoolean(false);

    /** SMB session this activity opened; only this instance may release it. */
    private SmbStreamingSession mOwnedSmbSession;

    private final Object stabGate = new Object();
    private OsvStabIo stabIo;
    private boolean stabClosed;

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

    public String getVideoKey() {
        return videoKey != null ? videoKey : "";
    }

    public String getVideoMode() {
        return videoMode != null && !videoMode.isEmpty() ? videoMode : "190-FISHEYE";
    }

    public boolean isPhotoMode() {
        return photoMode;
    }

    /** Native stabilizer is about to open a side reader. */
    public void stabPrepare() {
        OsvStabIo old;
        synchronized (stabGate) {
            stabClosed = false;
            old = stabIo;
            stabIo = null;
        }
        if (old != null) old.close();
    }

    /** Close the side reader. Unblocks a read stuck on SMB. */
    public void stabClose() {
        OsvStabIo old;
        synchronized (stabGate) {
            stabClosed = true;
            old = stabIo;
            stabIo = null;
        }
        if (old != null) old.close();
    }

    /** 0 = read freely, 1 = slow, 2 = pause. See {@link SmbStreamingSession#sideIoPace}. */
    public int stabIoPace() {
        return SmbStreamingSession.sideIoPace();
    }

    public long stabFileLength() {
        synchronized (stabGate) {
            if (stabClosed) return -1;
            if (stabIo == null) {
                try {
                    stabIo = OsvStabIo.openForCurrentPlayback(this);
                } catch (Exception e) {
                    Log.w(TAG, "stab open failed: " + e.getMessage());
                    stabClosed = true;
                    return -1;
                }
            }
            return stabIo.length();
        }
    }

    public int stabRead(long offset, byte[] dst, int len) {
        OsvStabIo io;
        synchronized (stabGate) {
            if (stabClosed || stabIo == null) return -1;
            io = stabIo;
        }
        try {
            return io.read(offset, dst, len);
        } catch (Exception e) {
            Log.w(TAG, "stab read failed: " + e.getMessage());
            return -1;
        }
    }

    /** Video prefetch cache. -1 when this range is not on disk yet. */
    public int stabReadCached(long offset, byte[] dst, int len) {
        String key = videoKey != null ? videoKey : "";
        if (!key.startsWith("smb:")) return -1;
        return SmbStreamingSession.copyIfCached(offset, dst, len);
    }

    /** Parsed quats from a previous open of this same path+size. Null if none. */
    public byte[] stabPoseLoad() {
        File f = stabPoseFile();
        if (f == null || !f.isFile()) return null;
        long n = f.length();
        if (n < 52 || n > 16L * 1024 * 1024) return null;
        byte[] b = new byte[(int) n];
        try (FileInputStream in = new FileInputStream(f)) {
            int got = 0;
            while (got < b.length) {
                int r = in.read(b, got, b.length - got);
                if (r < 0) return null;
                got += r;
            }
            return b;
        } catch (Exception e) {
            Log.w(TAG, "stab pose load: " + e.getMessage());
            return null;
        }
    }

    public void stabPoseSave(byte[] data) {
        if (data == null || data.length < 52 || data.length > 16 * 1024 * 1024) return;
        File f = stabPoseFile();
        if (f == null) return;
        File tmp = new File(f.getParentFile(), f.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(data);
            out.getFD().sync();
        } catch (Exception e) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            Log.w(TAG, "stab pose save: " + e.getMessage());
            return;
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
        if (!tmp.renameTo(f)) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
        }
    }

    private File stabPoseFile() {
        String key = videoKey != null && !videoKey.isEmpty() ? videoKey : videoPath;
        if (key == null || key.isEmpty()) return null;
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] dig = md.digest(key.getBytes(StandardCharsets.UTF_8));
            char[] hex = new char[32];
            final char[] digits = "0123456789abcdef".toCharArray();
            for (int i = 0; i < 16; i++) {
                int v = dig[i] & 0xff;
                hex[i * 2] = digits[v >>> 4];
                hex[i * 2 + 1] = digits[v & 0xf];
            }
            File dir = new File(getCacheDir(), "osv_stab");
            if (!dir.isDirectory() && !dir.mkdirs()) return null;
            return new File(dir, new String(hex) + ".osvstab");
        } catch (Exception e) {
            return null;
        }
    }

    /** Called from native once the photo VR session is up. */
    public void beginPhotoBrowse() {
        PhotoSession.openCurrent(this);
    }

    /** Joystick left/right while viewing photos. Returns this file's saved eye swap. */
    public boolean shiftPhoto(int delta) {
        PhotoSession.shift(this, delta);
        return VideoPrefs.isSwapEyes(this, videoKey);
    }

    public boolean isSwapEyes() {
        return VideoPrefs.isSwapEyes(this, videoKey);
    }

    public void setSwapEyes(boolean swap) {
        VideoPrefs.setSwapEyes(this, videoKey, swap);
    }

    public static native void nativeSubmitStillImage(int w, int h, ByteBuffer rgba);

    /**
     * Resume position in microseconds. -1 = start from beginning (no saved mid-point).
     * Near end of file returns 0 so the next open restarts.
     */
    public long getResumePositionUs() {
        VideoPrefs.State s = VideoPrefs.load(this, videoKey);
        if (s == null || s.positionUs <= 0) return -1L;
        if (s.durationUs > 0) {
            if (s.positionUs >= s.durationUs * 95L / 100L) return 0L;
            if (s.durationUs - s.positionUs < 5_000_000L) return 0L;
        }
        return s.positionUs;
    }

    /**
     * Color knobs: [mode, exposure, contrast, gamma, saturation, limited(0/1)].
     * null if this video has never saved color.
     */
    public float getPlaybackVolume() {
        return VideoPrefs.loadVolume(this);
    }

    public void setPlaybackVolume(float volume) {
        VideoPrefs.saveVolume(this, volume);
    }

    public float[] getColorPrefs() {
        VideoPrefs.State s = VideoPrefs.load(this, videoKey);
        if (s == null || !s.hasColor) return null;
        return new float[]{
                (float) s.colorMode,
                s.exposure,
                s.contrast,
                s.gamma,
                s.saturation,
                s.limitedExpand ? 1.f : 0.f
        };
    }

    /** Called from native before stopping the decoder. */
    public void savePlaybackState(long posUs, long durUs, int colorMode,
                                  float exposure, float contrast, float gamma,
                                  float saturation, boolean limited) {
        if (videoKey == null || videoKey.isEmpty()) return;
        VideoPrefs.State prev = VideoPrefs.load(this, videoKey);
        VideoPrefs.State s = new VideoPrefs.State();
        s.positionUs = Math.max(0L, posUs);
        s.durationUs = Math.max(0L, durUs);
        s.played = true;
        s.favorite = prev != null && prev.favorite;
        s.swapEyes = prev != null && prev.swapEyes;
        s.hasColor = true;
        s.colorMode = colorMode;
        s.exposure = exposure;
        s.contrast = contrast;
        s.gamma = gamma;
        s.saturation = saturation;
        s.limitedExpand = limited;
        VideoPrefs.save(this, videoKey, s);
        Log.i(TAG, "saved prefs key=" + videoKey + " pos=" + posUs + " dur=" + durUs
                + " mode=" + colorMode);
    }

    /** Called from native on double-trigger during playback. Returns new favorite state. */
    public boolean toggleFavorite() {
        if (videoKey == null || videoKey.isEmpty()) return false;
        boolean fav = VideoPrefs.toggleFavorite(this, videoKey);
        Log.i(TAG, "favorite=" + fav + " key=" + videoKey);
        return fav;
    }

    public boolean isFavorite() {
        return VideoPrefs.isFavorite(this, videoKey);
    }

    public boolean hasPrevVideo() {
        return playQueueIndex > 0 && playQueueIndex < playQueue.size();
    }

    public boolean hasNextVideo() {
        return playQueueIndex >= 0 && playQueueIndex + 1 < playQueue.size();
    }

    /** 0-based index in {@link #playQueue}; -1 if unset. */
    public int getPlayQueueIndex() {
        return playQueueIndex;
    }

    public int getPlayQueueSize() {
        return playQueue.size();
    }

    /**
     * HUD prev/next: queue adjacent play then exit VR so Launcher opens the next file.
     * @param delta -1 previous, +1 next
     * @return false if no adjacent item
     */
    public boolean requestPlayAdjacent(int delta) {
        if (delta != -1 && delta != 1) return false;
        int next = playQueueIndex + delta;
        if (next < 0 || next >= playQueue.size()) return false;
        pendingPlayDelta.set(delta);
        Log.i(TAG, "requestPlayAdjacent delta=" + delta + " -> index " + next
                + " / " + playQueue.size());
        return true;
    }

    public static void setPlayQueue(List<BrowserEntry> osvEntries, BrowserEntry current) {
        playQueue.clear();
        playQueueIndex = -1;
        if (osvEntries == null || osvEntries.isEmpty() || current == null) return;
        playQueue.addAll(osvEntries);
        for (int i = 0; i < playQueue.size(); i++) {
            BrowserEntry e = playQueue.get(i);
            if (e.path != null && e.path.equals(current.path) && e.size == current.size
                    && e.smb == current.smb) {
                playQueueIndex = i;
                break;
            }
        }
        Log.i(TAG, "playQueue size=" + playQueue.size() + " index=" + playQueueIndex);
    }

    public static native void nativeSnapPlaybackClock();
    private native void nativeBindBufferClock();

    /** Average bitrate for the SMB time cushion. Safe to call with 0. */
    public void setMediaDurationUs(long us) {
        if (us > 0) SmbStreamingSession.setMediaDurationUs(us);
        nativeBindBufferClock();
    }

    /** Decoder thread: report media position and learn whether to freeze the picture. */
    public boolean pollBufferHold(long positionUs) {
        return SmbStreamingSession.pollPlayback(positionUs);
    }

    public boolean isBuffering() {
        return SmbStreamingSession.isBuffering();
    }

    public float getBufferSpeedMBps() {
        return SmbStreamingSession.getSpeedMBps();
    }
}
