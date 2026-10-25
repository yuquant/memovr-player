# 官网 / 支持页 / 用户协议草稿

对应待办 **第 9 项**。Website URL 为商店必填类字段；Support / TOS 若填写则须可访问。  
下列文案可做成单页站点的不同锚点（例如 `index.html#support`），托管后替换占位 URL。

**默认联系邮箱：** 569721942@qq.com  

---

## A. 产品介绍页（Website）正文

### 中文

```
MemoVR
沉浸式 VR 相机素材播放器

在 Meta Quest 上浏览并播放本机、USB 与局域网 SMB 中的 VR 相机原片与 VR180 媒体。
支持收藏、排序与删除；不上传您的媒体到开发者服务器。

功能概览
• 本地 / USB / SMB 文件浏览与播放
• SBS ERP VR180（MP4 / JPG）
• 部分相机原片（如 .osv、QooCam 3 Ultra 上下鱼眼）与实时防抖
• 无广告、无分析 SDK

支持：569721942@qq.com
隐私政策：{{PRIVACY_POLICY_URL}}
```

### English

```
MemoVR
Immersive VR camera footage player

Browse and play VR camera originals and VR180 media from on-device storage, USB, and LAN SMB on Meta Quest.
Favorites, sorting, and delete are supported. Your media is not uploaded to the developer’s servers.

Highlights
• Local / USB / SMB browse & play
• SBS ERP VR180 (MP4 / JPG)
• Selected camera originals (e.g. .osv, QooCam 3 Ultra TB fisheye) with real-time stabilization
• No ads, no analytics SDKs

Support: 569721942@qq.com
Privacy Policy: {{PRIVACY_POLICY_URL}}
```

---

## B. 支持页（Support URL）

```
MemoVR Support

Before writing
1. Confirm the file format is supported (see in-app About / user guide).
2. For SMB: verify the share is reachable on Wi‑Fi and credentials are correct; grant read/write on the PC if you need delete.
3. For local/USB: grant All files access when prompted.

Contact
Email: 569721942@qq.com
Please include: Quest model, app version (e.g. 1.28.0-quest3), and a short description of the issue.

Privacy Policy: {{PRIVACY_POLICY_URL}}
Website: {{WEBSITE_URL}}
```

中文版：

```
MemoVR 支持

反馈前可先确认
1. 格式是否在支持列表内（见应用内「关于」/ 使用说明）。
2. SMB：头显与电脑是否在同一 Wi‑Fi、账号密码是否正确；需要删除时请在电脑上为共享开启读写。
3. 本地/USB：按系统提示授予「所有文件访问」。

联系
邮箱：569721942@qq.com
请注明：头显型号、应用版本（如 1.28.0-quest3）、问题简述。

隐私政策：{{PRIVACY_POLICY_URL}}
官网：{{WEBSITE_URL}}
```

---

## C. 简版用户协议 / Terms（可选 TOS URL）

若 Dashboard 要求 TOS，可用下列极简条款（非律师审阅稿，正式上架前可按需请人修订）：

```
MemoVR Terms of Use (Summary)

1. The app is provided for personal playback and management of media you own or are authorized to access.
2. You are responsible for the legality of media you open and for credentials you enter for LAN shares.
3. The software is provided “as is” without warranties of uninterrupted or error-free operation.
4. To the extent permitted by law, the developer is not liable for data loss from user-initiated delete or from third-party storage/SMB servers.
5. Store purchases and refunds follow Meta’s platform policies.
6. Contact: 569721942@qq.com
```

---

## D. 最小静态站结构建议

```
site/
  index.html          ← 产品介绍（Website URL）
  support.html        ← 支持页（Support URL）
  privacy.html        ← 可直接复制本目录 privacy_policy.html
  terms.html          ← 可选 TOS
```

GitHub Pages / Cloudflare Pages / 个人域名均可；**必须是稳定 HTTPS**。
