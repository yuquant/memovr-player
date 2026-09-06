package com.vrcam.osvplayer;

import android.content.SharedPreferences;

/** Per-host SMB credentials stored in SharedPreferences. */
public final class SmbCredentials {
    private SmbCredentials() {}

    private static String keyUser(String host) {
        return "smb_cred_" + sanitize(host) + "_user";
    }

    private static String keyPass(String host) {
        return "smb_cred_" + sanitize(host) + "_pass";
    }

    private static String sanitize(String host) {
        return host == null ? "" : host.replaceAll("[^a-zA-Z0-9._-]", "_");
    }

    public static boolean has(SharedPreferences sp, String host) {
        String u = sp.getString(keyUser(host), null);
        return u != null && !u.isEmpty();
    }

    public static String user(SharedPreferences sp, String host) {
        String u = sp.getString(keyUser(host), null);
        if (u != null && !u.isEmpty()) return u;
        return sp.getString("smb_user", "");
    }

    public static String pass(SharedPreferences sp, String host) {
        String p = sp.getString(keyPass(host), null);
        if (p != null) return p;
        return sp.getString("smb_pass", "");
    }

    public static void save(SharedPreferences sp, String host, String user, String pass) {
        sp.edit()
                .putString(keyUser(host), user != null ? user : "")
                .putString(keyPass(host), pass != null ? pass : "")
                .putString("smb_user", user != null ? user : "")
                .putString("smb_pass", pass != null ? pass : "")
                .putString("smb_last_host", host != null ? host : "")
                .apply();
    }

    public static void clear(SharedPreferences sp, String host) {
        sp.edit().remove(keyUser(host)).remove(keyPass(host)).apply();
    }
}
