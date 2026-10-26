# Meta Developer Dashboard 填写清单

对应待办 **第 18、19 项**。二进制包与实机自测不在本文范围；此处只整理「文案与链接」粘贴位。

---

## 1. 应用基本信息

| 字段 | 建议填写 |
|------|----------|
| App name | MemoVR |
| Package / Application ID | `com.vrcam.osvplayer` |
| Version（示例） | `1.28.0` / versionCode `1280`（Quest flavor 显示名可能带 `-quest3`） |
| Developer display | 鱼游九天 / yuyoujiutian |
| Contact email | 569721942@qq.com |

---

## 2. 必填 / 高优先级链接

| Dashboard 字段 | 文档来源 | 状态 |
|----------------|----------|------|
| Privacy Policy URL | https://yuquant.github.io/memovr/privacy_policy.html | 已托管 |
| Website URL | https://yuquant.github.io/memovr/ | 已托管 |
| Support URL | https://yuquant.github.io/memovr/#support-en | 已托管（同页锚点） |
| Terms of Service | `website_support_draft.md` C 节 | 可选，尚未单独上线 |

---

## 3. 描述与关键词

- 英文短/长描述、关键词 → `store_listing_en.md`  
- 中文（若 Dashboard 支持本地化）→ `store_listing_zh.md`  
- 提交前再读一遍：无 Pico、无成人暗示、强调「用户自有素材」

---

## 4. 权限 justification

- 整段粘贴 → `permission_justification.md` 英文块  
- 与隐私政策「所有文件访问」章节保持一致

---

## 5. 内容分级

- 按 `content_rating_notes.md` 如实答问卷  
- 应用类型：用户自有媒体播放/文件管理，无内置片库、无社交 UGC

---

## 6. 二进制与打包（提醒，非本文产出）

- [x] 正式 keystore 签名的 `assembleQuestRelease`  
- [x] `apksigner` 确认 **v2**  
- [x] `debuggable=false`、仅 `arm64-v8a`、体积 &lt; 1GB  
- [x] Manifest：`headtracking` version=1、图标、OpenXR 名 MemoVR（代码侧已处理 4–6）

---

## 7. 商店素材（提醒）

- [ ] 透明底 Logo（源图：仓库 `MemoVR沉浸式视觉徽标.png`，建议另出透明版）  
- [ ] 封面与截图（真实 UI，仅 Meta 头显）  
- [ ] 与 `store_listing_*.md` 描述一致  

---

## 8. 开源说明（建议）

- 链接或附页：`open_source_licenses.md`  
- 或官网 `/licenses` 路径

---

## 粘贴顺序建议

1. 先上线 Privacy + Website（否则提交页常卡住）  
2. 填短/长描述与关键词  
3. 贴权限说明  
4. 做内容分级问卷  
5. 上传 APK 与图片素材  
6. 最后 Submit（预留约两周缓冲）
