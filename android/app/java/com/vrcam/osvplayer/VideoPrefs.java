package com.vrcam.osvplayer;

import android.content.Context;
import android.content.SharedPreferences;

import org.json.JSONObject;

/**
 * Per-video playback resume + color knobs.
 * Key matches ThumbnailCache / SmbPlayCache: (smb|local):path|size
 */
public final class VideoPrefs {
    private static final String PREFS = "osv_video";

    public static final class State {
        public long positionUs;
        public long durationUs;
        public boolean played;
        public boolean favorite;
        public boolean hasColor;
        public int colorMode;
        public float exposure = 1.f;
        public float contrast = 1.15f;
        public float gamma = 1.f;
        public float saturation = 1.08f;
        public boolean limitedExpand;
        /** Left/right eyes swapped for this file. */
        public boolean swapEyes;
    }

    private VideoPrefs() {}

    public static String keyFor(BrowserEntry entry) {
        if (entry == null) return "";
        return (entry.smb ? "smb:" : "local:") + entry.path + "|" + entry.size;
    }

    public static String keyForPath(String path, long size, boolean smb) {
        if (path == null || path.isEmpty()) return "";
        return (smb ? "smb:" : "local:") + path + "|" + size;
    }

    private static SharedPreferences sp(Context ctx) {
        return ctx.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    public static State load(Context ctx, String key) {
        if (ctx == null || key == null || key.isEmpty()) return null;
        String raw = sp(ctx).getString(key, null);
        if (raw == null || raw.isEmpty()) return null;
        try {
            JSONObject o = new JSONObject(raw);
            State s = new State();
            s.positionUs = o.optLong("pos", 0);
            s.durationUs = o.optLong("dur", 0);
            s.played = o.optBoolean("played", s.positionUs > 0);
            s.favorite = o.optBoolean("fav", false);
            s.swapEyes = o.optBoolean("swap", false);
            s.hasColor = o.has("mode");
            if (s.hasColor) {
                s.colorMode = o.optInt("mode", 1);
                s.exposure = (float) o.optDouble("exp", 1.0);
                s.contrast = (float) o.optDouble("con", 1.15);
                s.gamma = (float) o.optDouble("gam", 1.0);
                s.saturation = (float) o.optDouble("sat", 1.08);
                s.limitedExpand = o.optBoolean("lim", false);
            }
            return s;
        } catch (Exception e) {
            return null;
        }
    }

    public static boolean isPlayed(Context ctx, String key) {
        State s = load(ctx, key);
        return s != null && s.played;
    }

    public static boolean isFavorite(Context ctx, String key) {
        State s = load(ctx, key);
        return s != null && s.favorite;
    }

    /** Toggle favorite; creates a prefs entry if needed. Returns new favorite state. */
    public static boolean toggleFavorite(Context ctx, String key) {
        if (ctx == null || key == null || key.isEmpty()) return false;
        State s = load(ctx, key);
        if (s == null) s = new State();
        s.favorite = !s.favorite;
        save(ctx, key, s);
        return s.favorite;
    }

    public static boolean isSwapEyes(Context ctx, String key) {
        State s = load(ctx, key);
        return s != null && s.swapEyes;
    }

    /** Persist left/right eye swap for this file. Returns the stored state. */
    public static boolean setSwapEyes(Context ctx, String key, boolean swap) {
        if (ctx == null || key == null || key.isEmpty()) return false;
        State s = load(ctx, key);
        if (s == null) s = new State();
        s.swapEyes = swap;
        save(ctx, key, s);
        return s.swapEyes;
    }

    public static void setFavorite(Context ctx, String key, boolean favorite) {
        if (ctx == null || key == null || key.isEmpty()) return;
        State s = load(ctx, key);
        if (s == null) s = new State();
        if (s.favorite == favorite) return;
        s.favorite = favorite;
        save(ctx, key, s);
    }

    /** 0..1 progress fraction, or -1 if unknown. */
    public static float progressFraction(Context ctx, String key) {
        State s = load(ctx, key);
        if (s == null || s.durationUs <= 0) return -1.f;
        float t = (float) ((double) s.positionUs / (double) s.durationUs);
        if (t < 0.f) return 0.f;
        if (t > 1.f) return 1.f;
        return t;
    }

    public static void save(Context ctx, String key, State state) {
        if (ctx == null || key == null || key.isEmpty() || state == null) return;
        try {
            // Merge so callers can update one field without wiping others.
            State prev = load(ctx, key);
            JSONObject o = new JSONObject();
            o.put("pos", Math.max(0L, state.positionUs));
            o.put("dur", Math.max(0L, state.durationUs));
            o.put("played", state.played);
            o.put("fav", state.favorite);
            o.put("swap", state.swapEyes);
            if (state.hasColor) {
                o.put("mode", state.colorMode);
                o.put("exp", state.exposure);
                o.put("con", state.contrast);
                o.put("gam", state.gamma);
                o.put("sat", state.saturation);
                o.put("lim", state.limitedExpand);
            } else if (prev != null && prev.hasColor) {
                o.put("mode", prev.colorMode);
                o.put("exp", prev.exposure);
                o.put("con", prev.contrast);
                o.put("gam", prev.gamma);
                o.put("sat", prev.saturation);
                o.put("lim", prev.limitedExpand);
            }
            sp(ctx).edit().putString(key, o.toString()).apply();
        } catch (Exception ignored) {
        }
    }
}
