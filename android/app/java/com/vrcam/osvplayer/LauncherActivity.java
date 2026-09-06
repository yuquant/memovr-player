package com.vrcam.osvplayer;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.database.Cursor;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public class LauncherActivity extends Activity {
    private static final int REQ_PERM = 1001;
    private static final int MODE_LOCAL = 0;
    private static final int MODE_SMB = 1;

    private LinearLayout mFileList;
    private TextView mStatus;
    private TextView mPathView;
    private LinearLayout mSmbForm;
    private Button mTabLocal;
    private Button mTabSmb;
    private EditText mHost;
    private EditText mShare;
    private EditText mUser;
    private EditText mPass;

    private int mMode = MODE_LOCAL;
    private File mLocalDir;
    private String mSmbPath = ""; // share or share/sub
    private Uri mPendingUri;
    private ThumbnailCache mThumbs;
    private SmbPlayCache mSmbCache;
    private final ExecutorService mIo = Executors.newSingleThreadExecutor();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        mThumbs = new ThumbnailCache(this);
        mSmbCache = new SmbPlayCache(this);
        mLocalDir = Environment.getExternalStorageDirectory();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xFF101018);
        int pad = dp(20);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("OSV VR 播放器");
        title.setTextColor(Color.WHITE);
        title.setTextSize(26);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("仅显示文件夹与 .osv · 本地 / SMB");
        subtitle.setTextColor(0xFFB0B8C8);
        subtitle.setTextSize(14);
        subtitle.setPadding(0, 0, 0, dp(12));
        root.addView(subtitle);

        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        mTabLocal = makeTab("本地浏览", true);
        mTabSmb = makeTab("SMB", false);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, dp(48), 1f);
        tlp.rightMargin = dp(8);
        mTabLocal.setLayoutParams(tlp);
        LinearLayout.LayoutParams tlp2 = new LinearLayout.LayoutParams(0, dp(48), 1f);
        mTabSmb.setLayoutParams(tlp2);
        mTabLocal.setOnClickListener(v -> setMode(MODE_LOCAL));
        mTabSmb.setOnClickListener(v -> setMode(MODE_SMB));
        tabs.addView(mTabLocal);
        tabs.addView(mTabSmb);
        root.addView(tabs);

        mStatus = new TextView(this);
        mStatus.setTextColor(0xFF8AB4F8);
        mStatus.setTextSize(14);
        mStatus.setPadding(0, dp(12), 0, dp(8));
        mStatus.setText("正在准备…");
        root.addView(mStatus);

        mSmbForm = buildSmbForm();
        mSmbForm.setVisibility(View.GONE);
        root.addView(mSmbForm);

        LinearLayout pathRow = new LinearLayout(this);
        pathRow.setOrientation(LinearLayout.HORIZONTAL);
        pathRow.setGravity(Gravity.CENTER_VERTICAL);

        Button up = makeButton("上级", 0xFF3C4043);
        LinearLayout.LayoutParams upLp = new LinearLayout.LayoutParams(dp(96), dp(44));
        up.setLayoutParams(upLp);
        up.setOnClickListener(v -> goUp());
        pathRow.addView(up);

        mPathView = new TextView(this);
        mPathView.setTextColor(0xFFE8EAED);
        mPathView.setTextSize(13);
        mPathView.setPadding(dp(12), 0, 0, 0);
        mPathView.setMaxLines(2);
        pathRow.addView(mPathView, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button refresh = makeButton("刷新", 0xFF1A73E8);
        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(dp(96), dp(44));
        rLp.leftMargin = dp(8);
        refresh.setLayoutParams(rLp);
        refresh.setOnClickListener(v -> reload());
        pathRow.addView(refresh);
        root.addView(pathRow);

        ScrollView scroll = new ScrollView(this);
        scroll.setPadding(0, dp(12), 0, 0);
        mFileList = new LinearLayout(this);
        mFileList.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(mFileList);
        root.addView(scroll, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        setContentView(root);

        Uri uri = getIntent() != null ? getIntent().getData() : null;
        if (uri != null && Intent.ACTION_VIEW.equals(getIntent().getAction())) {
            mPendingUri = uri;
            mStatus.setText("正在打开所选文件…");
        }

        if (needStoragePermission()) {
            requestPermissions(new String[]{Manifest.permission.READ_EXTERNAL_STORAGE}, REQ_PERM);
        } else {
            onReady();
        }
    }

    private LinearLayout buildSmbForm() {
        SharedPreferences sp = getPrefs();
        LinearLayout form = new LinearLayout(this);
        form.setOrientation(LinearLayout.VERTICAL);
        form.setPadding(0, 0, 0, dp(8));

        mHost = makeEdit(sp.getString("smb_host", "192.168.3.20"), "主机 IP");
        mShare = makeEdit(sp.getString("smb_share", "vr_cam_player"), "共享名");
        mUser = makeEdit(sp.getString("smb_user", "yuyoujiutian"), "用户名");
        mPass = makeEdit(sp.getString("smb_pass", "yuyoujiutian1"), "密码");
        mPass.setInputType(android.text.InputType.TYPE_CLASS_TEXT
                | android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD);

        form.addView(mHost);
        form.addView(mShare);
        form.addView(mUser);
        form.addView(mPass);

        Button connect = makeButton("连接 SMB", 0xFF1A73E8);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(48));
        lp.topMargin = dp(8);
        connect.setLayoutParams(lp);
        connect.setOnClickListener(v -> connectSmb());
        form.addView(connect);
        return form;
    }

    private EditText makeEdit(String value, String hint) {
        EditText e = new EditText(this);
        e.setText(value);
        e.setHint(hint);
        e.setTextColor(Color.WHITE);
        e.setHintTextColor(0xFF9AA0A6);
        e.setTextSize(15);
        e.setSingleLine(true);
        e.setBackgroundColor(0xFF1E1E28);
        e.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(6);
        e.setLayoutParams(lp);
        return e;
    }

    private Button makeTab(String text, boolean active) {
        Button b = makeButton(text, active ? 0xFF1A73E8 : 0xFF3C4043);
        return b;
    }

    private Button makeButton(String text, int color) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setTextSize(15);
        b.setAllCaps(false);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(color);
        bg.setCornerRadius(dp(8));
        b.setBackground(bg);
        return b;
    }

    private void setMode(int mode) {
        mMode = mode;
        styleTab(mTabLocal, mode == MODE_LOCAL);
        styleTab(mTabSmb, mode == MODE_SMB);
        mSmbForm.setVisibility(mode == MODE_SMB ? View.VISIBLE : View.GONE);
        reload();
    }

    private void styleTab(Button b, boolean on) {
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(on ? 0xFF1A73E8 : 0xFF3C4043);
        bg.setCornerRadius(dp(8));
        b.setBackground(bg);
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private SharedPreferences getPrefs() {
        return getSharedPreferences("osv_launcher", MODE_PRIVATE);
    }

    private boolean needStoragePermission() {
        if (Build.VERSION.SDK_INT >= 23) {
            return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                    != PackageManager.PERMISSION_GRANTED;
        }
        return false;
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        onReady();
    }

    private void onReady() {
        if (mPendingUri != null) {
            playUri(mPendingUri);
            return;
        }
        reload();
    }

    private void goUp() {
        if (mMode == MODE_LOCAL) {
            File root = Environment.getExternalStorageDirectory();
            File parent = mLocalDir != null ? mLocalDir.getParentFile() : null;
            if (parent != null && parent.exists()
                    && parent.getAbsolutePath().startsWith(root.getAbsolutePath())) {
                mLocalDir = parent;
            } else {
                mLocalDir = root;
                mStatus.setText("已在存储根目录");
            }
            reload();
        } else {
            if (mSmbPath == null || mSmbPath.isEmpty()) {
                mStatus.setText("已在共享根目录");
                return;
            }
            SmbRepository.Parsed p = SmbRepository.parse(mSmbPath);
            if (p.relative.isEmpty()) {
                mStatus.setText("已在共享根目录");
                return;
            }
            int idx = p.relative.lastIndexOf('/');
            mSmbPath = idx < 0 ? p.share : (p.share + "/" + p.relative.substring(0, idx));
            reload();
        }
    }

    private void connectSmb() {
        final String host = mHost.getText().toString().trim();
        final String share = mShare.getText().toString().trim();
        final String user = mUser.getText().toString().trim();
        final String pass = mPass.getText().toString();
        if (host.isEmpty() || share.isEmpty()) {
            Toast.makeText(this, "请填写主机和共享名", Toast.LENGTH_SHORT).show();
            return;
        }
        getPrefs().edit()
                .putString("smb_host", host)
                .putString("smb_share", share)
                .putString("smb_user", user)
                .putString("smb_pass", pass)
                .apply();
        mStatus.setText("正在连接 SMB…");
        mIo.execute(() -> {
            try {
                SmbRepository.get().connect(host, user, pass, "");
                SmbRepository.get().openShare(share);
                mSmbPath = share;
                runOnUiThread(() -> {
                    mStatus.setText("已连接 " + host + "/" + share);
                    reload();
                });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    mStatus.setText("连接失败: " + e.getMessage());
                    Toast.makeText(this, "SMB 连接失败", Toast.LENGTH_LONG).show();
                });
            }
        });
    }

    private void reload() {
        if (mMode == MODE_LOCAL) {
            loadLocal();
        } else {
            loadSmb();
        }
    }

    private void loadLocal() {
        if (mLocalDir == null || !mLocalDir.exists()) {
            mLocalDir = Environment.getExternalStorageDirectory();
        }
        mPathView.setText(mLocalDir.getAbsolutePath());
        mStatus.setText("正在列出本地文件夹…");
        final File dir = mLocalDir;
        mIo.execute(() -> {
            List<BrowserEntry> entries = listLocal(dir);
            runOnUiThread(() -> showEntries(entries, String.format(Locale.CHINA,
                    "本地 %d 项（仅文件夹与 .osv）", entries.size())));
        });
    }

    private List<BrowserEntry> listLocal(File dir) {
        List<BrowserEntry> out = new ArrayList<>();
        File[] children = dir.listFiles();
        if (children == null) return out;
        for (File child : children) {
            String name = child.getName();
            if (name.startsWith(".")) continue;
            if (child.isDirectory()) {
                if (name.equals("Android") || name.equals("cache")) continue;
                out.add(new BrowserEntry(BrowserEntry.Kind.DIR, name, child.getAbsolutePath(),
                        0, child.lastModified(), false));
            } else if (name.toLowerCase(Locale.US).endsWith(".osv")) {
                out.add(new BrowserEntry(BrowserEntry.Kind.OSV, name, child.getAbsolutePath(),
                        child.length(), child.lastModified(), false));
            }
        }
        Collections.sort(out, (a, b) -> {
            if (a.isDir() != b.isDir()) return a.isDir() ? -1 : 1;
            return a.name.compareToIgnoreCase(b.name);
        });
        return out;
    }

    private void loadSmb() {
        if (!SmbRepository.get().isConnected()) {
            mPathView.setText("未连接");
            mStatus.setText("填写账号后点「连接 SMB」");
            mFileList.removeAllViews();
            return;
        }
        final String path = mSmbPath;
        mPathView.setText("smb://" + SmbRepository.get().getHost() + "/" + path);
        mStatus.setText("正在列出 SMB…");
        mIo.execute(() -> {
            try {
                SmbRepository.Parsed p = SmbRepository.parse(path);
                List<BrowserEntry> entries = SmbRepository.get().list(p.share, p.relative);
                runOnUiThread(() -> showEntries(entries, String.format(Locale.CHINA,
                        "SMB %d 项（仅文件夹与 .osv）", entries.size())));
            } catch (Exception e) {
                runOnUiThread(() -> {
                    mStatus.setText("列出失败: " + e.getMessage());
                    mFileList.removeAllViews();
                });
            }
        });
    }

    private void showEntries(List<BrowserEntry> entries, String status) {
        mStatus.setText(status);
        mFileList.removeAllViews();
        if (entries.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("此目录下没有文件夹或 .osv 文件");
            empty.setTextColor(0xFF9AA0A6);
            empty.setTextSize(15);
            mFileList.addView(empty);
            return;
        }
        for (BrowserEntry e : entries) {
            mFileList.addView(makeRow(e));
            if (!e.isDir() && !e.smb) mThumbs.prefetchLocal(e);
        }
    }

    private View makeRow(BrowserEntry entry) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(10), dp(10), dp(10), dp(10));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xFF1E1E28);
        bg.setCornerRadius(dp(8));
        row.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        row.setLayoutParams(lp);

        ImageView thumb = new ImageView(this);
        thumb.setScaleType(ImageView.ScaleType.FIT_CENTER);
        LinearLayout.LayoutParams tip = new LinearLayout.LayoutParams(dp(72), dp(72));
        tip.rightMargin = dp(12);
        thumb.setLayoutParams(tip);
        GradientDrawable ph = new GradientDrawable();
        ph.setColor(entry.isDir() ? 0xFF3C4043 : 0xFF2A2A36);
        ph.setCornerRadius(dp(6));
        thumb.setBackground(ph);
        row.addView(thumb);

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        TextView name = new TextView(this);
        name.setText(entry.isDir() ? ("[目录] " + entry.name) : entry.name);
        name.setTextColor(Color.WHITE);
        name.setTextSize(16);
        col.addView(name);

        TextView meta = new TextView(this);
        if (entry.isDir()) {
            meta.setText("文件夹");
        } else {
            meta.setText(String.format(Locale.CHINA, "%.1f MB", entry.size / (1024f * 1024f)));
        }
        meta.setTextColor(0xFF9AA0A6);
        meta.setTextSize(13);
        col.addView(meta);
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        if (!entry.isDir()) {
            if (entry.smb) {
                mThumbs.bindSmb(thumb, entry, mSmbCache);
            } else {
                mThumbs.bind(thumb, entry, null);
            }
        }

        row.setOnClickListener(v -> {
            if (entry.isDir()) {
                if (entry.smb) {
                    mSmbPath = entry.path;
                } else {
                    mLocalDir = new File(entry.path);
                }
                reload();
            } else {
                playEntry(entry);
            }
        });
        return row;
    }

    private void playEntry(BrowserEntry entry) {
        if (!entry.smb) {
            playPath(entry.path);
            return;
        }
        // Fully cached → same as local
        if (mSmbCache.isReady(entry)) {
            mStatus.setText("本地缓存命中，正在播放…");
            playPath(mSmbCache.resolve(entry).getAbsolutePath());
            return;
        }
        mStatus.setText("正在打开 SMB 流式播放…");
        mIo.execute(() -> {
            try {
                final int fd = SmbStreamingSession.start(this, entry, mSmbCache);
                runOnUiThread(() -> {
                    mStatus.setText("播放: " + entry.name);
                    playFd(entry.name, fd);
                });
            } catch (Exception e) {
                android.util.Log.e("OsvSmb", "stream play failed", e);
                SmbStreamingSession.releaseCurrent();
                runOnUiThread(() -> {
                    mStatus.setText("SMB 播放失败: " + e.getMessage());
                    Toast.makeText(this, "无法播放: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        });
    }

    private void playPath(String path) {
        SmbStreamingSession.releaseCurrent();
        VrActivity.videoPath = path;
        VrActivity.videoFd = -1;
        startVr();
    }

    private void playFd(String displayName, int fd) {
        VrActivity.videoPath = displayName != null ? displayName : "";
        VrActivity.videoFd = fd;
        startVr();
    }

    private void playUri(Uri uri) {
        String path = tryResolvePath(uri);
        if (path != null && new File(path).exists()) {
            playPath(path);
            return;
        }
        try {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd == null) {
                Toast.makeText(this, "无法打开文件", Toast.LENGTH_LONG).show();
                return;
            }
            VrActivity.videoPath = queryDisplayName(uri);
            VrActivity.videoFd = pfd.detachFd();
            startVr();
        } catch (Exception e) {
            Toast.makeText(this, "打开失败: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                return c.getString(0);
            }
        } catch (Exception ignored) {
        }
        return uri.toString();
    }

    private String tryResolvePath(Uri uri) {
        if (uri == null) return null;
        if ("file".equalsIgnoreCase(uri.getScheme())) {
            return uri.getPath();
        }
        String p = uri.getPath();
        if (p != null && p.startsWith("/storage/")) {
            return p;
        }
        try {
            String docId = android.provider.DocumentsContract.getDocumentId(uri);
            if (docId != null && docId.contains(":")) {
                String[] parts = docId.split(":", 2);
                if ("primary".equalsIgnoreCase(parts[0])) {
                    return Environment.getExternalStorageDirectory().getAbsolutePath() + "/" + parts[1];
                }
                return "/storage/" + parts[0] + "/" + parts[1];
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private void startVr() {
        Intent intent = new Intent(this, VrActivity.class);
        intent.putExtra("video_path", VrActivity.videoPath);
        startActivity(intent);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }
}
