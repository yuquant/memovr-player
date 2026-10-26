package com.vrcam.osvplayer;

import android.content.Context;
import android.graphics.Bitmap;
import android.media.MediaMetadataRetriever;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.os.ProxyFileDescriptorCallback;
import android.os.storage.StorageManager;
import android.system.ErrnoException;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.Locale;

/** One-shot SMB thumbnail via ProxyFileDescriptor (independent of play session). */
final class SmbThumbFetcher {
    private static final String TAG = "OsvSmbThumb";
    /** Below this, a single heap buffer is fine; above, spill to disk then subsample. */
    private static final long HEAP_THUMB_MAX = 2L * 1024L * 1024L;

    private SmbThumbFetcher() {}

    static Bitmap fetch(Context context, BrowserEntry entry, SmbPlayCache playCache) {
        if (entry == null || entry.isDir()) return null;
        if (entry.isPhoto()) return fetchStill(context, entry);
        if (playCache != null && playCache.isReady(entry)) {
            return ThumbnailCache.extractFile(playCache.resolve(entry).getAbsolutePath());
        }
        if (!SmbRepository.get().isConnected()) return null;

        LocalRangeProxy.ContentSource src = null;
        HandlerThread thread = null;
        ParcelFileDescriptor pfd = null;
        try {
            src = SmbRepository.get().openContentSource(entry.path);
            final LocalRangeProxy.ContentSource source = src;
            final long fileSize = src.length() > 0 ? src.length() : entry.size;
            if (fileSize <= 0) return null;

            thread = new HandlerThread("osv-smb-thumb");
            thread.start();
            Handler handler = new Handler(thread.getLooper());
            StorageManager sm = context.getSystemService(StorageManager.class);
            if (sm == null) return null;

            pfd = sm.openProxyFileDescriptor(
                    ParcelFileDescriptor.MODE_READ_ONLY,
                    new ProxyFileDescriptorCallback() {
                        @Override
                        public long onGetSize() {
                            return fileSize;
                        }

                        @Override
                        public int onRead(long offset, int length, byte[] data) throws ErrnoException {
                            try {
                                if (offset >= fileSize) return 0;
                                int want = (int) Math.min(length, fileSize - offset);
                                want = Math.min(want, data.length);
                                int n = source.readAt(offset, data, 0, want);
                                return Math.max(0, n);
                            } catch (IOException e) {
                                Log.w(TAG, "read: " + e.getMessage());
                                throw new ErrnoException("onRead", OsConstants.EIO);
                            }
                        }

                        @Override
                        public void onFsync() {}

                        @Override
                        public void onRelease() {}
                    },
                    handler);

            return ThumbnailCache.extractFd(pfd.getFileDescriptor());
        } catch (Throwable e) {
            Log.w(TAG, "fetch failed " + entry.path + ": " + e.getMessage());
            return null;
        } finally {
            if (pfd != null) {
                try {
                    pfd.close();
                } catch (Exception ignored) {
                }
            }
            if (src != null) {
                try {
                    src.close();
                } catch (Exception ignored) {
                }
            }
            if (thread != null) {
                thread.quitSafely();
            }
        }
    }

    /**
     * Still JPEG/PNG thumbs. Never allocate a multi‑hundred‑MB byte[] — that OOMs
     * after VR exit when the heap is already tight.
     */
    private static Bitmap fetchStill(Context context, BrowserEntry entry) {
        LocalRangeProxy.ContentSource src = null;
        File tmp = null;
        try {
            src = SmbRepository.get().openContentSource(entry.path);
            long size = src.length() > 0 ? src.length() : entry.size;
            if (size <= 0 || size > Integer.MAX_VALUE) return null;

            if (size <= HEAP_THUMB_MAX) {
                byte[] data = new byte[(int) size];
                byte[] chunk = new byte[256 * 1024];
                int off = 0;
                while (off < data.length) {
                    int want = Math.min(chunk.length, data.length - off);
                    int n = src.readAt(off, chunk, 0, want);
                    if (n <= 0) break;
                    System.arraycopy(chunk, 0, data, off, n);
                    off += n;
                }
                if (off <= 0) return null;
                if (off < data.length) {
                    byte[] trimmed = new byte[off];
                    System.arraycopy(data, 0, trimmed, 0, off);
                    data = trimmed;
                }
                return ThumbnailCache.extractJpegBytes(data);
            }

            File dir = new File(context.getCacheDir(), "smb_thumb");
            if (!dir.isDirectory() && !dir.mkdirs()) return null;
            tmp = File.createTempFile("still_", suffixOf(entry), dir);
            byte[] chunk = new byte[256 * 1024];
            long written = 0;
            try (FileOutputStream fos = new FileOutputStream(tmp)) {
                while (written < size) {
                    int want = (int) Math.min(chunk.length, size - written);
                    int n = src.readAt(written, chunk, 0, want);
                    if (n <= 0) break;
                    fos.write(chunk, 0, n);
                    written += n;
                }
            }
            if (written <= 0) return null;
            return ThumbnailCache.extractStillFile(tmp.getAbsolutePath());
        } catch (Throwable e) {
            Log.w(TAG, "still thumb failed " + entry.path + ": " + e.getMessage());
            return null;
        } finally {
            if (tmp != null) {
                //noinspection ResultOfMethodCallIgnored
                tmp.delete();
            }
            if (src != null) {
                try {
                    src.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    private static String suffixOf(BrowserEntry entry) {
        String name = entry.name != null ? entry.name : entry.path;
        if (name == null) return ".img";
        int slash = Math.max(name.lastIndexOf('/'), name.lastIndexOf('\\'));
        if (slash >= 0 && slash < name.length() - 1) name = name.substring(slash + 1);
        int dot = name.lastIndexOf('.');
        if (dot < 0 || dot >= name.length() - 1) return ".img";
        String s = name.substring(dot).toLowerCase(Locale.US);
        if (s.length() > 8) return ".img";
        return s;
    }
}
