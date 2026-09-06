package com.vrcam.osvplayer;

/** Folder or .osv item in local / SMB browser. */
public final class BrowserEntry {
    public enum Kind { DIR, OSV }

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
        return kind == Kind.DIR;
    }

    public String thumbKey() {
        return (smb ? "smb:" : "local:") + path + "|" + size + "|" + mtime;
    }
}
