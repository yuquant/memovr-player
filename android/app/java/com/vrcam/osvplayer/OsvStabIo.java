package com.vrcam.osvplayer;

import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;

/**
 * Side reader for the OSV {@code djmd} track. Local files use a second
 * FileChannel. SMB uses its own pipe, never the video ProxyFileDescriptor,
 * so metadata seeks do not move the playback cushion.
 */
final class OsvStabIo {
    private static final String TAG = "OsvStab";

    private final Object lock = new Object();
    private RandomAccessFile raf;
    private FileChannel channel;
    private LocalRangeProxy.ContentSource smb;
    private long length;
    private boolean closed;

    private OsvStabIo() {}

    static OsvStabIo openForCurrentPlayback() throws IOException {
        String key = VrActivity.videoKey != null ? VrActivity.videoKey : "";
        String videoPath = VrActivity.videoPath != null ? VrActivity.videoPath : "";
        if (key.startsWith("smb:")) {
            String body = key.substring(4);
            int bar = body.lastIndexOf('|');
            String smbPath = bar >= 0 ? body.substring(0, bar) : body;
            if (smbPath.isEmpty()) throw new IOException("empty smb path");
            // Four pipes: djmd is one tiny sample per chunk, so the opening
            // window is latency-bound. These are not the video prefetch pipes.
            LocalRangeProxy.ContentSource src = SmbRepository.get().openSideSource(smbPath, 4);
            OsvStabIo io = new OsvStabIo();
            io.smb = src;
            io.length = src.length();
            Log.i(TAG, "smb side reader " + smbPath + " size=" + io.length);
            return io;
        }
        File file = new File(videoPath);
        if (!file.isFile() && key.startsWith("local:")) {
            String body = key.substring("local:".length());
            int bar = body.lastIndexOf('|');
            String path = bar >= 0 ? body.substring(0, bar) : body;
            file = new File(path);
        }
        if (!file.isFile()) throw new IOException("no local osv file");
        OsvStabIo io = new OsvStabIo();
        io.raf = new RandomAccessFile(file, "r");
        io.channel = io.raf.getChannel();
        io.length = io.channel.size();
        Log.i(TAG, "local side reader " + file.getAbsolutePath() + " size=" + io.length);
        return io;
    }

    long length() {
        return length;
    }

    int read(long offset, byte[] dst, int len) throws IOException {
        if (dst == null || len <= 0 || offset < 0) return -1;
        int want = Math.min(len, dst.length);
        LocalRangeProxy.ContentSource src;
        FileChannel ch;
        synchronized (lock) {
            if (closed) return -1;
            src = smb;
            ch = channel;
        }
        if (src != null) return src.readAt(offset, dst, 0, want);
        if (ch == null) return -1;
        ByteBuffer bb = ByteBuffer.wrap(dst, 0, want);
        int n = ch.read(bb, offset);
        return n;
    }

    /** Unblocks a stuck SMB read. Safe to call while {@link #read} is in progress. */
    void close() {
        LocalRangeProxy.ContentSource src;
        RandomAccessFile file;
        synchronized (lock) {
            if (closed) return;
            closed = true;
            src = smb;
            smb = null;
            file = raf;
            raf = null;
            channel = null;
        }
        if (src != null) {
            try {
                src.close();
            } catch (Exception ignored) {
            }
        }
        if (file != null) {
            try {
                file.close();
            } catch (Exception ignored) {
            }
        }
    }
}
