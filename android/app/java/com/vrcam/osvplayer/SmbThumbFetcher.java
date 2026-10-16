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

import java.io.FileDescriptor;
import java.io.IOException;

/** One-shot SMB thumbnail via ProxyFileDescriptor (independent of play session). */
final class SmbThumbFetcher {
    private static final String TAG = "OsvSmbThumb";

    private SmbThumbFetcher() {}

    static Bitmap fetch(Context context, BrowserEntry entry, SmbPlayCache playCache) {
        if (entry == null || entry.isDir()) return null;
        if (entry.isPhoto()) return fetchJpeg(entry);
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
        } catch (Exception e) {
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

    private static Bitmap fetchJpeg(BrowserEntry entry) {
        LocalRangeProxy.ContentSource src = null;
        try {
            src = SmbRepository.get().openContentSource(entry.path);
            long size = src.length() > 0 ? src.length() : entry.size;
            if (size <= 0 || size > Integer.MAX_VALUE) return null;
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
        } catch (Exception e) {
            Log.w(TAG, "jpeg thumb failed " + entry.path + ": " + e.getMessage());
            return null;
        } finally {
            if (src != null) {
                try {
                    src.close();
                } catch (Exception ignored) {
                }
            }
        }
    }
}
