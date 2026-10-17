package com.vrcam.osvplayer;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Still VR180 photos. SMB opens the current file, then prefetches the next five.
 */
final class PhotoSession {
    private static final String TAG = "OsvPhoto";
    private static final int PREFETCH = 5;
    private static final int MAX_EDGE = 8192;

    private static final ExecutorService EXEC = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "osv-photo");
        t.setPriority(Thread.NORM_PRIORITY - 1);
        return t;
    });

    private static final Map<String, byte[]> CACHE = new LinkedHashMap<>(8, 0.75f, true);
    private static final AtomicInteger GEN = new AtomicInteger();

    private PhotoSession() {}

    static void openCurrent(Context context) {
        final int gen = GEN.incrementAndGet();
        final int index = VrActivity.playQueueIndex;
        EXEC.execute(() -> {
            if (gen != GEN.get()) return;
            show(context, index, gen);
            prefetchAhead(context, index, gen);
        });
    }

    static void shift(Context context, int delta) {
        if (delta == 0) return;
        int next = VrActivity.playQueueIndex + delta;
        if (next < 0 || next >= VrActivity.playQueue.size()) return;
        VrActivity.playQueueIndex = next;
        BrowserEntry entry = VrActivity.playQueue.get(next);
        if (entry != null) VrActivity.videoKey = entry.prefsKey();
        final int gen = GEN.incrementAndGet();
        final int index = next;
        EXEC.execute(() -> {
            if (gen != GEN.get()) return;
            show(context, index, gen);
            prefetchAhead(context, index, gen);
        });
    }

    private static void show(Context context, int index, int gen) {
        if (index < 0 || index >= VrActivity.playQueue.size()) return;
        BrowserEntry entry = VrActivity.playQueue.get(index);
        try {
            byte[] jpeg = load(context, entry);
            if (gen != GEN.get() || jpeg == null) return;
            submit(jpeg);
            trimCache(index);
        } catch (Exception e) {
            Log.w(TAG, "show failed " + entry.name + ": " + e.getMessage());
        }
    }

    private static void prefetchAhead(Context context, int index, int gen) {
        boolean anySmb = false;
        for (int i = 1; i <= PREFETCH; i++) {
            int j = index + i;
            if (j >= VrActivity.playQueue.size()) break;
            if (VrActivity.playQueue.get(j).smb) anySmb = true;
        }
        if (!anySmb) return;
        for (int i = 1; i <= PREFETCH; i++) {
            if (gen != GEN.get()) return;
            int j = index + i;
            if (j >= VrActivity.playQueue.size()) break;
            BrowserEntry entry = VrActivity.playQueue.get(j);
            if (!entry.smb) continue;
            try {
                load(context, entry);
            } catch (Exception e) {
                Log.w(TAG, "prefetch failed " + entry.name + ": " + e.getMessage());
            }
        }
        trimCache(index);
    }

    private static void trimCache(int index) {
        List<String> keep = new ArrayList<>();
        for (int i = index; i <= index + PREFETCH && i < VrActivity.playQueue.size(); i++) {
            if (i < 0) continue;
            keep.add(VrActivity.playQueue.get(i).path);
        }
        synchronized (CACHE) {
            Iterator<String> it = CACHE.keySet().iterator();
            while (it.hasNext()) {
                if (!keep.contains(it.next())) it.remove();
            }
        }
    }

    private static byte[] load(Context context, BrowserEntry entry) throws Exception {
        synchronized (CACHE) {
            byte[] hit = CACHE.get(entry.path);
            if (hit != null) return hit;
        }
        byte[] data = entry.smb ? readSmb(entry) : readLocal(entry.path);
        if (data == null || data.length == 0) return null;
        synchronized (CACHE) {
            CACHE.put(entry.path, data);
        }
        return data;
    }

    private static byte[] readLocal(String path) throws Exception {
        File f = new File(path);
        byte[] data = new byte[(int) f.length()];
        try (FileInputStream in = new FileInputStream(f)) {
            int off = 0;
            while (off < data.length) {
                int n = in.read(data, off, data.length - off);
                if (n < 0) break;
                off += n;
            }
        }
        return data;
    }

    private static byte[] readSmb(BrowserEntry entry) throws Exception {
        LocalRangeProxy.ContentSource src = SmbRepository.get().openContentSource(entry.path);
        try {
            long size = src.length() > 0 ? src.length() : entry.size;
            if (size <= 0 || size > Integer.MAX_VALUE) return null;
            byte[] data = new byte[(int) size];
            byte[] chunk = new byte[1024 * 1024];
            int off = 0;
            while (off < data.length) {
                int want = Math.min(chunk.length, data.length - off);
                int n = src.readAt(off, chunk, 0, want);
                if (n <= 0) break;
                System.arraycopy(chunk, 0, data, off, n);
                off += n;
            }
            if (off < data.length) {
                byte[] trimmed = new byte[off];
                System.arraycopy(data, 0, trimmed, 0, off);
                return trimmed;
            }
            return data;
        } finally {
            try {
                src.close();
            } catch (Exception ignored) {
            }
        }
    }

    private static void submit(byte[] jpeg) {
        BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, bounds);
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return;
        int sample = 1;
        while (bounds.outWidth / sample > MAX_EDGE || bounds.outHeight / sample > MAX_EDGE) {
            sample *= 2;
        }
        BitmapFactory.Options opts = new BitmapFactory.Options();
        opts.inSampleSize = sample;
        opts.inPreferredConfig = Bitmap.Config.ARGB_8888;
        Bitmap bmp = BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, opts);
        if (bmp == null) return;
        try {
            int w = bmp.getWidth();
            int h = bmp.getHeight();
            // Authoritative for browse next/prev: switch SBS ERP vs flat 2D by aspect.
            VrActivity.videoMode = Mp4Probe.modeForAspect(w, h);
            ByteBuffer buf = ByteBuffer.allocateDirect(w * h * 4);
            bmp.copyPixelsToBuffer(buf);
            buf.rewind();
            VrActivity.nativeSubmitStillImage(w, h, buf);
            Log.i(TAG, "photo " + w + "x" + h + " mode=" + VrActivity.videoMode);
        } finally {
            bmp.recycle();
        }
    }

    /** Browser thumbnail: left-eye center crop is applied by {@link ThumbnailCache}. */
    static Bitmap decodeThumb(byte[] jpeg) {
        if (jpeg == null || jpeg.length == 0) return null;
        BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, bounds);
        int sample = 1;
        int max = Math.max(bounds.outWidth, bounds.outHeight);
        while (max / sample > 1024) sample *= 2;
        BitmapFactory.Options opts = new BitmapFactory.Options();
        opts.inSampleSize = Math.max(1, sample);
        opts.inPreferredConfig = Bitmap.Config.ARGB_8888;
        return BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, opts);
    }
}
