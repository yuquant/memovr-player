package com.vrcam.osvplayer;

import android.graphics.BitmapFactory;
import android.media.MediaMetadataRetriever;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Classify MP4 play mode from container metadata / coded size.
 * <ul>
 *   <li>{@link #MODE_TB_FISHEYE_200}: Kandao kfix, or height == 2×width</li>
 *   <li>{@link #MODE_SBS_ERP_VR180}: width ≈ 2×height (VR180 SBS ERP)</li>
 *   <li>{@link #MODE_2D}: everything else → flat panel</li>
 * </ul>
 */
public final class Mp4Probe {
    private static final String TAG = "OsvMp4Probe";
    public static final String MODE_TB_FISHEYE_200 = "200-FISHEYE-TB";
    public static final String MODE_SBS_ERP_VR180 = "SBS-ERP-VR180";
    public static final String MODE_OSV_FISHEYE = "190-FISHEYE";
    public static final String MODE_2D = "2D";

    /**
     * Acceptable W/H for SBS ERP VR180 (nominal 2.0; each eye is ~1:1).
     * Must NOT include common flat ratios: 16:9≈1.78, 21:9≈2.33.
     * Slightly wide so near-2 packs (e.g. 4096×2160≈1.90, lightly cropped) still match.
     */
    private static final float SBS_RATIO_MIN = 1.85f;
    private static final float SBS_RATIO_MAX = 2.20f;

    private Mp4Probe() {}

    public static String detectMode(String localPath) {
        if (localPath == null || localPath.isEmpty()) return MODE_2D;
        File f = new File(localPath);
        if (!f.isFile()) return MODE_2D;
        try (RandomAccessFile raf = new RandomAccessFile(f, "r")) {
            long len = raf.length();
            if (len < 32) return MODE_2D;
            int take = (int) Math.min(len, 3L * 1024 * 1024);
            byte[] buf = new byte[take];
            raf.seek(len - take);
            raf.readFully(buf);
            int[] mmr = sizeFromRetrieverPath(localPath);
            String mode = detectFromBytes(buf, mmr);
            if (!MODE_2D.equals(mode)) return mode;
            // Rare: moov at start — also scan head for size / kfix
            if (len > take) {
                raf.seek(0);
                int head = (int) Math.min(len, 512 * 1024);
                byte[] hbuf = new byte[head];
                raf.readFully(hbuf);
                return detectFromBytes(hbuf, mmr);
            }
            return mode;
        } catch (Exception e) {
            Log.w(TAG, "detect local failed: " + e.getMessage());
            return MODE_2D;
        }
    }

    /**
     * Probe an already-open FD (system file browser / content URI).
     * Uses a dup so the caller's read position is left alone.
     */
    public static String detectModeFd(ParcelFileDescriptor pfd) {
        if (pfd == null) return MODE_2D;
        ParcelFileDescriptor dup = null;
        try {
            dup = pfd.dup();
            FileInputStream in = new FileInputStream(dup.getFileDescriptor());
            long len = in.getChannel().size();
            if (len < 32) return MODE_2D;
            int take = (int) Math.min(len, 3L * 1024 * 1024);
            byte[] buf = new byte[take];
            Os.lseek(dup.getFileDescriptor(), len - take, OsConstants.SEEK_SET);
            int n = 0;
            while (n < take) {
                int r = in.read(buf, n, take - n);
                if (r <= 0) break;
                n += r;
            }
            if (n <= 0) return MODE_2D;
            if (n < buf.length) {
                byte[] slim = new byte[n];
                System.arraycopy(buf, 0, slim, 0, n);
                buf = slim;
            }
            int[] mmr = sizeFromRetrieverFd(pfd);
            String mode = detectFromBytes(buf, mmr);
            if (!MODE_2D.equals(mode)) return mode;
            if (len > take) {
                int head = (int) Math.min(len, 512 * 1024);
                byte[] hbuf = new byte[head];
                Os.lseek(dup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                n = 0;
                while (n < head) {
                    int r = in.read(hbuf, n, head - n);
                    if (r <= 0) break;
                    n += r;
                }
                if (n > 0) {
                    if (n < hbuf.length) {
                        byte[] slim = new byte[n];
                        System.arraycopy(hbuf, 0, slim, 0, n);
                        hbuf = slim;
                    }
                    return detectFromBytes(hbuf, mmr);
                }
            }
            return mode;
        } catch (Exception e) {
            Log.w(TAG, "detect fd failed: " + e.getMessage());
            return MODE_2D;
        } finally {
            if (dup != null) {
                try {
                    dup.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    /** JPEG bounds from an open FD (content URI). */
    public static String detectJpegModeFd(ParcelFileDescriptor pfd) {
        if (pfd == null) return MODE_2D;
        ParcelFileDescriptor dup = null;
        try {
            dup = pfd.dup();
            FileInputStream in = new FileInputStream(dup.getFileDescriptor());
            long len = in.getChannel().size();
            if (len < 32) return MODE_2D;
            int take = (int) Math.min(len, 512 * 1024);
            byte[] buf = new byte[take];
            Os.lseek(dup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
            int n = 0;
            while (n < take) {
                int r = in.read(buf, n, take - n);
                if (r <= 0) break;
                n += r;
            }
            if (n <= 0) return MODE_2D;
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeByteArray(buf, 0, n, o);
            if ((o.outWidth <= 0 || o.outHeight <= 0) && len > take && len <= 8L * 1024 * 1024) {
                byte[] all = new byte[(int) len];
                Os.lseek(dup.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                int got = 0;
                while (got < all.length) {
                    int r = in.read(all, got, all.length - got);
                    if (r <= 0) break;
                    got += r;
                }
                BitmapFactory.decodeByteArray(all, 0, got, o);
            }
            String mode = modeForAspect(o.outWidth, o.outHeight);
            Log.i(TAG, "jpeg fd mode=" + mode + " size=" + o.outWidth + "x" + o.outHeight);
            return mode;
        } catch (Exception e) {
            Log.w(TAG, "jpeg detect fd failed: " + e.getMessage());
            return MODE_2D;
        } finally {
            if (dup != null) {
                try {
                    dup.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    /** SMB: read file tail for kfix / dimensions (moov typically at end). */
    public static String detectModeSmb(String smbPath) {
        if (smbPath == null || smbPath.isEmpty()) return MODE_2D;
        LocalRangeProxy.ContentSource src = null;
        try {
            src = SmbRepository.get().openContentSource(smbPath, false);
            long len = src.length();
            if (len < 32) return MODE_2D;
            int take = (int) Math.min(len, 3L * 1024 * 1024);
            byte[] buf = new byte[take];
            long off = len - take;
            int n = 0;
            while (n < take) {
                int r = src.readAt(off + n, buf, n, take - n);
                if (r <= 0) break;
                n += r;
            }
            if (n <= 0) return MODE_2D;
            if (n < buf.length) {
                byte[] slim = new byte[n];
                System.arraycopy(buf, 0, slim, 0, n);
                buf = slim;
            }
            return detectFromBytes(buf, null);
        } catch (Exception e) {
            Log.w(TAG, "detect smb failed: " + e.getMessage());
            return MODE_2D;
        } finally {
            if (src != null) {
                try {
                    src.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    static String detectFromBytes(byte[] buf) {
        return detectFromBytes(buf, null);
    }

    /**
     * @param preferredSize optional MediaMetadataRetriever / extractor size; preferred over
     *                      box-scan when present (box scan can hit false fourcc matches).
     */
    static String detectFromBytes(byte[] buf, int[] preferredSize) {
        if (buf == null || buf.length < 16) return MODE_2D;
        // DJI .osv: dual fisheye + djmd. Without this, a square HEVC sample
        // looks like flat 2D when the file browser omits the .osv name.
        if (hasDjmdTrack(buf)) {
            Log.i(TAG, "mode=" + MODE_OSV_FISHEYE + " djmd=true");
            return MODE_OSV_FISHEYE;
        }
        boolean kandao = hasKandaoKfix(buf);
        int[] wh = preferredSize;
        if (wh == null || wh[0] < 16 || wh[1] < 16) {
            wh = findVisualSize(buf);
        }
        boolean tb = wh != null && wh[0] > 0 && wh[1] == wh[0] * 2;
        if (kandao || tb) {
            Log.i(TAG, "mode=" + MODE_TB_FISHEYE_200
                    + " kandao=" + kandao
                    + (wh != null ? (" size=" + wh[0] + "x" + wh[1]) : ""));
            return MODE_TB_FISHEYE_200;
        }
        if (wh != null && isApproxSbsErpAspect(wh[0], wh[1])) {
            Log.i(TAG, "mode=" + MODE_SBS_ERP_VR180 + " size=" + wh[0] + "x" + wh[1]);
            return MODE_SBS_ERP_VR180;
        }
        Log.i(TAG, "mode=" + MODE_2D
                + (wh != null ? (" size=" + wh[0] + "x" + wh[1]) : " size=?"));
        return MODE_2D;
    }

    private static int[] sizeFromRetrieverPath(String path) {
        MediaMetadataRetriever r = new MediaMetadataRetriever();
        try {
            r.setDataSource(path);
            return sizeFromRetriever(r);
        } catch (Exception e) {
            Log.w(TAG, "mmr path failed: " + e.getMessage());
            return null;
        } finally {
            try {
                r.release();
            } catch (Exception ignored) {
            }
        }
    }

    private static int[] sizeFromRetrieverFd(ParcelFileDescriptor pfd) {
        if (pfd == null) return null;
        ParcelFileDescriptor dup = null;
        MediaMetadataRetriever r = new MediaMetadataRetriever();
        try {
            // Dup so MMR seeking does not disturb the caller's FD offset.
            dup = pfd.dup();
            r.setDataSource(dup.getFileDescriptor());
            return sizeFromRetriever(r);
        } catch (Exception e) {
            Log.w(TAG, "mmr fd failed: " + e.getMessage());
            return null;
        } finally {
            try {
                r.release();
            } catch (Exception ignored) {
            }
            if (dup != null) {
                try {
                    dup.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    private static int[] sizeFromRetriever(MediaMetadataRetriever r) {
        String ws = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH);
        String hs = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT);
        if (ws == null || hs == null) return null;
        int w = Integer.parseInt(ws);
        int h = Integer.parseInt(hs);
        if (w < 16 || h < 16) return null;
        Log.i(TAG, "mmr size=" + w + "x" + h);
        return new int[]{w, h};
    }

    /** True when an stsd / sample entry fourcc {@code djmd} appears in the scan window. */
    private static boolean hasDjmdTrack(byte[] buf) {
        int i = 0;
        while (i + 8 <= buf.length) {
            int idx = indexOfAscii(buf, i, "djmd");
            if (idx < 0) return false;
            if (idx >= 4) {
                long size = u32be(buf, idx - 4);
                if (size >= 8 && size < Integer.MAX_VALUE) return true;
            }
            if (idx >= 8 && idx + 4 <= buf.length) return true;
            i = idx + 4;
        }
        return false;
    }

    /** Width ≈ 2×height → VR180 side-by-side equirect. */
    public static boolean isApproxSbsErpAspect(int w, int h) {
        if (w < 16 || h < 16) return false;
        float ratio = w / (float) h;
        return ratio >= SBS_RATIO_MIN && ratio <= SBS_RATIO_MAX;
    }

    /** Still JPEG / decoded frame: ≈2:1 → SBS ERP VR180, else flat 2D. */
    public static String modeForAspect(int w, int h) {
        return isApproxSbsErpAspect(w, h) ? MODE_SBS_ERP_VR180 : MODE_2D;
    }

    /** Local JPEG: header bounds only (no full decode). */
    public static String detectJpegMode(String localPath) {
        if (localPath == null || localPath.isEmpty()) return MODE_2D;
        File f = new File(localPath);
        if (!f.isFile()) return MODE_2D;
        try {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeFile(f.getAbsolutePath(), o);
            String mode = modeForAspect(o.outWidth, o.outHeight);
            Log.i(TAG, "jpeg mode=" + mode + " size=" + o.outWidth + "x" + o.outHeight);
            return mode;
        } catch (Exception e) {
            Log.w(TAG, "jpeg detect local failed: " + e.getMessage());
            return MODE_2D;
        }
    }

    /** SMB JPEG: read enough for SOF, then bounds-decode. */
    public static String detectJpegModeSmb(String smbPath) {
        if (smbPath == null || smbPath.isEmpty()) return MODE_2D;
        LocalRangeProxy.ContentSource src = null;
        try {
            src = SmbRepository.get().openContentSource(smbPath, false);
            long len = src.length();
            if (len < 32) return MODE_2D;
            // SOF is usually near the start; 512KB covers typical EXIF + tables.
            int take = (int) Math.min(len, 512 * 1024);
            byte[] buf = new byte[take];
            int n = 0;
            while (n < take) {
                int r = src.readAt(n, buf, n, take - n);
                if (r <= 0) break;
                n += r;
            }
            if (n <= 0) return MODE_2D;
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeByteArray(buf, 0, n, o);
            if (o.outWidth <= 0 || o.outHeight <= 0) {
                // Progressive / late SOF — fall back to a larger read when cheap.
                if (len > take && len <= 8L * 1024 * 1024) {
                    byte[] all = new byte[(int) len];
                    int got = 0;
                    while (got < all.length) {
                        int r = src.readAt(got, all, got, all.length - got);
                        if (r <= 0) break;
                        got += r;
                    }
                    BitmapFactory.decodeByteArray(all, 0, got, o);
                }
            }
            String mode = modeForAspect(o.outWidth, o.outHeight);
            Log.i(TAG, "jpeg smb mode=" + mode + " size=" + o.outWidth + "x" + o.outHeight);
            return mode;
        } catch (Exception e) {
            Log.w(TAG, "jpeg detect smb failed: " + e.getMessage());
            return MODE_2D;
        } finally {
            if (src != null) {
                try {
                    src.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    /** Rule 1: kfix atom whose payload mentions QooCam / Kandao. */
    private static boolean hasKandaoKfix(byte[] buf) {
        int i = 0;
        while (i + 8 <= buf.length) {
            int idx = indexOfAscii(buf, i, "kfix");
            if (idx < 0) return false;
            int typeAt = idx;
            if (typeAt >= 4) {
                long size = u32be(buf, typeAt - 4);
                if (size >= 8 && size < Integer.MAX_VALUE) {
                    int dataStart = typeAt + 4;
                    int dataEnd = (int) Math.min(buf.length, (typeAt - 4L) + size);
                    if (dataStart < dataEnd && payloadLooksKandao(buf, dataStart, dataEnd)) {
                        return true;
                    }
                }
            }
            int end = Math.min(buf.length, idx + 4096);
            if (payloadLooksKandao(buf, idx, end)) return true;
            i = idx + 4;
        }
        return false;
    }

    private static boolean payloadLooksKandao(byte[] buf, int start, int end) {
        if (indexOfAscii(buf, start, end, "QooCam") >= 0) return true;
        if (indexOfAscii(buf, start, end, "KANDAO") >= 0) return true;
        if (indexOfAscii(buf, start, end, "Kandao") >= 0) return true;
        return indexOfAscii(buf, start, end, "PRODUCT") >= 0
                && (indexOfAscii(buf, start, end, "Cherry") >= 0
                || indexOfAscii(buf, start, end, "Ultra") >= 0);
    }

    /**
     * Collect coded sizes from VisualSampleEntry (hvc1/hev1/avc1/av01) and tkhd.
     * Prefers TB (h==2w), then SBS (~2:1), then largest area — never the first
     * random fourcc hit in mdat/codec config.
     */
    private static int[] findVisualSize(byte[] buf) {
        List<int[]> cands = new ArrayList<>();
        for (String fourcc : new String[]{"hvc1", "hev1", "avc1", "av01"}) {
            int t = 0;
            while ((t = indexOfAscii(buf, t, fourcc)) >= 0) {
                // ISO BMFF: box = size(4)+type(4)+body. VisualSampleEntry width/height
                // are at body offsets 24/26 → type-relative t+28 / t+30.
                if (t >= 4 && t + 32 <= buf.length) {
                    long boxSize = u32be(buf, t - 4);
                    if (boxSize >= 86L && boxSize <= 10_000_000L) {
                        int w = u16be(buf, t + 28);
                        int h = u16be(buf, t + 30);
                        if (w >= 16 && h >= 16 && w <= 16384 && h <= 16384) {
                            cands.add(new int[]{w, h});
                        }
                    }
                }
                t += 4;
            }
        }
        int t = 0;
        while ((t = indexOfAscii(buf, t, "tkhd")) >= 0) {
            if (t >= 4 && t + 84 <= buf.length) {
                long size = u32be(buf, t - 4);
                if (size == 92 || size == 104) {
                    int off = (size == 92) ? (t - 4 + 84) : (t - 4 + 96);
                    if (off + 8 <= buf.length) {
                        int w = (int) (u32be(buf, off) >> 16);
                        int h = (int) (u32be(buf, off + 4) >> 16);
                        if (w >= 16 && h >= 16 && w <= 16384 && h <= 16384) {
                            cands.add(new int[]{w, h});
                        }
                    }
                }
            }
            t += 4;
        }
        return pickBestSize(cands);
    }

    private static int[] pickBestSize(List<int[]> cands) {
        if (cands == null || cands.isEmpty()) return null;
        int[] bestTb = null;
        long bestTbArea = -1;
        int[] bestSbs = null;
        long bestSbsArea = -1;
        int[] bestAny = null;
        long bestAnyArea = -1;
        for (int[] wh : cands) {
            long area = (long) wh[0] * (long) wh[1];
            if (area > bestAnyArea) {
                bestAnyArea = area;
                bestAny = wh;
            }
            if (wh[0] > 0 && wh[1] == wh[0] * 2 && area > bestTbArea) {
                bestTbArea = area;
                bestTb = wh;
            }
            if (isApproxSbsErpAspect(wh[0], wh[1]) && area > bestSbsArea) {
                bestSbsArea = area;
                bestSbs = wh;
            }
        }
        if (bestTb != null) return bestTb;
        if (bestSbs != null) return bestSbs;
        return bestAny;
    }

    private static int indexOfAscii(byte[] buf, int from, String ascii) {
        return indexOfAscii(buf, from, buf.length, ascii);
    }

    private static int indexOfAscii(byte[] buf, int from, int end, String ascii) {
        byte[] needle = ascii.getBytes(StandardCharsets.US_ASCII);
        if (needle.length == 0 || from < 0) return -1;
        int last = Math.min(end, buf.length) - needle.length;
        for (int i = from; i <= last; i++) {
            boolean ok = true;
            for (int j = 0; j < needle.length; j++) {
                if (buf[i + j] != needle[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return i;
        }
        return -1;
    }

    private static long u32be(byte[] b, int o) {
        return ((b[o] & 0xffL) << 24) | ((b[o + 1] & 0xffL) << 16)
                | ((b[o + 2] & 0xffL) << 8) | (b[o + 3] & 0xffL);
    }

    private static int u16be(byte[] b, int o) {
        return ((b[o] & 0xff) << 8) | (b[o + 1] & 0xff);
    }

    public static boolean isTbFisheye200(String mode) {
        return MODE_TB_FISHEYE_200.equals(mode);
    }

    public static boolean isFlat2d(String mode) {
        return MODE_2D.equals(mode);
    }

    /** Modes already set by probe — do not overwrite on playFd display-name only. */
    public static boolean isProbedMp4Mode(String mode) {
        return MODE_TB_FISHEYE_200.equals(mode)
                || MODE_SBS_ERP_VR180.equals(mode)
                || MODE_OSV_FISHEYE.equals(mode)
                || MODE_2D.equals(mode);
    }

    public static boolean isMp4Name(String nameOrPath) {
        if (nameOrPath == null) return false;
        String s = nameOrPath.toLowerCase(Locale.US);
        return s.endsWith(".mp4");
    }
}
