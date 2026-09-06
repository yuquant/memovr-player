package com.vrcam.osvplayer;

import android.util.Log;

import com.hierynomus.msdtyp.AccessMask;
import com.hierynomus.msfscc.FileAttributes;
import com.hierynomus.msfscc.fileinformation.FileIdBothDirectoryInformation;
import com.hierynomus.mssmb2.SMB2CreateDisposition;
import com.hierynomus.mssmb2.SMB2ShareAccess;
import com.hierynomus.smbj.SMBClient;
import com.hierynomus.smbj.SmbConfig;
import com.hierynomus.smbj.auth.AuthenticationContext;
import com.hierynomus.smbj.connection.Connection;
import com.hierynomus.smbj.session.Session;
import com.hierynomus.smbj.share.DiskShare;

import java.util.concurrent.TimeUnit;
import com.rapid7.client.dcerpc.mssrvs.ServerService;
import com.rapid7.client.dcerpc.mssrvs.dto.NetShareInfo0;
import com.rapid7.client.dcerpc.mssrvs.dto.NetShareInfo1;
import com.rapid7.client.dcerpc.transport.RPCTransport;
import com.rapid7.client.dcerpc.transport.SMBTransportFactories;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.EnumSet;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicReference;

/**
 * SMB2/3 browse + ranged read via open-source smbj (hierynomus).
 */
public final class SmbRepository {
    private static final String TAG = "OsvSmb";
    private static final SmbRepository INSTANCE = new SmbRepository();

    public static SmbRepository get() {
        return INSTANCE;
    }

    private final Object lock = new Object();
    private final Object ioLock = new Object();
    private SMBClient client;
    private Connection connection;
    private Session session;
    /** Separate fat-pipe session for media reads (8MB). Browse stays on 1MB so SRVSVC works. */
    private SMBClient playClient;
    private Connection playConnection;
    private Session playSession;
    private String host;
    private String username;
    private String password = "";
    private String domain = "";
    private DiskShare openShare;
    private String openShareName;
    private volatile int maxReadSize = 1024 * 1024;
    private volatile int playMaxReadSize = 8 * 1024 * 1024;

    private SmbRepository() {}

    /** Best read size for streaming (prefer play session). */
    public int getMaxReadSize() {
        return Math.max(maxReadSize, playMaxReadSize);
    }

    private static SmbConfig browseConfig() {
        // 1MB keeps Windows named-pipe IOCTL / NetShareEnum working.
        return SmbConfig.builder()
                .withSocketFactory(SmbNetwork.lanSocketFactory(8000))
                .withBufferSize(1024 * 1024)
                .withEncryptData(false)
                .withSigningRequired(false)
                .withTimeout(30, TimeUnit.SECONDS)
                .withSoTimeout(30, TimeUnit.SECONDS)
                .build();
    }

    private static SmbConfig playConfig() {
        return SmbConfig.builder()
                .withSocketFactory(SmbNetwork.lanSocketFactory(8000))
                .withBufferSize(8 * 1024 * 1024)
                .withEncryptData(false)
                .withSigningRequired(false)
                .withTimeout(30, TimeUnit.SECONDS)
                .withSoTimeout(30, TimeUnit.SECONDS)
                .build();
    }

    public void connect(String host, String username, String password, String domain) throws IOException {
        synchronized (lock) {
            disconnectLocked();
            this.host = host.trim();
            this.username = username != null ? username.trim() : "";
            this.password = password != null ? password : "";
            this.domain = domain != null ? domain.trim() : "";
            client = new SMBClient(browseConfig());
            connection = client.connect(this.host);
            AuthenticationContext auth = new AuthenticationContext(
                    this.username, this.password.toCharArray(), this.domain);
            session = connection.authenticate(auth);
            try {
                maxReadSize = connection.getNegotiatedProtocol().getMaxReadSize();
            } catch (Exception e) {
                maxReadSize = 1024 * 1024;
            }
            if (maxReadSize <= 0) maxReadSize = 1024 * 1024;
            // Browse pipe uses 1MB; play session may still negotiate up to 8MB
            playMaxReadSize = Math.min(8 * 1024 * 1024, Math.max(maxReadSize, 1024 * 1024));
            Log.i(TAG, "connected to " + this.host + " as " + this.username
                    + " browseMaxRead=" + maxReadSize
                    + " dialect=" + connection.getNegotiatedProtocol().getDialect());
        }
    }

    /** Fat-pipe session for streaming reads only. */
    private Session ensurePlaySession() throws IOException {
        ensureSession();
        if (playSession != null && playConnection != null && playConnection.isConnected()) {
            return playSession;
        }
        closePlayLocked();
        playClient = new SMBClient(playConfig());
        playConnection = playClient.connect(this.host);
        playSession = playConnection.authenticate(new AuthenticationContext(
                this.username, this.password.toCharArray(), this.domain));
        try {
            playMaxReadSize = playConnection.getNegotiatedProtocol().getMaxReadSize();
        } catch (Exception e) {
            playMaxReadSize = 8 * 1024 * 1024;
        }
        if (playMaxReadSize <= 0) playMaxReadSize = 8 * 1024 * 1024;
        if (playMaxReadSize > 8 * 1024 * 1024) playMaxReadSize = 8 * 1024 * 1024;
        Log.i(TAG, "play session ready maxRead=" + playMaxReadSize);
        return playSession;
    }

    private void closePlayLocked() {
        try {
            if (playSession != null) playSession.close();
        } catch (Exception ignored) {
        }
        playSession = null;
        try {
            if (playConnection != null) playConnection.close();
        } catch (Exception ignored) {
        }
        playConnection = null;
        if (playClient != null) {
            try {
                playClient.close();
            } catch (Exception ignored) {
            }
        }
        playClient = null;
    }

    public boolean isConnected() {
        synchronized (lock) {
            return session != null && connection != null && connection.isConnected();
        }
    }

    public String getHost() {
        return host;
    }

    public void disconnect() {
        synchronized (lock) {
            disconnectLocked();
        }
    }

    private void disconnectLocked() {
        closePlayLocked();
        try {
            if (openShare != null) openShare.close();
        } catch (Exception ignored) {
        }
        openShare = null;
        openShareName = null;
        try {
            if (session != null) session.close();
        } catch (Exception ignored) {
        }
        session = null;
        try {
            if (connection != null) connection.close();
        } catch (Exception ignored) {
        }
        connection = null;
        if (client != null) {
            try {
                client.close();
            } catch (Exception ignored) {
            }
        }
        client = null;
        password = "";
    }

    public DiskShare openShare(String shareName) throws IOException {
        synchronized (lock) {
            ensureSession();
            if (openShare != null && shareName.equalsIgnoreCase(openShareName)) {
                return openShare;
            }
            if (openShare != null) {
                try {
                    openShare.close();
                } catch (Exception ignored) {
                }
                openShare = null;
                openShareName = null;
            }
            openShare = (DiskShare) session.connectShare(shareName);
            openShareName = shareName;
            return openShare;
        }
    }

    /**
     * List disk shares on the connected host (hides IPC$/ADMIN$/C$/…).
     * Uses SRVSVC NetShareEnum on the browse (1MB) session.
     */
    public List<BrowserEntry> listShares() throws IOException {
        synchronized (lock) {
            ensureSession();
            List<BrowserEntry> out = new ArrayList<>();
            Exception last = null;
            try {
                RPCTransport transport = SMBTransportFactories.SRVSVC.getTransport(session);
                ServerService serverService = new ServerService(transport);
                try {
                    for (NetShareInfo1 info : serverService.getShares1()) {
                        addShareIfVisible(out, info.getNetName(), info.getType());
                    }
                } catch (Exception e1) {
                    last = e1;
                    Log.w(TAG, "getShares1 failed: " + e1.getMessage());
                    for (NetShareInfo0 info : serverService.getShares0()) {
                        addShareIfVisible(out, info.getNetName(), 0);
                    }
                    last = null;
                }
            } catch (Exception e) {
                last = e;
                Log.w(TAG, "listShares RPC failed: " + e.getMessage());
            }
            if (out.isEmpty() && last != null) {
                for (String name : new String[]{"vr_cam_player", "3ERP", "share", "public", "videos", "media", "Users", "Shared"}) {
                    try {
                        DiskShare s = (DiskShare) session.connectShare(name);
                        s.close();
                        out.add(new BrowserEntry(BrowserEntry.Kind.SHARE, name, name, 0, 0, true));
                    } catch (Exception ignored) {
                    }
                }
                if (out.isEmpty()) {
                    throw new IOException("无法枚举共享: " + last.getMessage());
                }
            }
            Collections.sort(out, (a, b) -> a.name.compareToIgnoreCase(b.name));
            Log.i(TAG, "shares=" + out.size());
            for (BrowserEntry e : out) {
                Log.i(TAG, "share visible: " + e.name);
            }
            return out;
        }
    }

    private static void addShareIfVisible(List<BrowserEntry> out, String name, long type) {
        if (name == null || name.isEmpty()) return;
        int baseType = (int) (type & 0x0F);
        Log.i(TAG, "share enum name=[" + name + "] type=0x" + Long.toHexString(type));
        // 0=disk (also when OR'd with HIDDEN/TEMPORARY high bits). Skip print/device/IPC.
        if (baseType == 1 || baseType == 2 || baseType == 3) return;
        if (name.endsWith("$")) return;
        for (BrowserEntry e : out) {
            if (e.name.equalsIgnoreCase(name)) return;
        }
        out.add(new BrowserEntry(BrowserEntry.Kind.SHARE, name, name, 0, 0, true));
    }

    public List<BrowserEntry> list(String shareName, String path) throws IOException {
        DiskShare share = openShare(shareName);
        String dir = normalizeDir(path);
        List<BrowserEntry> out = new ArrayList<>();
        List<FileIdBothDirectoryInformation> files;
        synchronized (lock) {
            files = new ArrayList<>(share.list(dir));
        }
        for (FileIdBothDirectoryInformation f : files) {
            String name = f.getFileName();
            if (name == null || name.equals(".") || name.equals("..")) continue;
            if (name.startsWith(".")) continue;
            boolean isDir = (f.getFileAttributes() & FileAttributes.FILE_ATTRIBUTE_DIRECTORY.getValue()) != 0;
            String childPath = dir.isEmpty() ? name : (dir + "\\" + name);
            if (isDir) {
                out.add(new BrowserEntry(BrowserEntry.Kind.DIR, name, shareName + "/" + childPath.replace('\\', '/'),
                        0, f.getLastWriteTime() != null ? f.getLastWriteTime().toEpochMillis() : 0, true));
            } else if (name.toLowerCase(Locale.US).endsWith(".osv")) {
                out.add(new BrowserEntry(BrowserEntry.Kind.OSV, name, shareName + "/" + childPath.replace('\\', '/'),
                        f.getEndOfFile(), f.getLastWriteTime() != null ? f.getLastWriteTime().toEpochMillis() : 0, true));
            }
        }
        Collections.sort(out, (a, b) -> Long.compare(b.mtime, a.mtime));
        return out;
    }

    /** path format: share/dir/file.osv — opens on the 8MB play session for throughput. */
    public LocalRangeProxy.ContentSource openContentSource(String smbPath) throws IOException {
        Parsed p = parse(smbPath);
        String filePath = p.relative.replace('/', '\\');
        final AtomicReference<com.hierynomus.smbj.share.File> held = new AtomicReference<>();
        final AtomicReference<DiskShare> heldShare = new AtomicReference<>();
        final long[] size = new long[1];
        final int[] readCap = new int[1];
        synchronized (lock) {
            Session ps = ensurePlaySession();
            readCap[0] = playMaxReadSize > 0 ? playMaxReadSize : 8 * 1024 * 1024;
            DiskShare share = (DiskShare) ps.connectShare(p.share);
            heldShare.set(share);
            com.hierynomus.smbj.share.File file = share.openFile(
                    filePath,
                    EnumSet.of(
                            AccessMask.FILE_READ_DATA,
                            AccessMask.FILE_READ_ATTRIBUTES,
                            AccessMask.FILE_READ_EA,
                            AccessMask.SYNCHRONIZE),
                    null,
                    EnumSet.of(SMB2ShareAccess.FILE_SHARE_READ, SMB2ShareAccess.FILE_SHARE_WRITE),
                    SMB2CreateDisposition.FILE_OPEN,
                    EnumSet.of(com.hierynomus.mssmb2.SMB2CreateOptions.FILE_NON_DIRECTORY_FILE));
            size[0] = file.getFileInformation().getStandardInformation().getEndOfFile();
            held.set(file);
            Log.i(TAG, "opened(play) " + filePath + " size=" + size[0] + " readCap=" + readCap[0]);
        }
        return new LocalRangeProxy.ContentSource() {
            @Override
            public long length() {
                return size[0];
            }

            @Override
            public int readAt(long offset, byte[] buf, int off, int len) throws IOException {
                com.hierynomus.smbj.share.File file = held.get();
                if (file == null) throw new IOException("SMB file closed");
                if (len <= 0) return 0;
                int chunkMax = Math.max(64 * 1024, readCap[0]);
                int total = 0;
                while (total < len) {
                    int want = Math.min(len - total, chunkMax);
                    byte[] chunk;
                    int chunkOff;
                    if (off == 0 && total == 0 && want == buf.length) {
                        chunk = buf;
                        chunkOff = 0;
                    } else {
                        chunk = new byte[want];
                        chunkOff = 0;
                    }
                    int n;
                    synchronized (ioLock) {
                        n = file.read(chunk, offset + total, chunkOff, want);
                    }
                    if (n < 0) return total > 0 ? total : -1;
                    if (n == 0) break;
                    if (chunk != buf) {
                        System.arraycopy(chunk, 0, buf, off + total, n);
                    }
                    total += n;
                    if (n < want) break;
                }
                return total;
            }

            @Override
            public void close() {
                com.hierynomus.smbj.share.File file = held.getAndSet(null);
                if (file != null) {
                    try {
                        file.close();
                    } catch (Exception ignored) {
                    }
                }
                DiskShare share = heldShare.getAndSet(null);
                if (share != null) {
                    try {
                        share.close();
                    } catch (Exception ignored) {
                    }
                }
            }
        };
    }

    private void ensureSession() throws IOException {
        if (session == null || connection == null || !connection.isConnected()) {
            throw new IOException("未连接 SMB");
        }
    }

    private static String normalizeDir(String path) {
        if (path == null) return "";
        String p = path.replace('/', '\\').trim();
        while (p.startsWith("\\")) p = p.substring(1);
        while (p.endsWith("\\")) p = p.substring(0, p.length() - 1);
        return p;
    }

    public static final class Parsed {
        public final String share;
        public final String relative;

        Parsed(String share, String relative) {
            this.share = share;
            this.relative = relative;
        }
    }

    public static Parsed parse(String smbPath) {
        String p = smbPath.replace('\\', '/');
        while (p.startsWith("/")) p = p.substring(1);
        int slash = p.indexOf('/');
        if (slash < 0) return new Parsed(p, "");
        return new Parsed(p.substring(0, slash), p.substring(slash + 1));
    }

    public static String parentPath(String smbPath) {
        Parsed p = parse(smbPath);
        if (p.relative.isEmpty()) return "";
        int idx = p.relative.lastIndexOf('/');
        if (idx < 0) return p.share;
        return p.share + "/" + p.relative.substring(0, idx);
    }
}
