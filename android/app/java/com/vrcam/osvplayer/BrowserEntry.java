package com.vrcam.osvplayer;

/** Folder / host / share / video item in local / SMB browser. */
public final class BrowserEntry {
    public enum Kind { HOST, SHARE, DIR, OSV, MP4, JPG }

    public final Kind kind;
    public final String name;
    public final String path;
    public final long size;
    public final long mtime;
    public final boolean smb;

    public BrowserEntry(Kind kind, String name, String path, long size, long mtime, boolean smb) {
        this.kind = kind;
        this.name = name;
        this.path = path;
        this.size = size;
        this.mtime = mtime;
        this.smb = smb;
    }

    public boolean isDir() {
        return kind == Kind.DIR || kind == Kind.HOST || kind == Kind.SHARE;
    }

    public boolean isVideo() {
        return kind == Kind.OSV || kind == Kind.MP4;
    }

    public boolean isPhoto() {
        return kind == Kind.JPG;
    }

    /**
     * Default play mode by kind. MP4 may be overridden at open time by {@link Mp4Probe}
     * (Q3U top-bottom 200° fisheye vs SBS ERP VR180).
     */
    public String videoMode() {
        if (kind == Kind.JPG) return Mp4Probe.MODE_SBS_ERP_VR180;
        if (kind == Kind.MP4) return Mp4Probe.MODE_SBS_ERP_VR180;
        return "190-FISHEYE";
    }

    public String thumbKey() {
        return (smb ? "smb:" : "local:") + path + "|" + size + "|" + mtime;
    }

    /** Stable id for resume prefs (path+size; mtime omitted — SMB mtime jitters). */
    public String prefsKey() {
        return VideoPrefs.keyFor(this);
    }
}
