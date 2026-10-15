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
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.BitSet;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Instant SMB play via {@link StorageManager#openProxyFileDescriptor}.
 * Continuous multi-worker prefetch keeps a stable ahead-buffer so playback
 * does not restart the downloader on every MediaExtractor read.
 * On stall, expands the ahead window and holds the player until a cushion
 * is filled so SMB jitter does not cause frequent underruns.
 */
public final class SmbStreamingSession {
    private static final String TAG = "OsvSmbStream";
    /** Contiguous head filled before handing FD to the player (~8MB). */
    private static final int INITIAL_BUFFER_BLOCKS = 8;
    /** Steady-state ahead window (~128MB with 1MB blocks). */
    private static final int PREFETCH_AHEAD_BLOCKS = 128;
    /** After a stall, keep prefetching this far (~256MB). */
    private static final int REBUFFER_AHEAD_BLOCKS = 256;
    /** Contiguous ahead required before leaving rebuffer (~64MB). */
    private static final int REBUFFER_MIN_BLOCKS = 64;
    private static final int PREFETCH_WORKERS = 4;
    /** Prefer 1MB blocks: lower stall latency than 4–8MB chunks. */
    private static final int PREFERRED_BLOCK = 1024 * 1024;

    private static SmbStreamingSession sCurrent;

    private final LocalRangeProxy.ContentSource source;
    private final RandomAccessFile cacheRaf;
    private final FileChannel cacheCh;
    private final BitSet filled;
    private final ConcurrentHashMap<Integer, Object> inflight = new ConcurrentHashMap<>();
    private final int blockSize;
    private final int blockCount;
    private final long size;
    private final Object metaLock = new Object();
    private final HandlerThread callbackThread;
    private final ExecutorService prefetchPool;
    private final File cacheFile;
    private final SmbPlayCache playCache;
    private ParcelFileDescriptor proxyPfd;
    private volatile boolean closed;
    private final AtomicLong playheadOffset = new AtomicLong(0);
    private final AtomicBoolean prefetchRunning = new AtomicBoolean(false);
    /** Dynamic ahead target; raised after stalls. */
    private final AtomicInteger aheadTargetBlocks = new AtomicInteger(PREFETCH_AHEAD_BLOCKS);
    /** True while we hold the player until REBUFFER_MIN_BLOCKS are contiguous ahead. */
    private final AtomicBoolean rebufferHold = new AtomicBoolean(false);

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
        if (!SmbPlayCache.ENABLED) {
            // Debug: ignore any previous download so every open is pure SMB stream.
            if (ok.exists()) {
                //noinspection ResultOfMethodCallIgnored
                ok.delete();
            }
            if (cacheFile.exists()) {
                //noinspection ResultOfMethodCallIgnored
                cacheFile.delete();
            }
        } else if (ok.exists() && (!cacheFile.exists() || cacheFile.length() != size)) {
            //noinspection ResultOfMethodCallIgnored
            ok.delete();
        }
        this.cacheRaf = new RandomAccessFile(cacheFile, "rw");
        this.cacheCh = cacheRaf.getChannel();
        this.blockCount = (int) ((size + blockSize - 1L) / blockSize);
        this.filled = new BitSet(blockCount);
        if (SmbPlayCache.ENABLED && playCache.okMarker(cacheFile).exists() && cacheFile.length() == size) {
            filled.set(0, blockCount);
        }
        callbackThread = new HandlerThread("osv-smb-fd");
        callbackThread.start();
        prefetchPool = Executors.newFixedThreadPool(PREFETCH_WORKERS, r -> {
            Thread t = new Thread(r, "osv-smb-pf");
            t.setDaemon(true);
            t.setPriority(Thread.NORM_PRIORITY + 1);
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

    private void onPlayerStall() {
        int prev = aheadTargetBlocks.get();
        if (prev < REBUFFER_AHEAD_BLOCKS) {
            aheadTargetBlocks.set(REBUFFER_AHEAD_BLOCKS);
            Log.i(TAG, "stall → expand ahead " + prev + "→" + REBUFFER_AHEAD_BLOCKS
                    + " rebufferMin=" + REBUFFER_MIN_BLOCKS);
        }
        rebufferHold.set(true);
        sBuffering.set(true);
        sLastFetchNs = System.nanoTime();
        publishHud();
    }

    private static void noteNetworkFetch(int bytes, boolean playerWait) {
        if (bytes <= 0) return;
        long now = System.nanoTime();
        sLastFetchNs = now;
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

    /** Peek without clearing — VrActivity captures ownership at onCreate. */
    public static SmbStreamingSession peekCurrent() {
        synchronized (SmbStreamingSession.class) {
            return sCurrent;
        }
    }

    /**
     * Detach the active session without closing it. Caller must {@link #releaseSession}
     * the returned instance (sync or on a background thread).
     * Never release via a delayed {@link #releaseCurrent} — that can kill the next video.
     */
    public static SmbStreamingSession detachCurrent() {
        SmbStreamingSession s;
        synchronized (SmbStreamingSession.class) {
            s = sCurrent;
            sCurrent = null;
            sBuffering.set(false);
            sSpeedX100.set(0);
            sWindowStartNs = 0;
            sWindowBytes = 0;
        }
        publishHud();
        return s;
    }

    /** Close a previously detached session (safe if {@code s} is null). */
    public static void releaseSession(SmbStreamingSession s) {
        if (s != null) {
            s.release();
        }
    }

    /**
     * Release {@code owned} only if it is still the active session (or already detached
     * but equal to this instance). Never touches a newer session started for the next video.
     */
    public static void releaseOwned(SmbStreamingSession owned) {
        if (owned == null) return;
        synchronized (SmbStreamingSession.class) {
            if (sCurrent == owned) {
                sCurrent = null;
                sBuffering.set(false);
                sSpeedX100.set(0);
                sWindowStartNs = 0;
                sWindowBytes = 0;
            }
        }
        publishHud();
        releaseSession(owned);
    }

    /**
     * Drop the active session. Clears {@code sCurrent} immediately so the next
     * {@link #start} is never blocked behind a slow SMB/socket teardown.
     */
    public static void releaseCurrent() {
        releaseSession(detachCurrent());
    }

    /** Returns a native fd for the player; keep session alive until {@link #releaseCurrent()}. */
    public static int start(Context context, BrowserEntry entry, SmbPlayCache playCache)
            throws IOException {
        if (context != null) {
            sAppCtx = context.getApplicationContext();
        }
        // Finish previous session before opening (outside class lock — network may stall)
        releaseCurrent();
        Log.i(TAG, "opening stream for " + entry.path);
        LocalRangeProxy.ContentSource src = SmbRepository.get().openContentSource(entry.path, true);
        long size = src.length();
        if (size <= 0) size = entry.size;
        if (size <= 0) {
            src.close();
            throw new IOException("SMB 文件大小未知");
        }
        // 1MB blocks: smoother stalls than multi‑MB chunks; still multi-credit friendly
        int blockSize = PREFERRED_BLOCK;
        int negotiated = SmbRepository.get().getMaxReadSize();
        if (negotiated > 0 && negotiated < blockSize) {
            blockSize = Math.max(256 * 1024, (negotiated / (256 * 1024)) * (256 * 1024));
        }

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
            SmbStreamingSession orphan;
            synchronized (SmbStreamingSession.class) {
                orphan = sCurrent;
                sCurrent = session;
            }
            if (orphan != null) {
                try {
                    orphan.release();
                } catch (Exception ignored) {
                }
            }
            // Workers first, then fill a large initial cushion before play starts
            session.startContinuousPrefetch();
            session.warmEndpoints();
            session.awaitInitialBuffer(INITIAL_BUFFER_BLOCKS);
            Log.i(TAG, "streaming " + entry.path + " size=" + size
                    + " block=" + blockSize + " init=" + INITIAL_BUFFER_BLOCKS
                    + " ahead=" + PREFETCH_AHEAD_BLOCKS
                    + " rebufferAhead=" + REBUFFER_AHEAD_BLOCKS
                    + " rebufferMin=" + REBUFFER_MIN_BLOCKS
                    + " workers=" + PREFETCH_WORKERS);
            return fd;
        } catch (Exception e) {
            session.release();
            if (e instanceof IOException) throw (IOException) e;
            throw new IOException(e);
        }
    }

    /** Fetch tail (moov) + kick head; initial cushion is filled by {@link #awaitInitialBuffer}. */
    private void warmEndpoints() {
        final int tail = Math.min(4, blockCount);
        for (int i = Math.max(0, blockCount - tail); i < blockCount && !closed; i++) {
            try {
                ensureBlock(i, false);
            } catch (Exception e) {
                Log.w(TAG, "warm tail " + i + ": " + e.getMessage());
                break;
            }
        }
    }

    /**
     * Block open until the first {@code blocks} MB are contiguous so playback
     * starts with a real cushion (HUD shows buffering).
     */
    private void awaitInitialBuffer(int blocks) {
        int need = Math.min(Math.max(1, blocks), blockCount);
        playheadOffset.set(0);
        aheadTargetBlocks.set(Math.max(aheadTargetBlocks.get(),
                Math.max(need, PREFETCH_AHEAD_BLOCKS)));
        sBuffering.set(true);
        sLastFetchNs = System.nanoTime();
        publishHud();
        Log.i(TAG, "initial buffer target=" + need + "MB");
        long deadline = System.nanoTime() + 120_000_000_000L;
        while (!closed) {
            int have = contiguousAheadBlocks(need);
            if (have >= need) break;
            try {
                ensureBlock(have, true);
            } catch (Exception e) {
                Log.w(TAG, "initial buffer: " + e.getMessage());
                try {
                    Thread.sleep(40);
                } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
            if (System.nanoTime() > deadline) {
                Log.w(TAG, "initial buffer timeout have=" + contiguousAheadBlocks(need) + "/" + need);
                break;
            }
        }
        rebufferHold.set(false);
        sBuffering.set(false);
        publishHud();
        Log.i(TAG, "initial buffer ready ahead=" + contiguousAheadBlocks(need) + "/" + need);
    }

    /**
     * Steady-state prefetch: workers keep filling from the playhead forward.
     * Does NOT restart on every onRead (that was the main cause of speed jitter).
     */
    private void startContinuousPrefetch() {
        if (!prefetchRunning.compareAndSet(false, true)) return;
        for (int w = 0; w < PREFETCH_WORKERS; w++) {
            prefetchPool.execute(this::prefetchLoop);
        }
    }

    private void prefetchLoop() {
        while (!closed) {
            try {
                int bi = claimNextPrefetchBlock();
                if (bi < 0) {
                    maybeFinishRebuffer();
                    Thread.sleep(rebufferHold.get() ? 8 : 30);
                    continue;
                }
                ensureBlock(bi, false);
                maybeFinishRebuffer();
            } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                return;
            } catch (Exception e) {
                if (!closed) Log.w(TAG, "prefetch: " + e.getMessage());
                try {
                    Thread.sleep(50);
                } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                    return;
                }
            }
        }
    }

    /** Pick the nearest unfilled block within the current ahead window. */
    private int claimNextPrefetchBlock() {
        long head = playheadOffset.get();
        int start = Math.max(0, (int) (head / blockSize));
        int ahead = aheadTargetBlocks.get();
        int limit = Math.min(blockCount, start + ahead);
        for (int bi = start; bi < limit; bi++) {
            synchronized (metaLock) {
                if (filled.get(bi)) continue;
            }
            if (inflight.containsKey(bi)) continue;
            return bi;
        }
        return -1;
    }

    /**
     * Contiguous filled blocks from playhead forward (capped at {@code maxBlocks}).
     */
    private int contiguousAheadBlocks(int maxBlocks) {
        long head = playheadOffset.get();
        int start = Math.max(0, (int) (head / blockSize));
        int limit = Math.min(blockCount, start + Math.max(0, maxBlocks));
        int n = 0;
        synchronized (metaLock) {
            for (int bi = start; bi < limit; bi++) {
                if (!filled.get(bi)) break;
                n++;
            }
        }
        return n;
    }

    private void maybeFinishRebuffer() {
        if (!rebufferHold.get()) return;
        int need = Math.min(REBUFFER_MIN_BLOCKS,
                Math.max(0, blockCount - (int) (playheadOffset.get() / blockSize)));
        if (need <= 0 || contiguousAheadBlocks(need) >= need) {
            if (rebufferHold.compareAndSet(true, false)) {
                Log.i(TAG, "rebuffer cushion ready ahead="
                        + contiguousAheadBlocks(REBUFFER_AHEAD_BLOCKS)
                        + " target=" + aheadTargetBlocks.get());
            }
            sBuffering.set(false);
            publishHud();
        }
    }

    /**
     * After an underrun: hold this {@code onRead} until we have a large contiguous
     * cushion, while workers fill the expanded ahead window. Reduces stutter bursts.
     */
    private void waitForRebufferCushion() throws IOException {
        if (!rebufferHold.get()) return;
        int need = Math.min(REBUFFER_MIN_BLOCKS,
                Math.max(0, blockCount - (int) (playheadOffset.get() / blockSize)));
        if (need <= 0) {
            maybeFinishRebuffer();
            return;
        }
        Log.i(TAG, "rebuffer hold until " + need + "MB ahead (target="
                + aheadTargetBlocks.get() + ")");
        long deadline = System.nanoTime() + 120_000_000_000L;
        while (!closed && rebufferHold.get()) {
            int have = contiguousAheadBlocks(need);
            if (have >= need) {
                maybeFinishRebuffer();
                return;
            }
            long head = playheadOffset.get();
            int start = Math.max(0, (int) (head / blockSize));
            int hole = start + have;
            if (hole < blockCount) {
                ensureBlock(hole, true);
            } else {
                maybeFinishRebuffer();
                return;
            }
            if (System.nanoTime() > deadline) {
                Log.w(TAG, "rebuffer timeout have=" + contiguousAheadBlocks(need) + "/" + need);
                rebufferHold.set(false);
                sBuffering.set(false);
                publishHud();
                return;
            }
        }
    }

    private void ensureBlock(int blockIndex, boolean playerWait) throws IOException {
        synchronized (metaLock) {
            if (closed) throw new IOException("closed");
            if (filled.get(blockIndex)) return;
        }
        if (playerWait) onPlayerStall();

        Object gate = new Object();
        Object existing = inflight.putIfAbsent(blockIndex, gate);
        if (existing != null) {
            synchronized (existing) {
                long deadline = System.nanoTime() + 90_000_000_000L;
                while (true) {
                    synchronized (metaLock) {
                        if (filled.get(blockIndex) || closed) return;
                    }
                    if (!inflight.containsKey(blockIndex)) break;
                    if (playerWait) onPlayerStall();
                    long remainMs = (deadline - System.nanoTime()) / 1_000_000L;
                    if (remainMs <= 0) break;
                    try {
                        existing.wait(Math.min(200L, remainMs));
                    } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        throw new IOException("interrupted");
                    }
                }
            }
            synchronized (metaLock) {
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
                noteNetworkFetch(n, playerWait);
            }
            // Positional write — does not disturb concurrent reads at other offsets
            ByteBuffer bb = ByteBuffer.wrap(buf);
            while (bb.hasRemaining()) {
                cacheCh.write(bb, offset + bb.position());
            }
            synchronized (metaLock) {
                if (closed) return;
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
        synchronized (metaLock) {
            if (closed) return;
            if (filled.cardinality() >= blockCount) {
                playCache.markReady(cacheFile);
            }
        }
    }

    /** @return true if any block had to be fetched from SMB (player underrun). */
    private boolean ensureRange(long offset, int length) throws IOException {
        if (length <= 0 || offset >= size) return false;
        long end = Math.min(size, offset + length);
        int first = (int) (offset / blockSize);
        int last = (int) ((end - 1) / blockSize);
        boolean missed = false;
        for (int i = first; i <= last; i++) {
            boolean need;
            synchronized (metaLock) {
                need = !filled.get(i);
            }
            if (need) missed = true;
            ensureBlock(i, need);
        }
        return missed;
    }

    /**
     * Track playback position for prefetch. Ignore sparse MediaExtractor probes
     * (audio/index/moov) that jump far from the current playhead.
     */
    private void notePlayhead(long offset, int readSize) {
        long prev = playheadOffset.get();
        long delta = offset - prev;
        if (Math.abs(delta) <= 16L * blockSize) {
            playheadOffset.set(offset);
            return;
        }
        // Large jump: only follow bulky sequential reads (not tiny A/V peeks)
        if (readSize >= 256 * 1024) {
            playheadOffset.set(offset);
        }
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
                notePlayhead(offset, want);
                boolean missed = ensureRange(offset, want);
                // Underrun: pause this read until ~64MB cushion is back (HUD buffering)
                if (missed) {
                    waitForRebufferCushion();
                } else {
                    maybeFinishRebuffer();
                }
                ByteBuffer bb = ByteBuffer.wrap(data, 0, want);
                int n = cacheCh.read(bb, offset);
                return Math.max(n, 0);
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
        prefetchRunning.set(false);
        rebufferHold.set(false);
        for (Object g : inflight.values()) {
            synchronized (g) {
                g.notifyAll();
            }
        }
        // 1) Stop ProxyFD callbacks first so onRead/rebuffer cannot keep the session alive
        try {
            if (proxyPfd != null) proxyPfd.close();
        } catch (Exception ignored) {
        }
        proxyPfd = null;
        // 2) Tear down SMB sockets next — unblocks workers stuck in readAt
        try {
            source.close();
        } catch (Exception ignored) {
        }
        // 3) Prefetch pool: brief wait only (never block UI/open for seconds)
        try {
            prefetchPool.shutdownNow();
            if (!prefetchPool.awaitTermination(300, TimeUnit.MILLISECONDS)) {
                Log.w(TAG, "prefetch pool still busy after shutdown");
            }
        } catch (Exception e) {
            Log.w(TAG, "prefetch shutdown: " + e.getMessage());
        }
        inflight.clear();
        try {
            cacheCh.close();
        } catch (Exception ignored) {
        }
        try {
            cacheRaf.close();
        } catch (Exception ignored) {
        }
        try {
            callbackThread.quitSafely();
        } catch (Exception ignored) {
        }
        Log.i(TAG, "session released filled=" + filled.cardinality() + "/" + blockCount
                + " block=" + blockSize);
    }
}
