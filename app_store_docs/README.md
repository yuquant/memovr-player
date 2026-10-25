# MemoVR · Meta Quest / Horizon Store 上架文档包

对照仓库根目录 `Quest商店上架待办.md`。本目录只放**可离线准备**的文案与说明；需你在外网托管 URL、上传素材、实机自测的项仍在待办中勾选。

| 文件 | 对应待办 | 用途 |
|------|----------|------|
| `privacy_policy_zh.md` / `privacy_policy_en.md` | 7、10 | 隐私政策正文（中/英） |
| `privacy_policy.html` | 7 | 可直接放到 GitHub Pages / 任意静态托管的 HTTPS 页 |
| `permission_justification.md` | 8 | Dashboard 权限用途说明（可粘贴） |
| `store_listing_zh.md` / `store_listing_en.md` | 11 | 短/长描述、关键词、分类建议 |
| `website_support_draft.md` | 9 | 官网 / 支持页 / 用户协议草稿 |
| `product_page.html` | 9 | 可托管的产品介绍 + 支持页（Website / Support） |
| `content_rating_notes.md` | 12 | 内容分级与内容政策自检 |
| `open_source_licenses.md` | 21 | 第三方开源许可说明 |
| `dashboard_checklist.md` | 18、19 | Dashboard 字段填写清单与粘贴位 |

## 已托管地址（GitHub Pages）

仓库：[yuquant/memovr](https://github.com/yuquant/memovr)  

| 用途 | URL |
|------|-----|
| Website | https://yuquant.github.io/memovr/ |
| Privacy Policy | https://yuquant.github.io/memovr/privacy_policy.html |
| Support | https://yuquant.github.io/memovr/#support-en |

## 占位符（其他文案文件）

若文档里仍写着占位符，可替换为上表地址：

- `{{PRIVACY_POLICY_URL}}` → `https://yuquant.github.io/memovr/privacy_policy.html`  
- `{{WEBSITE_URL}}` → `https://yuquant.github.io/memovr/`  
- `{{SUPPORT_URL}}` → `https://yuquant.github.io/memovr/#support-en`  
- `{{CONTACT_EMAIL}}` — 默认 `569721942@qq.com` 

## 建议发布顺序

1. 把 `privacy_policy.html`（或 md 渲染页）托管为 HTTPS，得到 Privacy Policy URL。  
2. 用 `website_support_draft.md` 做简版官网与支持页（可同一域名）。  
3. 在 Meta Developer Dashboard 按 `dashboard_checklist.md` 粘贴描述、权限说明、链接。  
4. 商店 Logo/截图仍需按 Meta Asset 规范单独导出上传（本仓 `MemoVR沉浸式视觉徽标.png` 可作源图；透明底 Logo 若审核要求需另出一版）。
