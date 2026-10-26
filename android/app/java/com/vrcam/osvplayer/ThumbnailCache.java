package com.vrcam.osvplayer;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.media.MediaMetadataRetriever;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.LruCache;
import android.widget.ImageView;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Disk + memory thumbnail cache. Extracts one frame from the first video track (one channel).
 */
public final class ThumbnailCache {
    private static final String TAG = "OsvThumb";
    private static final int MAX_EDGE = 384;
    /** Disk thumbnail directory cap. Oldest last-used files are deleted past this. */
    private static final long MAX_DISK_BYTES = 200L * 1024L * 1024L;
    /** Bump to invalidate previously saved bad SMB/local thumbs. */
    private static final String KEY_VER = "v7:";
    /** Center crop relative to fisheye diameter (keep inside the circle). */
    private static final float FISHEYE_CROP_FRAC = 0.58f;

    private final Context appCtx;
    private final File dir;
    private final LruCache<String, Bitmap> memory;
    private final ExecutorService pool = Executors.newFixedThreadPool(2);
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Object diskMu = new Object();
    /** True while VR/SMB playback owns the network — skip new thumb fetches. */
    private final AtomicBoolean paused = new AtomicBoolean(false);
    private final AtomicInteger pauseGen = new AtomicInteger(0);

    /** Pause thumbnail SMB/local work so play prefetch is not starved. */
    public void pauseForPlayback() {
        paused.set(true);
        pauseGen.incrementAndGet();
        Log.i(TAG, "paused for playback");
    }

    public void resumeAfterPlayback() {
        paused.set(false);
        Log.i(TAG, "resumed after playback");
    }

    private boolean thumbWorkAllowed(int gen) {
        return !paused.get() && gen == pauseGen.get();
    }

    public ThumbnailCache(Context context) {
        appCtx = context.getApplicationContext();
        dir = new File(context.getCacheDir(), "osv_thumbs");
        if (!dir.exists()) dir.mkdirs();
        // Drop legacy v1/v2 jpg once (best-effort)
        File[] old = dir.listFiles();
        if (old != null) {
            for (File f : old) {
                // Keep files; key change alone invalidates. Optional cleanup of tiny broken thumbs.
                if (f.isFile() && f.length() > 0 && f.length() < 3000) {
                    //noinspection ResultOfMethodCallIgnored
                    f.delete();
                }
            }
        }
        final int cacheKb = (int) (Runtime.getRuntime().maxMemory() / 1024 / 8);
        memory = new LruCache<String, Bitmap>(cacheKb) {
            @Override
            protected int sizeOf(String key, Bitmap value) {
                return value.getByteCount() / 1024;
            }
        };
        pool.execute(this::trimDiskIfNeeded);
    }

    private String cacheKey(BrowserEntry entry) {
        // path+size only (mtime from SMB jitters); versioned to drop bad caches
        return KEY_VER + (entry.smb ? "smb:" : "local:") + entry.path + "|" + entry.size;
    }

    public boolean hasCached(BrowserEntry entry) {
        String key = cacheKey(entry);
        Bitmap mem = memory.get(key);
        if (mem != null && !mem.isRecycled()) return true;
        return diskFile(key).exists();
    }

    /** Memory or disk thumbnail only. Does not decode the media file. */
    public Bitmap loadCached(BrowserEntry entry) {
        if (entry == null || entry.isDir()) return null;
        String key = cacheKey(entry);
        Bitmap mem = memory.get(key);
        if (mem != null && !mem.isRecycled()) {
            touch(diskFile(key));
            return mem;
        }
        File disk = diskFile(key);
        if (!disk.exists()) return null;
        Bitmap b = BitmapFactory.decodeFile(disk.getAbsolutePath());
        if (b == null) return null;
        touch(disk);
        memory.put(key, b);
        return b;
    }

    public void bind(ImageView view, BrowserEntry entry, String playUrlOrNull) {
        final String key = cacheKey(entry);
        view.setTag(key);
        Bitmap mem = memory.get(key);
        if (mem != null && !mem.isRecycled()) {
            touch(diskFile(key));
            view.setImageBitmap(mem);
            return;
        }
        view.setImageBitmap(null);
        // Keep parent/rounded plate; do not replace with a square ColorDrawable.
        File disk = diskFile(key);
        if (disk.exists()) {
            pool.execute(() -> {
                Bitmap b = BitmapFactory.decodeFile(disk.getAbsolutePath());
                if (b != null && isUsefulFrame(b)) {
                    touch(disk);
                    memory.put(key, b);
                    main.post(() -> {
                        if (key.equals(view.getTag())) view.setImageBitmap(b);
                    });
                } else {
                    //noinspection ResultOfMethodCallIgnored
                    disk.delete();
                    requestExtract(view, entry, playUrlOrNull);
                }
            });
            return;
        }
        requestExtract(view, entry, playUrlOrNull);
    }

    /** Async SMB thumbnail (complete local cache or on-demand SMB read). */
    public void bindSmb(ImageView view, BrowserEntry entry, SmbPlayCache playCache) {
        final String key = cacheKey(entry);
        view.setTag(key);
        Bitmap mem = memory.get(key);
        if (mem != null && !mem.isRecycled()) {
            touch(diskFile(key));
            view.setImageBitmap(mem);
            return;
        }
        view.setImageBitmap(null);
        File disk = diskFile(key);
        if (disk.exists()) {
            pool.execute(() -> {
                if (paused.get()) return;
                Bitmap b = BitmapFactory.decodeFile(disk.getAbsolutePath());
                if (b != null && isUsefulFrame(b)) {
                    touch(disk);
                    memory.put(key, b);
                    main.post(() -> {
                        if (key.equals(view.getTag())) view.setImageBitmap(b);
                    });
                } else {
                    //noinspection ResultOfMethodCallIgnored
                    disk.delete();
                    extractSmbAsync(view, entry, playCache, key);
                }
            });
            return;
        }
        extractSmbAsync(view, entry, playCache, key);
    }

    private void extractSmbAsync(ImageView view, BrowserEntry entry, SmbPlayCache playCache, String key) {
        if (paused.get()) return;
        final int gen = pauseGen.get();
        pool.execute(() -> {
            if (!thumbWorkAllowed(gen)) return;
            Bitmap b = SmbThumbFetcher.fetch(appCtx, entry, playCache);
            if (!thumbWorkAllowed(gen)) return;
            if (b == null || !isUsefulFrame(b)) return;
            memory.put(key, b);
            saveDisk(key, b);
            main.post(() -> {
                if (key.equals(view.getTag())) view.setImageBitmap(b);
            });
        });
    }

    private void requestExtract(ImageView view, BrowserEntry entry, String playUrlOrNull) {
        if (entry.isDir()) return;
        if (paused.get()) return;
        final String key = cacheKey(entry);
        final String localPath = !entry.smb ? entry.path : null;
        final String httpUrl = entry.smb ? playUrlOrNull : null;
        if (localPath == null && (httpUrl == null || httpUrl.isEmpty())) return;
        final int gen = pauseGen.get();
        pool.execute(() -> {
            if (!thumbWorkAllowed(gen)) return;
            Bitmap b = localPath != null ? extractFile(localPath) : extractHttp(httpUrl);
            if (!thumbWorkAllowed(gen)) return;
            if (b == null || !isUsefulFrame(b)) return;
            memory.put(key, b);
            saveDisk(key, b);
            main.post(() -> {
                if (key.equals(view.getTag())) view.setImageBitmap(b);
            });
        });
    }

    public void prefetchLocal(BrowserEntry entry) {
        if (entry == null || entry.isDir() || entry.smb) return;
        if (paused.get()) return;
        String key = cacheKey(entry);
        if (memory.get(key) != null || diskFile(key).exists()) return;
        final int gen = pauseGen.get();
        pool.execute(() -> {
            if (!thumbWorkAllowed(gen)) return;
            Bitmap b = extractFile(entry.path);
            if (!thumbWorkAllowed(gen)) return;
            if (b == null || !isUsefulFrame(b)) return;
            memory.put(key, b);
            saveDisk(key, b);
        });
    }

    static Bitmap extractJpegBytes(byte[] jpeg) {
        try {
            Bitmap b = PhotoSession.decodeThumb(jpeg);
            if (b == null) return null;
            return processFrame(b);
        } catch (Throwable e) {
            Log.w(TAG, "extract jpeg bytes failed: " + e.getMessage());
            return null;
        }
    }

    /** Still JPEG/PNG from a path — subsample via BitmapFactory, never readAllBytes. */
    static Bitmap extractStillFile(String localPath) {
        try {
            Bitmap b = PhotoSession.decodeThumbFile(localPath);
            if (b == null) return null;
            return processFrame(b);
        } catch (Throwable e) {
            Log.w(TAG, "extract still file failed: " + e.getMessage());
            return null;
        }
    }

    private static boolean isJpegPath(String path) {
        return BrowserEntry.isStillImageName(path);
    }

    static Bitmap extractFile(String localPath) {
        if (isJpegPath(localPath)) {
            return extractStillFile(localPath);
        }
        MediaMetadataRetriever r = new MediaMetadataRetriever();
        try {
            r.setDataSource(localPath);
            return pickFrame(r);
        } catch (Exception e) {
            Log.w(TAG, "extract file failed: " + e.getMessage());
            return null;
        } finally {
            releaseQuiet(r);
        }
    }

    static Bitmap extractFd(FileDescriptor fd) {
        MediaMetadataRetriever r = new MediaMetadataRetriever();
        try {
            r.setDataSource(fd);
            return pickFrame(r);
        } catch (Exception e) {
            Log.w(TAG, "extract fd failed: " + e.getMessage());
            return null;
        } finally {
            releaseQuiet(r);
        }
    }

    private static Bitmap extractHttp(String httpUrl) {
        MediaMetadataRetriever r = new MediaMetadataRetriever();
        try {
            r.setDataSource(httpUrl, new java.util.HashMap<>());
            return pickFrame(r);
        } catch (Exception e) {
            Log.w(TAG, "extract http failed: " + e.getMessage());
            return null;
        } finally {
            releaseQuiet(r);
        }
    }

    private static Bitmap pickFrame(MediaMetadataRetriever r) {
        long[] candidates = new long[]{
                1_000_000L,
                3_000_000L,
                0L,
                5_000_000L,
                10_000_000L
        };
        for (long t : candidates) {
            Bitmap frame = null;
            try {
                frame = r.getFrameAtTime(t, MediaMetadataRetriever.OPTION_CLOSEST_SYNC);
                if (frame == null) {
                    frame = r.getFrameAtTime(t, MediaMetadataRetriever.OPTION_CLOSEST);
                }
            } catch (Exception ignored) {
            }
            if (frame != null && isUsefulFrame(frame)) {
                return processFrame(frame);
            }
            if (frame != null) frame.recycle();
        }
        return null;
    }

    /** Reject solid black / near-empty decode failures. */
    static boolean isUsefulFrame(Bitmap b) {
        if (b == null || b.getWidth() < 8 || b.getHeight() < 8) return false;
        int w = b.getWidth();
        int h = b.getHeight();
        int samples = 0;
        long lumSum = 0;
        int nonBlack = 0;
        // Sample a grid in the center (fisheye content lives there)
        for (int y = h / 4; y < h * 3 / 4; y += Math.max(1, h / 16)) {
            for (int x = w / 4; x < w * 3 / 4; x += Math.max(1, w / 16)) {
                int c = b.getPixel(x, y);
                int l = (Color.red(c) * 3 + Color.green(c) * 6 + Color.blue(c)) / 10;
                lumSum += l;
                if (l > 18) nonBlack++;
                samples++;
            }
        }
        if (samples < 4) return false;
        double avg = lumSum / (double) samples;
        double ratio = nonBlack / (double) samples;
        return avg > 12.0 && ratio > 0.08;
    }

    /** Dark corners + brighter center ≈ circular fisheye in a rectangular frame. */
    private static boolean looksLikeFisheye(Bitmap b) {
        int w = b.getWidth();
        int h = b.getHeight();
        if (w < 32 || h < 32) return false;
        int inset = Math.max(1, Math.min(w, h) / 32);
        int[] corners = new int[]{
                lumAt(b, inset, inset),
                lumAt(b, w - 1 - inset, inset),
                lumAt(b, inset, h - 1 - inset),
                lumAt(b, w - 1 - inset, h - 1 - inset)
        };
        int cornerAvg = (corners[0] + corners[1] + corners[2] + corners[3]) / 4;
        int center = lumAt(b, w / 2, h / 2);
        // Typical OSV: near-black outside the circle, content in the middle.
        return cornerAvg < 28 && center > cornerAvg + 25;
    }

    private static int lumAt(Bitmap b, int x, int y) {
        int c = b.getPixel(x, y);
        return (Color.red(c) * 3 + Color.green(c) * 6 + Color.blue(c)) / 10;
    }

    /**
     * Crop a rectangle from the fisheye circle center (least distortion), then downscale.
     * Non-fisheye frames are only scaled.
     */
    private static Bitmap processFrame(Bitmap src) {
        Bitmap work = src;
        int w = src.getWidth();
        int h = src.getHeight();
        // Q3U-style TB dual fisheye: height == 2*width → use top square.
        if (w >= 16 && h == w * 2) {
            Bitmap top = Bitmap.createBitmap(src, 0, 0, w, w);
            if (top != src) src.recycle();
            work = looksLikeFisheye(top) ? cropFisheyeCenter(top) : top;
        } else if (looksLikeFisheye(src)) {
            work = cropFisheyeCenter(src);
        } else if (Mp4Probe.isApproxSbsErpAspect(w, h)) {
            // VR180 SBS ERP (~2:1): left eye, then center strip at half that width.
            int leftW = w / 2;
            int cropW = Math.max(1, leftW / 2);
            int x = Math.max(0, (leftW - cropW) / 2);
            if (x + cropW > w) cropW = w - x;
            Bitmap center = Bitmap.createBitmap(src, x, 0, cropW, h);
            if (center != src) src.recycle();
            work = center;
        }
        return scaleDown(work);
    }

    /**
     * Take a landscape rectangle inside the inscribed fisheye circle.
     * Diameter ≈ min(w,h); crop ~58% of that as width, 3:4 aspect (fills square cells well).
     */
    private static Bitmap cropFisheyeCenter(Bitmap src) {
        int w = src.getWidth();
        int h = src.getHeight();
        int diam = Math.min(w, h);
        int cropW = Math.max(16, Math.round(diam * FISHEYE_CROP_FRAC));
        // Slightly taller than wide so the square thumb cell stays filled after CENTER_CROP.
        int cropH = Math.max(16, Math.round(cropW * 0.85f));
        if (cropW > w) cropW = w;
        if (cropH > h) cropH = h;
        int left = (w - cropW) / 2;
        int top = (h - cropH) / 2;
        Bitmap cropped = Bitmap.createBitmap(src, left, top, cropW, cropH);
        if (cropped != src) src.recycle();
        return cropped;
    }

    private static Bitmap scaleDown(Bitmap src) {
        int w = src.getWidth();
        int h = src.getHeight();
        float scale = Math.min(1f, MAX_EDGE / (float) Math.max(w, h));
        if (scale >= 0.999f) return src;
        int nw = Math.max(1, Math.round(w * scale));
        int nh = Math.max(1, Math.round(h * scale));
        Bitmap out = Bitmap.createScaledBitmap(src, nw, nh, true);
        if (out != src) src.recycle();
        return out;
    }

    private File diskFile(String key) {
        return new File(dir, md5(key) + ".jpg");
    }

    private void touch(File disk) {
        if (disk == null) return;
        synchronized (diskMu) {
            if (!disk.exists()) return;
            //noinspection ResultOfMethodCallIgnored
            disk.setLastModified(System.currentTimeMillis());
        }
    }

    private void saveDisk(String key, Bitmap b) {
        synchronized (diskMu) {
            try (FileOutputStream fos = new FileOutputStream(diskFile(key))) {
                b.compress(Bitmap.CompressFormat.JPEG, 85, fos);
            } catch (Exception e) {
                Log.w(TAG, "save thumb: " + e.getMessage());
                return;
            }
            trimDiskIfNeeded();
        }
    }

    /** Delete least-recently-used thumbnails until the directory is within {@link #MAX_DISK_BYTES}. */
    private void trimDiskIfNeeded() {
        synchronized (diskMu) {
            trimDiskLocked();
        }
    }

    private void trimDiskLocked() {
        File[] files = dir.listFiles();
        if (files == null || files.length == 0) return;
        long total = 0;
        List<File> thumbs = new ArrayList<>();
        for (File f : files) {
            if (f == null || !f.isFile()) continue;
            total += f.length();
            thumbs.add(f);
        }
        if (total <= MAX_DISK_BYTES) return;
        Collections.sort(thumbs, (a, b) -> Long.compare(a.lastModified(), b.lastModified()));
        int removed = 0;
        for (File f : thumbs) {
            if (total <= MAX_DISK_BYTES) break;
            long len = f.length();
            if (f.delete()) {
                total -= len;
                removed++;
            }
        }
        Log.i(TAG, "trimmed thumbs removed=" + removed + " remainBytes=" + total);
    }

    private static void releaseQuiet(MediaMetadataRetriever r) {
        try {
            r.release();
        } catch (Exception ignored) {
        }
    }

    private static String md5(String s) {
        try {
            MessageDigest md = MessageDigest.getInstance("MD5");
            byte[] d = md.digest(s.getBytes("UTF-8"));
            StringBuilder sb = new StringBuilder(d.length * 2);
            for (byte b : d) sb.append(String.format(Locale.US, "%02x", b));
            return sb.toString();
        } catch (Exception e) {
            return Integer.toHexString(s.hashCode());
        }
    }
}
