# Dashboard 权限用途说明（可粘贴）

对应待办 **第 8 项**。Meta 对 `MANAGE_EXTERNAL_STORAGE` 等敏感权限会人工审核，请用「文件管理」叙事，不要只写「播放视频」。

---

## MANAGE_EXTERNAL_STORAGE（所有文件访问）— 英文（推荐直接粘贴）

```
MemoVR is a VR media file browser and player for user-owned footage (including non-MediaStore formats such as .osv from VR cameras).

We need All files access to:
1) Browse arbitrary folders on device storage and USB/removable volumes (not limited to MediaStore galleries);
2) Open and play files outside the media library (e.g. .osv dual-fisheye camera originals);
3) Play user-selected MP4/JPEG media from those paths;
4) Delete files the user explicitly selects in the browser or during playback.

Scoped storage / MediaStore APIs cannot cover arbitrary folder browsing, .osv access, USB volume browsing, or user-initiated deletion across these locations. The app does not upload user media to our servers.
```

---

## MANAGE_EXTERNAL_STORAGE — 中文底稿（备用）

```
MemoVR 是面向用户自有素材的 VR 媒体文件浏览器与播放器（含 VR 相机原片 .osv 等非 MediaStore 格式）。

需要「所有文件访问」以便：
1）浏览本机存储与 USB/可移动卷上的任意目录（不限于系统媒体库）；
2）打开并播放媒体库之外的文件（例如双鱼眼相机原片 .osv）；
3）播放用户从上述路径选择的 MP4/JPEG；
4）删除用户在浏览页或播放中明确选择的文件。

分区存储 / MediaStore 无法完整覆盖任意目录浏览、.osv、USB 卷浏览及跨路径删除。应用不会将用户媒体上传到开发者服务器。
```

---

## 其他权限（若问卷问到，可简答）

| 权限 | 一句话用途 |
|------|------------|
| `INTERNET` | 连接用户指定的局域网 SMB 共享；本机环回 HTTP 辅助播放 |
| `ACCESS_NETWORK_STATE` / `ACCESS_WIFI_STATE` | 判断网络/Wi‑Fi 以便局域网 SMB 可用 |
| `READ_EXTERNAL_STORAGE`（maxSdk 32） | 旧系统上读取本地媒体 |
| `WRITE_EXTERNAL_STORAGE`（maxSdk 29） | 旧系统上删除等写入场景 |

---

## 提交时注意

- 勾选权限用途时与上文一致，避免「仅播放」与「可删除任意路径文件」矛盾。  
- 隐私政策中应同样写明该权限与「不上传」承诺（见 `privacy_policy_*.md`）。
