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

    /** .mp4 and .jpg open as side-by-side equirectangular VR180; .osv stays dual-fisheye. */
    public String videoMode() {
        return kind == Kind.MP4 || kind == Kind.JPG ? "SBS-ERP-VR180" : "190-FISHEYE";
    }

    public String thumbKey() {
        return (smb ? "smb:" : "local:") + path + "|" + size + "|" + mtime;
    }

    /** Stable id for resume prefs (path+size; mtime omitted — SMB mtime jitters). */
    public String prefsKey() {
        return VideoPrefs.keyFor(this);
    }
}
