package com.vrcam.osvplayer;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

public class LauncherActivity extends Activity {
    private static final int REQ_PERM = 1001;
    private static final int REQ_PICK = 1002;

    private LinearLayout mFileList;
    private TextView mStatus;
    private Uri mPendingUri;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xFF101018);
        int pad = dp(24);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("OSV VR 播放器");
        title.setTextColor(Color.WHITE);
        title.setTextSize(28);
        title.setPadding(0, 0, 0, dp(8));
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Pico 4 · 大疆 Osmo 360 双目 190° 鱼眼");
        subtitle.setTextColor(0xFFB0B8C8);
        subtitle.setTextSize(16);
        subtitle.setPadding(0, 0, 0, dp(16));
        root.addView(subtitle);

        mStatus = new TextView(this);
        mStatus.setTextColor(0xFF8AB4F8);
        mStatus.setTextSize(15);
        mStatus.setPadding(0, 0, 0, dp(16));
        mStatus.setText("正在准备…");
        root.addView(mStatus);

        Button browse = makeButton("浏览文件");
        browse.setOnClickListener(v -> pickFile());
        root.addView(browse);

        Button refresh = makeButton("刷新列表");
        LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) refresh.getLayoutParams();
        if (lp != null) {
            lp.topMargin = dp(12);
            refresh.setLayoutParams(lp);
        } else {
            LinearLayout.LayoutParams nlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(56));
            nlp.topMargin = dp(12);
            refresh.setLayoutParams(nlp);
        }
        refresh.setOnClickListener(v -> scanFiles());
        root.addView(refresh);

        TextView listLabel = new TextView(this);
        listLabel.setText("本机 .osv 文件");
        listLabel.setTextColor(0xFFE8EAED);
        listLabel.setTextSize(16);
        listLabel.setPadding(0, dp(20), 0, dp(8));
        root.addView(listLabel);

        ScrollView scroll = new ScrollView(this);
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

    private Button makeButton(String text) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setTextSize(18);
        b.setAllCaps(false);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xFF1A73E8);
        bg.setCornerRadius(dp(8));
        b.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(56));
        b.setLayoutParams(lp);
        return b;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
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
        scanFiles();
    }

    private void pickFile() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                "video/*", "video/mp4", "application/octet-stream", "*/*"});
        startActivityForResult(intent, REQ_PICK);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_PICK && resultCode == RESULT_OK && data != null && data.getData() != null) {
            playUri(data.getData());
        }
    }

    private void scanFiles() {
        mStatus.setText("正在扫描 .osv …");
        mFileList.removeAllViews();
        new Thread(() -> {
            List<File> files = new ArrayList<>();
            File[] roots = new File[]{
                    Environment.getExternalStorageDirectory(),
                    new File("/sdcard"),
                    new File("/storage/emulated/0"),
                    new File("/mnt/sdcard")
            };
            for (File root : roots) {
                if (root != null && root.exists()) {
                    walk(root, files, 0, 4);
                }
            }
            Collections.sort(files, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
            runOnUiThread(() -> {
                mFileList.removeAllViews();
                if (files.isEmpty()) {
                    mStatus.setText("未找到 .osv。可用「浏览文件」手动选择。");
                    TextView empty = new TextView(this);
                    empty.setText("把 Osmo 360 的 .osv 放到内部存储后点刷新。");
                    empty.setTextColor(0xFF9AA0A6);
                    empty.setTextSize(15);
                    mFileList.addView(empty);
                    return;
                }
                mStatus.setText(String.format(Locale.CHINA, "找到 %d 个文件，点选即可以 190° 鱼眼双目播放", files.size()));
                for (File f : files) {
                    mFileList.addView(makeFileRow(f));
                }
            });
        }).start();
    }

    private void walk(File dir, List<File> out, int depth, int maxDepth) {
        if (dir == null || depth > maxDepth) return;
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File child : children) {
            if (child.isDirectory()) {
                String name = child.getName();
                if (name.startsWith(".") || name.equals("Android") || name.equals("cache")) continue;
                walk(child, out, depth + 1, maxDepth);
            } else {
                String n = child.getName().toLowerCase(Locale.US);
                if (n.endsWith(".osv") || n.endsWith(".mp4")) {
                    if (n.endsWith(".osv") || child.length() > 20 * 1024 * 1024) {
                        boolean dup = false;
                        for (File e : out) {
                            if (e.getAbsolutePath().equals(child.getAbsolutePath())) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) out.add(child);
                    }
                }
            }
        }
    }

    private View makeFileRow(File file) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(dp(16), dp(14), dp(16), dp(14));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xFF1E1E28);
        bg.setCornerRadius(dp(8));
        row.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(10);
        row.setLayoutParams(lp);

        TextView name = new TextView(this);
        name.setText(file.getName());
        name.setTextColor(Color.WHITE);
        name.setTextSize(17);
        row.addView(name);

        TextView meta = new TextView(this);
        meta.setText(String.format(Locale.CHINA, "%s   %.1f MB",
                file.getParent(), file.length() / (1024f * 1024f)));
        meta.setTextColor(0xFF9AA0A6);
        meta.setTextSize(13);
        row.addView(meta);

        row.setOnClickListener(v -> playPath(file.getAbsolutePath()));
        return row;
    }

    private void playPath(String path) {
        VrActivity.videoPath = path;
        VrActivity.videoFd = -1;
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
}
