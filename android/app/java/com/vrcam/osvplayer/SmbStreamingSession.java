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
 * Prefetch is measured in media seconds (file size / duration):
 * keep filling while fewer than 10s remain ahead of the demuxer, up to 20s.
 * Startup and seek still show the current frame as soon as that picture's
 * bytes are in; further reads wait until 10s is buffered so playback does not
 * hitch on the next keyframe. Already-decoded frames keep moving until then.
 */
public final class SmbStreamingSession {
    private static final String TAG = "OsvSmbStream";
    /**
     * Blocks to have contiguous at the playhead before handing the FD over.
     * One block is enough to open; the player shows the first picture from the
     * keyframe read while the 10s cushion keeps filling.
     */
    private static final int INITIAL_BUFFER_BLOCKS = 1;
    /** Resume playback after a cache-end pause once this much media is ahead. */
    private static final double RESUME_AHEAD_SEC = 10.0;
    /** Keep prefetching up to this much media ahead, then idle until under 10s. */
    private static final double TARGET_AHEAD_SEC = 20.0;
    /**
     * Stop demuxer reads once the cached run past the read cursor is shorter than
     * this. A keyframe is ~2MB; 0.8s of this bitrate is well above that, so the
     * read never blocks inside SMB. 0.4s measured from the on-screen position was
     * too late: the extractor sits on the cache edge while the picture still has
     * ~1–2s queued, and each keyframe hitch looked like a stutter every couple seconds.
     */
    private static final double CACHE_END_SEC = 0.8;
    /** Used only until the player reports duration (~40 Mbps). */
    private static final double FALLBACK_BYTES_PER_SEC = 5.0 * 1024 * 1024;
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
    /** End offset of the latest sequential demuxer read (not moov probes). */
    private final AtomicLong readFrontier = new AtomicLong(0);
    private final AtomicLong playbackUs = new AtomicLong(0);
    private final AtomicLong mediaDurationUs = new AtomicLong(0);
    private final AtomicBoolean prefetchRunning = new AtomicBoolean(false);
    /** True while topping the cushion back up to {@link #TARGET_AHEAD_SEC}. */
    private final AtomicBoolean fillingToTarget = new AtomicBoolean(true);
    /** True while the picture is held (startup cushion or playback reached cache end). */
    private final AtomicBoolean rebufferHold = new AtomicBoolean(true);
    /** False until the first 10s are buffered, so playback does not start into a hole. */
    private final AtomicBoolean playbackPrimed = new AtomicBoolean(false);
    /**
     * {@code size * time / duration} is not the keyframe. After a seek the decoder's
     * real read sets this correction so the cushion covers the picture, not a second
     * window further along the file.
     */
    private final AtomicLong byteCorrection = new AtomicLong(0);
    private final AtomicBoolean correctionKnown = new AtomicBoolean(false);
    /** Seek: fetch only the picture until that read lands, then one cushion. */
    private final AtomicBoolean pictureFirst = new AtomicBoolean(false);
    private final AtomicBoolean snapConfirmed = new AtomicBoolean(true);
    private volatile long snapWaitSinceNs;
    /** Blocks to pull for the seek picture before the 10s cushion (~one keyframe). */
    private static final int PICTURE_FIRST_BLOCKS = 8;
    private long lastStatusLogNs;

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

    /** Player learned the clip length; switches the cushion from fallback bitrate to real time. */
    public static void setMediaDurationUs(long us) {
        SmbStreamingSession s = sCurrent;
        if (s == null || us <= 0) return;
        long prev = s.mediaDurationUs.getAndSet(us);
        if (prev != us) {
            Log.i(TAG, "media durationUs=" + us + " bytesPerSec=" + (long) s.bytesPerSecond());
        }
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

    /**
     * How hard OSV IMU side-reads may push.
     * 0 = the 20s cushion is full (prefetch is idle). 1 = at least 10s ahead, read slowly.
     * 2 = pause so the picture can fill.
     */
    public static int sideIoPace() {
        SmbStreamingSession s;
        synchronized (SmbStreamingSession.class) {
            s = sCurrent;
        }
        if (s == null || s.closed) return 0;
        if (!s.playbackPrimed.get() || s.rebufferHold.get()) return 2;
        if (s.aheadSatisfiedFrom(s.playbackByte(), TARGET_AHEAD_SEC)) return 0;
        if (s.aheadSatisfiedFrom(s.playbackByte(), RESUME_AHEAD_SEC)) return 1;
        return 2;
    }

    /**
     * Bytes already in the local play cache. -1 if any block in the range is still
     * missing, so the caller falls back to its own SMB read.
     */
    public static int copyIfCached(long offset, byte[] dst, int len) {
        if (dst == null || len <= 0 || offset < 0) return -1;
        SmbStreamingSession s;
        synchronized (SmbStreamingSession.class) {
            s = sCurrent;
        }
        if (s == null || s.closed) return -1;
        return s.copyIfFilled(offset, dst, len);
    }

    private int copyIfFilled(long offset, byte[] dst, int len) {
        if (len > dst.length || offset > size || offset + (long) len > size) return -1;
        if (blockSize <= 0) return -1;
        int first = (int) (offset / blockSize);
        int last = (int) ((offset + (long) len - 1L) / blockSize);
        if (first < 0 || last >= blockCount) return -1;
        synchronized (metaLock) {
            if (closed) return -1;
            for (int i = first; i <= last; i++) {
                if (!filled.get(i)) return -1;
            }
        }
        try {
            int got = 0;
            while (got < len) {
                ByteBuffer bb = ByteBuffer.wrap(dst, got, len - got);
                int n = cacheCh.read(bb, offset + got);
                if (n <= 0) return -1;
                got += n;
            }
            return got;
        } catch (Exception e) {
            return -1;
        }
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
            // Point prefetch at the resume picture before workers start, so the
            // first frame is not stuck behind a download of the file head.
            session.seedResumeHint(context, entry);
            session.startContinuousPrefetch();
            session.warmEndpoints();
            session.awaitInitialBuffer(INITIAL_BUFFER_BLOCKS);
            Log.i(TAG, "streaming " + entry.path + " size=" + size
                    + " block=" + blockSize + " init=" + INITIAL_BUFFER_BLOCKS
                    + " resumeSec=" + (int) RESUME_AHEAD_SEC
                    + " targetSec=" + (int) TARGET_AHEAD_SEC
                    + " workers=" + PREFETCH_WORKERS);
            return fd;
        } catch (Exception e) {
            session.release();
            if (e instanceof IOException) throw (IOException) e;
            throw new IOException(e);
        }
    }

    /**
     * Match {@code VrActivity#getResumePositionUs} so the first prefetch window
     * is the picture we will actually show.
     */
    private void seedResumeHint(Context context, BrowserEntry entry) {
        if (context == null || entry == null) return;
        VideoPrefs.State s = VideoPrefs.load(context, entry.prefsKey());
        if (s == null) return;
        if (s.durationUs > 500_000L) mediaDurationUs.set(s.durationUs);
        long pos = s.positionUs;
        if (pos <= 0 || s.durationUs <= 0) return;
        if (pos >= s.durationUs * 95L / 100L) return;
        if (s.durationUs - pos < 5_000_000L) return;
        playbackUs.set(pos);
        long anchor = playbackAnchorByte();
        playheadOffset.set(anchor);
        readFrontier.set(anchor);
        Log.i(TAG, "seed resume us=" + pos + " byte=" + anchor);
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
     * Block open only until the first playhead block is in, so the player can
     * decode the current picture. The 10s cushion keeps filling in the background
     * and still gates continuous playback. HUD stays on buffering until then.
     */
    private void awaitInitialBuffer(int blocks) {
        int need = Math.min(Math.max(1, blocks), blockCount);
        fillingToTarget.set(true);
        sBuffering.set(true);
        sLastFetchNs = System.nanoTime();
        publishHud();
        Log.i(TAG, "initial buffer target=" + need + " blocks from " + playheadOffset.get());
        long deadline = System.nanoTime() + 120_000_000_000L;
        while (!closed) {
            int have = contiguousAheadBlocks(need);
            if (have >= need) break;
            int bi = (int) (playheadOffset.get() / blockSize) + have;
            if (bi < 0 || bi >= blockCount) break;
            try {
                ensureBlock(bi, true);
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
        long anchor = playbackAnchorByte();
        boolean cushion = aheadSatisfiedFrom(anchor, RESUME_AHEAD_SEC)
                || aheadSatisfiedFrom(anchor, 1.0e9);
        if (cushion) {
            playbackPrimed.set(true);
            rebufferHold.set(false);
            sBuffering.set(false);
        }
        publishHud();
        Log.i(TAG, "initial buffer have=" + contiguousAheadBlocks(need) + "/" + need
                + " cushion=" + cushion);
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
                    Thread.sleep(rebufferHold.get() ? 8 : 30);
                    continue;
                }
                ensureBlock(bi, false);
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

    private double bytesPerSecond() {
        long durUs = mediaDurationUs.get();
        if (durUs > 500_000L && size > 0) {
            return size * 1_000_000.0 / (double) durUs;
        }
        return FALLBACK_BYTES_PER_SEC;
    }

    private long bytesForSeconds(double sec) {
        return (long) Math.ceil(bytesPerSecond() * Math.max(0, sec));
    }

    /**
     * Byte offset of the frame on screen. Prefetch and the 10s/20s cushion are
     * measured from here, not from the demuxer read cursor (that runs ahead and
     * made playback look like it hit the cache end after a second or two).
     */
    private long playbackAnchorByte() {
        long dur = mediaDurationUs.get();
        long pos = playbackUs.get();
        if (dur > 500_000L && size > 0) {
            if (pos < 0) pos = 0;
            if (pos > dur) pos = dur;
            return (long) ((double) size * ((double) pos / (double) dur));
        }
        return 0;
    }

    /** Estimate plus the correction learned from the decoder's real read. */
    private long playbackByte() {
        long b = playbackAnchorByte() + byteCorrection.get();
        if (b < 0) return 0;
        if (b > size) return size;
        return b;
    }

    /**
     * Point prefetch at the bytes the decoder actually asked for. A seek that only
     * followed {@code size * time / duration} downloaded one 10s window, then a
     * second window once the real keyframe offset showed up.
     */
    private void noteDecoderSnap(long offset, int want) {
        if (want < 32 * 1024 || offset < 0 || offset >= size) return;
        if (offset >= size - 8L * blockSize && offset > 32L * blockSize) return;
        // Steady playback and the first open must not move the window.
        // Seek sets pictureFirst before the extractor touches the new keyframe.
        if (!pictureFirst.get() && snapConfirmed.get()) return;
        long estimate = playbackAnchorByte();
        long predicted = playbackByte();
        long slack = Math.max(4L * blockSize, bytesForSeconds(2));
        boolean far = Math.abs(offset - predicted) > slack;
        if (snapConfirmed.get() && !far) return;
        long block = (offset / blockSize) * (long) blockSize;
        byteCorrection.set(block - estimate);
        correctionKnown.set(true);
        snapConfirmed.set(true);
        pictureFirst.set(true);
        readFrontier.set(block);
        playheadOffset.set(block);
        fillingToTarget.set(true);
        Log.i(TAG, "snap byte=" + block + " correction=" + byteCorrection.get()
                + " estimate=" + estimate);
    }

    private long contiguousAheadBytesFrom(long head) {
        if (head < 0) head = 0;
        if (head >= size) return 0;
        int start = (int) (head / blockSize);
        int n = 0;
        synchronized (metaLock) {
            for (int bi = start; bi < blockCount; bi++) {
                if (!filled.get(bi)) break;
                n++;
            }
        }
        if (n <= 0) return 0;
        long end = Math.min(size, (long) (start + n) * blockSize);
        return Math.max(0, end - head);
    }

    private double aheadSecondsFrom(long head) {
        double bps = bytesPerSecond();
        if (bps < 1) return 0;
        return contiguousAheadBytesFrom(head) / bps;
    }

    /** True when contiguous cache covers {@code seconds} from {@code head}, or the rest of the file. */
    private boolean aheadSatisfiedFrom(long head, double seconds) {
        long remain = Math.max(0, size - Math.max(0, head));
        if (remain <= blockSize) return true;
        long need = Math.min(remain, bytesForSeconds(seconds));
        return contiguousAheadBytesFrom(head) >= need;
    }

    /**
     * Byte the demuxer will read next, when that cursor is still in the playback
     * neighborhood. Moov/index probes far from the picture are ignored so they
     * cannot drag the cushion to EOF.
     */
    private long demandHead() {
        long play = playbackByte();
        long read = readFrontier.get();
        if (read <= 0) return play;
        long slack = Math.max(8L * blockSize, bytesForSeconds(8));
        if (read < play - slack || read > play + slack) return play;
        return read;
    }

    /**
     * First byte the prefetch window must cover (picture and demuxer).
     * Step back ~2s so the keyframe before a seek point is already downloading
     * when the decoder asks for the first picture.
     */
    private long prefetchFrom() {
        long play = playbackByte();
        long demand = demandHead();
        long from = Math.min(play, demand);
        long back = bytesForSeconds(2);
        if (from > back) from -= back;
        else from = 0;
        return from;
    }

    /**
     * Called from the decoder thread with the current media position.
     * @return true when continuous reads must wait (startup cushion, or the read
     *         cursor has reached the cache end and 10s is not buffered yet).
     *         The player may still pull and show the single current frame.
     */
    public static boolean pollPlayback(long positionUs) {
        SmbStreamingSession s = sCurrent;
        if (s == null || s.closed) return false;
        if (positionUs >= 0) {
            long prev = s.playbackUs.getAndSet(positionUs);
            // Seek / resume: the old read cursor is a different part of the file.
            long delta = positionUs - prev;
            // Ignore the sync-sample pullback (picture PTS is up to a GOP before the
            // bar). Treating that as another seek restarted the 10s download.
            boolean keyframePullback = s.pictureFirst.get() && delta < 0 && -delta < 8_000_000L;
            if (!keyframePullback && (delta > 400_000L || delta < -400_000L)) {
                s.pictureFirst.set(true);
                s.fillingToTarget.set(true);
                if (!s.correctionKnown.get()) {
                    // Decoder must read the real keyframe before workers fill a guess.
                    s.snapConfirmed.set(false);
                    s.snapWaitSinceNs = System.nanoTime();
                } else {
                    s.snapConfirmed.set(true);
                    long at = s.playbackByte();
                    s.readFrontier.set(at);
                    s.playheadOffset.set(at);
                }
            }
        }
        return s.refreshHold();
    }

    private boolean refreshHold() {
        long anchor = playbackByte();
        long demand = demandHead();
        boolean restCached = aheadSatisfiedFrom(demand, 1.0e9);
        double ahead = aheadSecondsFrom(demand);
        double playAhead = aheadSecondsFrom(anchor);
        long now = System.nanoTime();
        if (now - lastStatusLogNs > 2_000_000_000L) {
            lastStatusLogNs = now;
            Log.i(TAG, "buf readAheadSec=" + String.format(java.util.Locale.US, "%.1f", ahead)
                    + " playAheadSec=" + String.format(java.util.Locale.US, "%.1f", playAhead)
                    + " held=" + rebufferHold.get()
                    + " primed=" + playbackPrimed.get()
                    + " posUs=" + playbackUs.get()
                    + " bps=" + (long) bytesPerSecond());
        }
        if (!playbackPrimed.get()) {
            boolean primeRest = aheadSatisfiedFrom(anchor, 1.0e9);
            if (aheadSatisfiedFrom(anchor, RESUME_AHEAD_SEC) || primeRest) {
                playbackPrimed.set(true);
                rebufferHold.set(false);
                sBuffering.set(false);
                publishHud();
                Log.i(TAG, "prime ready, start playback aheadSec="
                        + String.format(java.util.Locale.US, "%.1f", aheadSecondsFrom(anchor)));
                return false;
            }
            rebufferHold.set(true);
            fillingToTarget.set(true);
            if (!sBuffering.get()) {
                sBuffering.set(true);
                publishHud();
            }
            return true;
        }
        if (rebufferHold.get()) {
            if (aheadSatisfiedFrom(demand, RESUME_AHEAD_SEC) || restCached) {
                rebufferHold.set(false);
                sBuffering.set(false);
                publishHud();
                Log.i(TAG, "resume playback readAheadSec="
                        + String.format(java.util.Locale.US, "%.1f", ahead));
                return false;
            }
            return true;
        }
        // Demuxer is about to fall off the cached run. Stop reads (do not download
        // on the decoder thread) and rebuild a 10s cushion.
        if (!restCached && ahead < CACHE_END_SEC) {
            rebufferHold.set(true);
            fillingToTarget.set(true);
            sBuffering.set(true);
            publishHud();
            Log.i(TAG, "cache end → hold until " + (int) RESUME_AHEAD_SEC
                    + "s readAheadSec=" + String.format(java.util.Locale.US, "%.1f", ahead)
                    + " playAheadSec=" + String.format(java.util.Locale.US, "%.1f", playAhead));
            return true;
        }
        return false;
    }

    /**
     * Next hole in the 20s window ahead of the demuxer (and the picture).
     * Below 10s (or already topping up): keep filling until 20s.
     * At or above 20s: stop until the read cursor falls back under 10s.
     */
    private int claimNextPrefetchBlock() {
        if (pictureFirst.get() && !snapConfirmed.get()) {
            if (System.nanoTime() - snapWaitSinceNs < 1_500_000_000L) return -1;
            snapConfirmed.set(true);
            long at = playbackByte();
            readFrontier.set(at);
            playheadOffset.set(at);
            Log.i(TAG, "snap wait elapsed, prefetch estimate byte=" + at);
        }
        if (pictureFirst.get()) {
            long origin = playbackByte();
            int picStart = (int) (origin / blockSize);
            if (picStart > 0) picStart--;
            int picLimit = Math.min(blockCount, picStart + PICTURE_FIRST_BLOCKS);
            for (int bi = picStart; bi < picLimit; bi++) {
                synchronized (metaLock) {
                    if (filled.get(bi)) continue;
                }
                if (inflight.containsKey(bi)) continue;
                return bi;
            }
            pictureFirst.set(false);
            Log.i(TAG, "picture bytes ready, one cushion from " + origin);
        }
        long from = prefetchFrom();
        long cover = Math.max(playbackByte(), demandHead());
        int start = Math.max(0, (int) (from / blockSize));
        if (aheadSatisfiedFrom(cover, TARGET_AHEAD_SEC)) {
            fillingToTarget.set(false);
            return -1;
        }
        if (!aheadSatisfiedFrom(cover, RESUME_AHEAD_SEC)) {
            fillingToTarget.set(true);
        } else if (!fillingToTarget.get()) {
            return -1;
        }
        long limitOff = Math.min(size, cover + bytesForSeconds(TARGET_AHEAD_SEC) + blockSize);
        int limit = (int) ((limitOff + blockSize - 1) / blockSize);
        limit = Math.min(blockCount, Math.max(start + 1, limit));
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

    private void ensureBlock(int blockIndex, boolean playerWait) throws IOException {
        synchronized (metaLock) {
            if (closed) throw new IOException("closed");
            if (filled.get(blockIndex)) return;
        }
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
            noteReadFrontier(offset, readSize);
            return;
        }
        // Large jump: only follow bulky sequential reads (not tiny A/V peeks)
        if (readSize >= 256 * 1024) {
            playheadOffset.set(offset);
            noteReadFrontier(offset, readSize);
            fillingToTarget.set(true);
        }
    }

    /** High-water of sequential sample reads. The 10s/20s cushion is measured from here. */
    private void noteReadFrontier(long offset, int readSize) {
        if (pictureFirst.get()) return;
        long end = offset + Math.max(0, readSize);
        long play = playbackByte();
        long slack = Math.max(8L * blockSize, bytesForSeconds(8));
        long prev = readFrontier.get();
        boolean nearPlay = Math.abs(offset - play) <= slack;
        boolean nearPrev = prev > 0 && Math.abs(offset - prev) <= slack;
        if (!nearPlay && !nearPrev) return;
        while (true) {
            long cur = readFrontier.get();
            if (end <= cur) return;
            if (readFrontier.compareAndSet(cur, end)) return;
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
                noteDecoderSnap(offset, want);
                notePlayhead(offset, want);
                // Fetch only the bytes this read needs. The player stops calling in
                // before the cursor reaches the cache end, so this is a miss and
                // would hitch the picture for one SMB round trip.
                if (ensureRange(offset, want)) {
                    Log.i(TAG, "player read miss off=" + offset + " len=" + want);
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
