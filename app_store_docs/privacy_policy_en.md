# MemoVR Privacy Policy

**Effective date:** 2026-10-25  
**App name:** MemoVR  
**Developer:** yuyoujiutian (鱼游九天)  
**Contact:** 569721942@qq.com  

This policy explains how MemoVR (“the App”) handles information related to your privacy. By using the App, you acknowledge this policy.

---

## 1. What we collect

**The App does not upload your media files, browsing history, or account credentials to the developer’s servers.**  
The current build does not integrate advertising, analytics, or crash-reporting SDKs.

The App only processes the following data **on your device** (and on LAN devices you choose to connect to):

| Data | Where stored | Purpose |
|------|----------------|---------|
| Local / USB media | Your device or external storage | Browse, play, favorite, delete — not uploaded |
| Favorites, sort order, playback settings | On-device SharedPreferences / app-private storage | Local preferences only |
| SMB host address, username, password | On-device SharedPreferences | Remembered per host for reconnection; **not sent to any cloud service operated by us** |
| Thumbnail / temp caches | App cache | Faster browsing; cleared on uninstall or clear-data |

Network / Wi‑Fi related permissions are used to reach **your** LAN SMB shares and normal system networking — **not** to send your content to the developer.

---

## 2. How we use data

- **Playback & browsing:** Read videos/photos you select from local, USB, or SMB paths (including `.osv`, MP4, JPEG, etc.).  
- **File management:** With your grant, browse arbitrary folders, open files outside MediaStore (e.g. `.osv`), and delete items you choose.  
- **SMB:** Use credentials you enter to connect to LAN shares; credentials stay on-device for later sign-in.  
- **Local loopback proxy:** For some streaming playback, the App may briefly run an HTTP server on `127.0.0.1` (hence cleartext traffic is allowed in the manifest). That traffic **does not leave the device** and is not sent to an external server operated by us.

---

## 3. Sharing and sale

We **do not sell** your personal data.  
We **do not** send your media or SMB credentials to advertisers or analytics vendors.  
Meta / Android may process system-level data under their own policies; this document covers MemoVR’s own behavior only.

---

## 4. Retention and deletion

- Uninstall the App, or clear app storage in system settings, to remove local preferences, cached SMB credentials, and app caches.  
- Original files on device storage or SMB servers remain under your control; uninstalling does not delete those files unless you deleted them inside the App.  
- For store / support requests: **569721942@qq.com**.

---

## 5. Children’s privacy

The App is for general audiences and does not knowingly collect information from children under 13. Contact us if you believe a child provided information; the App typically has no cloud account data to erase.

---

## 6. Permissions (summary)

- **All files access (`MANAGE_EXTERNAL_STORAGE`):** Browse any folder, open non-MediaStore files such as `.osv`, play media, and delete user-selected files. Scoped storage cannot cover these flows completely.  
- **Internet / Wi‑Fi:** LAN SMB and on-device loopback playback helpers.  
- **Legacy storage permissions (maxSdkVersion-limited):** Local file access on older Android versions only.

See `permission_justification.md` for Dashboard paste text.

---

## 7. Changes

Material updates will revise the effective date. Please check the hosted policy linked from the store page. Continued use after an update constitutes acceptance.

---

## 8. Contact

- Developer: yuyoujiutian (鱼游九天)  
- Email: 569721942@qq.com  

After hosting, put this page’s public HTTPS URL in the Meta Developer Dashboard **Privacy Policy URL** field.
