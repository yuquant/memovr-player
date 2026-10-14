package com.vrcam.osvplayer;

import android.content.Context;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.os.ProxyFileDescriptorCallback;
import android.os.storage.StorageManager;
import android.system.ErrnoException;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Instant SMB play via {@link StorageManager#openProxyFileDescriptor}.
 * Prefetch runs in parallel to use multi-pipe SMB when available.
 */
public final class SmbStreamingSession {
    private static final String TAG = "OsvSmbStream";
    /** Prefetch blocks ahead (~24–192MB depending on block size). */
    private static final int PREFETCH_BLOCKS = 24;
    private static final int PREFETCH_PARALLEL = 3;

    private static SmbStreamingSession sCurrent;

    private final LocalRangeProxy.ContentSource source;
    private final RandomAccessFile cache;
    private final BitSet filled;
    private final ConcurrentHashMap<Integer, Object> inflight = new ConcurrentHashMap<>();
    private final int blockSize;
    private final int blockCount;
    private final long size;
    private final Object lock = new Object();
    private final HandlerThread callbackThread;
    private final HandlerThread prefetchThread;
    private final Handler prefetchHandler;
    private final ExecutorService prefetchPool;
    private final File cacheFile;
    private final SmbPlayCache playCache;
    private ParcelFileDescriptor proxyPfd;
    private volatile boolean closed;
    private volatile long lastReadOffset;

    private SmbStreamingSession(LocalRangeProxy.ContentSource source, File cacheFile,
                                long size, SmbPlayCache playCache, int blockSize) throws IOException {
        this.source = source;
        this.cacheFile = cacheFile;
        this.size = size;
        this.playCache = playCache;
        this.blockSize = blockSize;
        File parent = cacheFile.getParentFile();
        if (parent != null && !parent.exists()) parent.mkdirs();
        File ok = playCache.okMarker(cacheFile);
        if (ok.exists() && (!cacheFile.exists() || cacheFile.length() != size)) {
            //noinspection ResultOfMethodCallIgnored
            ok.delete();
        }
        this.cache = new RandomAccessFile(cacheFile, "rw");
        // Do not setLength(fullSize): preallocating multi‑GB files can hang on Quest storage.
        this.blockCount = (int) ((size + blockSize - 1L) / blockSize);
        this.filled = new BitSet(blockCount);
        if (playCache.okMarker(cacheFile).exists() && cacheFile.length() == size) {
            filled.set(0, blockCount);
        }
        callbackThread = new HandlerThread("osv-smb-fd");
        callbackThread.start();
        prefetchThread = new HandlerThread("osv-smb-prefetch");
        prefetchThread.start();
        prefetchHandler = new Handler(prefetchThread.getLooper());
        prefetchPool = Executors.newFixedThreadPool(PREFETCH_PARALLEL, r -> {
            Thread t = new Thread(r, "osv-smb-pf-w");
            t.setDaemon(true);
            return t;
        });
    }

    private static final AtomicBoolean sBuffering = new AtomicBoolean(false);
    private static final AtomicInteger sSpeedX100 = new AtomicInteger(0);
    private static volatile long sWindowStartNs;
    private static volatile long sWindowBytes;
    private static volatile long sLastFetchNs;

    public static boolean isBuffering() {
        if (!sBuffering.get()) return false;
        long age = System.nanoTime() - sLastFetchNs;
        // Keep HUD up briefly after the last network chunk (stall may span block boundaries)
        if (age < 800_000_000L) return true;
        sBuffering.set(false);
        publishHud();
        return false;
    }

    public static float getSpeedMBps() {
        return sSpeedX100.get() / 100.f;
    }

    private static volatile android.content.Context sAppCtx;

    private static void publishHud() {
        android.content.Context ctx = sAppCtx;
        if (ctx == null) return;
        try {
            ctx.getApplicationContext()
                    .getSharedPreferences("osv_hud", android.content.Context.MODE_PRIVATE)
                    .edit()
                    .putBoolean("buf", sBuffering.get())
                    .putFloat("mbps", sSpeedX100.get() / 100.f)
                    .apply();
        } catch (Exception ignored) {
        }
    }

    /** Mark decoder stall so the VR overlay shows even while waiting on prefetch. */
    private static void markPlayerStall() {
        sBuffering.set(true);
        sLastFetchNs = System.nanoTime();
        publishHud();
    }

    private static void noteNetworkFetch(int bytes, boolean playerWait) {
        if (bytes <= 0) return;
        long now = System.nanoTime();
        sLastFetchNs = now;
        // Update speed for any network traffic; show HUD when decoder is waiting
        if (playerWait) sBuffering.set(true);
        if (sWindowStartNs == 0 || now - sWindowStartNs > 500_000_000L) {
            if (sWindowStartNs > 0 && now > sWindowStartNs) {
                double sec = (now - sWindowStartNs) / 1e9;
                if (sec > 0.05) {
                    double mbps = (sWindowBytes / (1024.0 * 1024.0)) / sec;
                    sSpeedX100.set((int) Math.round(mbps * 100.0));
                }
            }
            sWindowStartNs = now;
            sWindowBytes = bytes;
        } else {
            sWindowBytes += bytes;
            double sec = (now - sWindowStartNs) / 1e9;
            if (sec >= 0.15) {
                double mbps = (sWindowBytes / (1024.0 * 1024.0)) / sec;
                sSpeedX100.set((int) Math.round(mbps * 100.0));
            }
        }
        publishHud();
    }

    public static synchronized void releaseCurrent() {
        if (sCurrent != null) {
            sCurrent.release();
            sCurrent = null;
        }
        sBuffering.set(false);
        sSpeedX100.set(0);
        sWindowStartNs = 0;
        sWindowBytes = 0;
        publishHud();
    }

    /** Returns a native fd for the player; keep session alive until {@link #releaseCurrent()}. */
    public static synchronized int start(Context context, BrowserEntry entry, SmbPlayCache playCache)
            throws IOException {
        if (context != null) {
            sAppCtx = context.getApplicationContext();
        }
        releaseCurrent();
        Log.i(TAG, "opening stream for " + entry.path);
        LocalRangeProxy.ContentSource src = SmbRepository.get().openContentSource(entry.path, true);
        long size = src.length();
        if (size <= 0) size = entry.size;
        if (size <= 0) {
            src.close();
            throw new IOException("SMB 文件大小未知");
        }
        int negotiated = SmbRepository.get().getMaxReadSize();
        int blockSize = negotiated;
        if (blockSize < 1024 * 1024) blockSize = 1024 * 1024;
        if (blockSize > 8 * 1024 * 1024) blockSize = 8 * 1024 * 1024;
        blockSize = (blockSize / (256 * 1024)) * (256 * 1024);
        if (blockSize < 1024 * 1024) blockSize = 1024 * 1024;

        File cacheFile = playCache.resolve(entry);
        SmbStreamingSession session = new SmbStreamingSession(src, cacheFile, size, playCache, blockSize);
        try {
            StorageManager sm = context.getSystemService(StorageManager.class);
            if (sm == null) throw new IOException("StorageManager 不可用");
            Handler cbHandler = new Handler(session.callbackThread.getLooper());
            session.proxyPfd = sm.openProxyFileDescriptor(
                    ParcelFileDescriptor.MODE_READ_ONLY,
                    session.new Callback(),
                    cbHandler);
            ParcelFileDescriptor dup = session.proxyPfd.dup();
            int fd = dup.detachFd();
            sCurrent = session;
            session.schedulePrefetch(0);
            Log.i(TAG, "streaming " + entry.path + " size=" + size
                    + " block=" + blockSize + " prefetchBlocks=" + PREFETCH_BLOCKS);
            return fd;
        } catch (Exception e) {
            session.release();
            if (e instanceof IOException) throw (IOException) e;
            throw new IOException(e);
        }
    }

    private void schedulePrefetch(long fromOffset) {
        if (closed) return;
        prefetchHandler.removeCallbacksAndMessages(null);
        prefetchHandler.post(() -> prefetchFrom(fromOffset));
    }

    private int parallelDegree() {
        if (source instanceof SmbRepository.MultiplexSource) {
            return Math.max(1, Math.min(PREFETCH_PARALLEL,
                    ((SmbRepository.MultiplexSource) source).pipeCount()));
        }
        return 1;
    }

    private void prefetchFrom(long fromOffset) {
        if (closed) return;
        try {
            long offset = Math.max(0, fromOffset);
            int planned = 0;
            while (!closed && planned < PREFETCH_BLOCKS && offset < size) {
                int parallel = parallelDegree();
                List<Integer> batch = new ArrayList<>(parallel);
                while (batch.size() < parallel && planned < PREFETCH_BLOCKS && offset < size) {
                    int bi = (int) (offset / blockSize);
                    if (bi >= blockCount) break;
                    offset = (long) (bi + 1) * blockSize;
                    boolean need;
                    synchronized (lock) {
                        need = !filled.get(bi);
                    }
                    if (!need || inflight.containsKey(bi)) continue;
                    batch.add(bi);
                    planned++;
                }
                if (batch.isEmpty()) break;
                if (batch.size() == 1) {
                    ensureBlock(batch.get(0), false);
                } else {
                    CountDownLatch latch = new CountDownLatch(batch.size());
                    for (int bi : batch) {
                        final int blockIndex = bi;
                        prefetchPool.execute(() -> {
                            try {
                                if (!closed) ensureBlock(blockIndex, false);
                            } catch (Exception e) {
                                Log.w(TAG, "prefetch block " + blockIndex + ": " + e.getMessage());
                            } finally {
                                latch.countDown();
                            }
                        });
                    }
                    if (!latch.await(90, TimeUnit.SECONDS)) {
                        Log.w(TAG, "prefetch batch timeout");
                    }
                }
            }
            if (closed) return;
            long ahead = lastReadOffset + (long) PREFETCH_BLOCKS * blockSize / 2;
            long next = Math.max(ahead, fromOffset + (long) PREFETCH_BLOCKS * blockSize / 2);
            if (next < size) {
                final long cont = next;
                boolean needMore;
                synchronized (lock) {
                    needMore = filled.cardinality() < blockCount;
                }
                if (needMore) {
                    prefetchHandler.post(() -> prefetchFrom(cont));
                }
            } else {
                maybeMarkComplete();
            }
        } catch (Exception e) {
            Log.w(TAG, "prefetch: " + e.getMessage());
        }
    }

    /**
     * @param playerWait true when the decoder is blocked on this read — show buffer HUD.
     */
    private void ensureBlock(int blockIndex, boolean playerWait) throws IOException {
        synchronized (lock) {
            if (closed) throw new IOException("closed");
            if (filled.get(blockIndex)) return;
        }
        // Decoder stall: show speed overlay immediately (even if prefetch owns the fetch)
        if (playerWait) markPlayerStall();

        Object gate = new Object();
        Object existing = inflight.putIfAbsent(blockIndex, gate);
        if (existing != null) {
            synchronized (existing) {
                long deadline = System.nanoTime() + 90_000_000_000L;
                while (true) {
                    synchronized (lock) {
                        if (filled.get(blockIndex) || closed) return;
                    }
                    if (!inflight.containsKey(blockIndex)) break;
                    if (playerWait) markPlayerStall();
                    long remainMs = (deadline - System.nanoTime()) / 1_000_000L;
                    if (remainMs <= 0) break;
                    try {
                        existing.wait(Math.min(250L, remainMs));
                    } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        throw new IOException("interrupted");
                    }
                }
            }
            synchronized (lock) {
                if (filled.get(blockIndex)) return;
                if (closed) throw new IOException("closed");
            }
            existing = inflight.putIfAbsent(blockIndex, gate);
            if (existing != null && existing != gate) {
                ensureBlock(blockIndex, playerWait);
                return;
            }
        }
        try {
            if (closed) return;
            long offset = (long) blockIndex * blockSize;
            int len = (int) Math.min(blockSize, size - offset);
            byte[] buf = new byte[len];
            int got = 0;
            while (got < len) {
                if (closed) return;
                int n = source.readAt(offset + got, buf, got, len - got);
                if (n <= 0) throw new IOException("SMB EOF at " + (offset + got));
                got += n;
                // Incremental speed so HUD updates during a long 4–8MB block fetch
                noteNetworkFetch(n, playerWait);
            }
            synchronized (lock) {
                if (closed) return;
                cache.seek(offset);
                cache.write(buf, 0, len);
                filled.set(blockIndex);
            }
            maybeMarkComplete();
        } catch (IOException e) {
            if (!closed) throw e;
        } finally {
            Object g = inflight.remove(blockIndex);
            if (g != null) {
                synchronized (g) {
                    g.notifyAll();
                }
            }
        }
    }

    private void maybeMarkComplete() {
        synchronized (lock) {
            if (closed) return;
            if (filled.cardinality() >= blockCount) {
                playCache.markReady(cacheFile);
            }
        }
    }

    private void ensureRange(long offset, int length) throws IOException {
        if (length <= 0 || offset >= size) return;
        long end = Math.min(size, offset + length);
        int first = (int) (offset / blockSize);
        int last = (int) ((end - 1) / blockSize);
        for (int i = first; i <= last; i++) {
            boolean need;
            synchronized (lock) {
                need = !filled.get(i);
            }
            ensureBlock(i, need);
        }
        schedulePrefetch(end);
    }

    private final class Callback extends ProxyFileDescriptorCallback {
        @Override
        public long onGetSize() throws ErrnoException {
            return size;
        }

        @Override
        public int onRead(long offset, int size, byte[] data) throws ErrnoException {
            try {
                if (closed) throw new IOException("closed");
                if (offset >= SmbStreamingSession.this.size) return 0;
                int want = (int) Math.min(size, SmbStreamingSession.this.size - offset);
                lastReadOffset = offset;
                ensureRange(offset, want);
                synchronized (lock) {
                    cache.seek(offset);
                    int n = cache.read(data, 0, want);
                    return Math.max(n, 0);
                }
            } catch (IOException e) {
                Log.w(TAG, "onRead fail: " + e.getMessage());
                throw new ErrnoException("onRead", OsConstants.EIO);
            }
        }

        @Override
        public void onFsync() throws ErrnoException {}

        @Override
        public void onRelease() {
            Log.i(TAG, "proxy onRelease");
        }
    }

    private void release() {
        closed = true;
        try {
            prefetchHandler.removeCallbacksAndMessages(null);
        } catch (Exception ignored) {
        }
        for (Object g : inflight.values()) {
            synchronized (g) {
                g.notifyAll();
            }
        }
        try {
            prefetchPool.shutdownNow();
            // Wait so workers cannot read after source.close()
            if (!prefetchPool.awaitTermination(2, TimeUnit.SECONDS)) {
                Log.w(TAG, "prefetch pool still busy after shutdown");
            }
        } catch (Exception e) {
            Log.w(TAG, "prefetch shutdown: " + e.getMessage());
        }
        inflight.clear();
        try {
            if (proxyPfd != null) proxyPfd.close();
        } catch (Exception ignored) {
        }
        proxyPfd = null;
        try {
            cache.close();
        } catch (Exception ignored) {
        }
        try {
            source.close();
        } catch (Exception ignored) {
        }
        try {
            callbackThread.quitSafely();
        } catch (Exception ignored) {
        }
        try {
            prefetchThread.quitSafely();
        } catch (Exception ignored) {
        }
        Log.i(TAG, "session released filled=" + filled.cardinality() + "/" + blockCount
                + " block=" + blockSize);
    }
}
