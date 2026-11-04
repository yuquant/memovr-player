# MemoVR Player · Meta Quest / Horizon Store 上架待办

对照 [Meta Quest VRC](https://developers.meta.com/horizon/resources/publish-quest-req/) 与当前仓库状态整理。  
目标：功能尽量不变的前提下，达到可上传、可过审。

图例：`[x]` 已完成 · `[ ]` 待办 · `[~]` 建议项（非硬门槛，但强烈建议）

---

## 已完成（本轮相关）

- [x] Quest `compileSdk` / `targetSdk` → **34**（新 Dashboard 应用上传要求）
- [x] 存储权限收敛：保留 `MANAGE_EXTERNAL_STORAGE`，去掉多余 `READ_MEDIA_VIDEO`；旧 API 用 `maxSdkVersion` 限制 READ/WRITE
- [x] 版本 **1.28.1**（`versionCode` 1281）及变更记录
- [x] 冷启动进收藏打开 SMB 文件：进入收藏即绑定 Wi‑Fi
- [x] 屏幕方向：`LauncherActivity` 补 `android:screenOrientation="landscape"`（上传校验报「APK 屏幕方向不是横向」）

---

## 一、打包与签名（上传硬门槛）

### 1. [x] 正式 keystore + `assembleQuestRelease`

**要做什么**

1. 用 `keytool` 生成发布用 keystore（`.jks`），妥善备份密码与文件（丢了无法更新同一应用）。
2. 在 `android/build.gradle`（或 `keystore.properties`，且勿提交密码）配置 `signingConfigs.release`。
3. 把 `buildTypes.release.signingConfig` 从现在的 `signingConfigs.debug` 改成正式配置。
4. 执行：`.\gradlew.bat assembleQuestRelease`，产物在 `android/build/outputs/apk/quest/release/`。

**本机状态（2026-10-26）**

- 已生成 `android/keystore/memovr-release.jks` + `android/keystore.properties`（均已 gitignore，**请自行备份到安全位置**）。
- `build.gradle`：存在 `keystore.properties` 时 release 用正式签名，否则回退 debug（方便无密钥的克隆构建）。
- 模板：`android/keystore.properties.example`。
- 产物：`android/build/outputs/apk/quest/release/MemoVR-quest-release.apk`（1.28.5-quest3 / versionCode 1285）。
- 证书 SHA-256：`2D:B2:55:31:AD:5C:8D:DE:82:05:FD:4D:8F:ED:98:3D:B0:4D:58:E5:96:83:5B:50:0E:E0:CF:F2:BA:C4:BB:F5`

**作用**

商店不接受 debug 签名包。正式证书用于证明「以后每个更新都是你发的」，也是上传校验的基本条件。

---

### 2. [x] 确认 APK Signature Scheme **v2**

**要做什么**

打完 release 后执行（路径按本机 SDK）：

```bat
apksigner verify --verbose 你的-quest-release.apk
```

确认输出中有 **Verified using v2 scheme**（可同时有 v3）。若只有 v1，检查签名配置与 AGP 打包选项。

**本机校验**：`Verified using v2 scheme (APK Signature Scheme v2): true`（v1=false）。

**作用**

对应 **VRC.Quest.Packaging.2**：无 v2 签名时，上传或审核阶段会被拒。

---

### 3. [x] 确认 release 包不可调试、仅 64 位、体积合规

**要做什么**

- Manifest / 构建结果中 `android:debuggable` 为 false（未显式写 true）。
- ABI 保持仅 `arm64-v8a`（工程已满足）。
- APK &lt; 1 GB（本应用通常远小于此）。

**本机校验**

- `debuggable` 未开启。
- `native-code: arm64-v8a` only（已在 `packagingOptions` 排除 OpenXR AAR 带来的 armeabi-v7a/x86/x86_64）。
- APK ≈ 10 MB ≪ 1 GB。

**作用**

对应 Packaging.1 / .5 / .6：debug 包、32 位、超大包无法上架。

---

## 二、Manifest 与小修补

### 4. [x] `headtracking` 补上 `android:version="1"`

**要做什么**

在 `AndroidManifest.xml` 中改为：

```xml
<uses-feature
    android:name="android.hardware.vr.headtracking"
    android:required="true"
    android:version="1" />
```

**作用**

符合 [Release Manifest](https://developers.meta.com/horizon/resources/publish-mobile-manifest/) 对沉浸式应用的推荐写法，降低 Packaging.1 被挑的风险。

---

### 4b. [x] 主 Activity（`LauncherActivity`）声明 landscape 屏幕方向

**问题**

上传 Dashboard 报「APK 屏幕方向不是横向 (android:screenOrientation in AndroidManifest.xml)」。校验看的是带 `MAIN` / `LAUNCHER` 的 `LauncherActivity`：它此前完全没有 `android:screenOrientation`，即 unspecified，被判为「非横向」；只有 `VrActivity` 写了 `landscape`。

**改法**

`android/app/AndroidManifest.xml` 的 `LauncherActivity` 加 `android:screenOrientation="landscape"`（与 `VrActivity` 一致）。保留 `android:resizeableActivity="true"` 与 `layout` 尺寸，2D 面板仍按 Horizon OS 自由窗口缩放（自由窗口下系统忽略方向请求，不会影响面板拉伸）。

**本机校验**

```bat
aapt2 dump xmltree 你的-quest-release.apk --file AndroidManifest.xml | findstr screenOrientation
```

两个 activity 都应出现 `screenOrientation(0x0101001e)=0`（0 = landscape）。

**本机状态（2026-11-04）**

- 已改并重打 `assembleQuestRelease`（`-x lintVitalQuestRelease`）；`versionCode` 已 bump 到 1294 / `1.28.14`（上次 1293 上传在校验阶段即被拒，未占用版本号）。
- 权限收敛：显式剥离 `READ_MEDIA_AUDIO`、`ACCESS_MEDIA_LOCATION`、`READ_MEDIA_VISUAL_USER_SELECTED`；合并器告警确认依赖图中本无这三条声明，最终 APK 只声明存储与网络权限。
- **1.28.15 / 1295 进一步收敛**：Quest 跑 Android 14，`READ/WRITE_EXTERNAL_STORAGE`（maxSdk 32/29）在设备上本就不会被请求，已从主清单移到 `manifests/pico`（Pico 仍需），Quest 清单加 `tools:node="remove"` 兜底。最终 Quest APK 只声明：网络 3 条 + `MANAGE_EXTERNAL_STORAGE` + OpenXR 2 条，提审时敏感权限只剩 all-files access。
- 版本号以 `android/build.gradle` 的 `defaultConfig` 为准（会覆盖清单里的 `android:versionCode`），改版本时两处都要同步。
- 校验结果：`LauncherActivity` / `VrActivity` 均为 `screenOrientation=0`；v2 签名通过，仅 `arm64-v8a`，`targetSdk 34`。
- 注意：`assembleQuestRelease` 会先跑 `lintVitalQuestRelease`，当前会因 `defaultConfig` 里给 Pico 用的 `targetSdkVersion 29` 报 `ExpiredTargetSdkVersion`（fatal）。只打 Quest 包时用 `.\gradlew.bat assembleQuestRelease -x lintVitalQuestRelease` 跳过；不要为此把 Pico 的 targetSdk 提到 34。

**作用**

满足上传校验对沉浸式应用「横向」的要求，避免卡在第一步无法进入审核队列。

---

### 5. [x] OpenXR `applicationName` 从 `HelloXR` 改为 `MemoVR Player`

**要做什么**

修改 `android/app/openxr_program.cpp` 里 `createInfo.applicationInfo.applicationName`（当前为 `"HelloXR"`），改为与产品一致的名称（如 `MemoVR Player`）。

**作用**

系统/调试信息里显示正确应用名；避免审核或诊断时看起来仍像未改名的示例工程。

---

### 6. [x] 应用图标资源（`android:icon`）

**要做什么**

1. 准备应用图标（可用仓库内 `MemoVR沉浸式视觉徽标.png` 导出多密度）。
2. 放到 `android/app/res/mipmap-*`（或 drawable）。
3. 在 `<application>` 上设置 `android:icon`（及可选 `roundIcon`）。

**作用**

库 / 系统面板显示品牌图标；商店与设备体验一致。无图标时界面像「未完成应用」。

---

## 三、隐私、权限说明与法务文案

> 文案底稿在 `app_store_docs/`。公开页已托管到 [yuquant/memovr](https://github.com/yuquant/memovr) → GitHub Pages。  
> - Website: https://yuquant.github.io/memovr/  
> - Privacy: https://yuquant.github.io/memovr/privacy_policy.html  
> - Support: https://yuquant.github.io/memovr/#support-en  

### 7. [x] 隐私政策网页（必填 URL）

**要做什么**

1. 写一份隐私政策并托管为可公开访问的 HTTPS 页面（个人站点、Notion 公开页、GitHub Pages 等均可，需稳定）。
2. 至少写清：
   - 收集什么（例如：本地不上传内容；SMB 账号密码仅存本机 SharedPreferences；无广告/分析 SDK 则如实写「不收集」）
   - 如何使用
   - 用户如何要求删除（如：卸载应用 / 清除应用数据 / 联系邮箱）
3. 在 Meta Developer Dashboard 填 **Privacy Policy URL**。

**作用**

对应 **VRC.Quest.Privacy.1–4**：无有效隐私政策链接无法过审。

---

### 8. [ ] 提交时填写 `MANAGE_EXTERNAL_STORAGE` 用途说明

**要做什么**

Dashboard 提交若提示权限 justification，用「文件管理」叙事（不要只写「播放视频」），例如：

> 本地/USB 任意目录浏览；打开非 MediaStore 的 `.osv`；播放 mp4/jpg；用户删除所选文件。分区存储无法覆盖。

**作用**

该权限属 **需人工审核**；说明不充分会被 Security.2 卡住。代码已按「保留全盘」收敛，剩下主要是文案。

---

### 9. [x] 官网 / 支持页 /（可选）用户协议 URL

**要做什么**

- **Website URL**（Publishing.1）：指向有效产品或介绍页。
- **Support URL**（若填写）：指向有效帮助/联系页（可用邮箱说明页）。
- TOS：若有则填有效链接。

**作用**

商店页合规；用户与审核可找到支持渠道。Website 为必填类要求。

---

### 10. [~] SMB 凭据存储与 cleartext 的隐私表述

**要做什么**

在隐私政策中如实写：局域网 SMB 用户名/密码存本机；`usesCleartextTraffic` 用于本地环回代理等，不把用户媒体上传到你的服务器（若属实）。

**作用**

避免 Privacy / 数据保护问卷与实现不符；不是改功能，是说清楚。

---

## 四、商店素材与文案（Asset / Publishing）

### 11. [ ] Logo、封面、截图、简介、关键词

**要做什么**

在 Developer Dashboard 按规范上传，并遵守：

- Logo 透明底（Asset.1）
- 截图真实反映应用，无额外水印/乱加 Logo（Asset.5）
- **素材中不要出现 Pico 或其他非 Meta 头显/手柄**（Asset.6 / Functional.6）
- 短/长描述、关键词与应用内容一致，符合内容与品牌规范

**作用**

大量应用死在素材 VRC；技术过了也可能因截图/文案被拒。

---

### 12. [ ] 内容分级与内容政策自检

**要做什么**

- 按 Dashboard 问卷如实分级。
- 确认商店页与应用内不推广色情等违禁内容；本应用播放用户自有媒体，描述写成「VR 相机素材播放器 / 文件浏览器」，避免违规暗示。

**作用**

对应 **VRC.Content.*** 与 Content Guidelines；描述不当会直接拒审。

---

## 五、功能与体验向 VRC（需实机自测）

### 13. [ ] Local 空间：重置正前方朝向（Functional.9）

**要做什么**

当前参考空间为 Local。需提供用户可触发的「重置朝向 / Recenter」（例如系统 Recenter 是否已足够，或应用内提供）。在 Quest 上按 [VRC 测试步骤](https://developers.meta.com/horizon/resources/vrc-quest-functional-9/) 自测。

**作用**

沉浸式应用硬性要求之一；不满足会挂功能审核。

---

### 14. [ ] 失焦行为（Input.4 / focusaware）

**要做什么**

Manifest 已有 `com.oculus.vr.focusaware=true`。实机验证：弹出系统菜单 / 失焦时仍继续渲染、隐藏手柄、忽略输入；恢复焦点后正常。

**作用**

对应 Input.4；声明了 focusaware 但行为不对仍会失败。

---

### 15. [ ] 系统暂停时暂停播放（Functional.2）

**要做什么**

单机应用在 Horizon OS 请求 pause 时，应暂停音视频（进后台、系统叠加层等场景），回来可恢复。

**作用**

避免后台仍播声音/占资源，属于功能审核项。

---

### 16. [ ] 多用户账号（Functional.12）

**要做什么**

在头显切换/添加 Meta 账号后安装运行，确认各用户数据隔离、应用可完整使用（收藏、设置等按 Android 多用户常规行为）。

**作用**

商店要求多 entitled 用户场景下功能完整。

---

### 17. [ ] 无崩溃、加载与帧率自测（Functional.1 / Performance）

**要做什么**

按 [Store test plan](https://developers.meta.com/horizon/resources/publish-quest-req/) 自测：安装、冷启动、本地/USB/SMB、收藏、删除、权限拒绝后不卡死；启动 4 秒内有头显画面或加载提示；常用刷新率下可接受。

**作用**

技术审核主路径；崩溃、卡死、黑屏过久会直接失败。

---

## 六、账号、Dashboard 与提交流程

### 18. [ ] Meta 开发者账号与应用页

**要做什么**

1. 注册/登录 [Meta Horizon Developer Dashboard](https://developers.meta.com/manage/)。
2. 创建应用（**2026-03-01 后新建应用必须 target 34**，你们已满足）。
3. 填分类、交互方式（Sitting/Standing 等）、输入（Touch）等元数据。

**作用**

没有 Dashboard 应用页就无法上传二进制与提交审核。

---

### 19. [ ] 上传 release APK 并走完整提交清单

**要做什么**

上传 `assembleQuestRelease` 产物 → 填隐私政策/权限说明/素材 → 提交审核。预留至少约两周缓冲。

**作用**

官方提交流程；审核可能卡在第一条违规处，清单越齐越省来回。

---

## 七、建议项（非必须，但利于过审与防盗版）

### 20. [~] Platform Entitlement 校验（Security.1，推荐）

**要做什么**

接入 Meta Platform SDK，启动约 10 秒内做 entitlement check；失败则退出或进入受限演示。

**作用**

现为推荐非强制；可防旁加载盗版，并便于后续用需 User ID 的平台能力。

---

### 21. [~] 第三方开源许可说明

**要做什么**

在关于页或独立页面列出 smbj、OpenXR Loader、Oboe、BouncyCastle 等许可证（注意工程 packaging 曾 exclude `META-INF/LICENSE*`）。

**作用**

合规与透明度；部分审核/用户会关注。

---

### 22. [~] 发布流水线脚本化

**要做什么**

用正式签名打 Quest release、校验 v2、（可选）打 tag / GitHub Release。仓库若有 `scripts/` 发布脚本可对齐 1.28.0+ 流程。

**作用**

减少漏签 debug、漏升版本号等问题。

---

## 建议执行顺序

| 顺序 | 项 | 原因 |
|------|----|------|
| 1 | 正式签名 + Quest Release + 验 v2 | 没有合格包，后面都无法上传 |
| 2 | 隐私政策 + 官网/支持页 | Dashboard 必填 |
| 3 | 图标 + 商店素材文案 | 上传后才能组提交包 |
| 4 | Manifest 小修（headtracking / HelloXR） | 成本低，减少 Packaging 风险 |
| 5 | 权限 justification 底稿 | 提交时直接粘贴 |
| 6 | Functional.9 / 失焦 / 暂停 / 多用户 / 稳定性 实机清单 | 技术审核 |
| 7 | Dashboard 创建应用并提交 | 收尾 |
| 8 | Entitlement、开源声明 | 有余力再做 |

---

## 参考链接

- [VRC 总览](https://developers.meta.com/horizon/resources/publish-quest-req/)
- [Release Manifest](https://developers.meta.com/horizon/resources/publish-mobile-manifest/)
- [需审核权限](https://developers.meta.com/horizon/resources/permissions-review-required/)
- [上传概述](https://developers.meta.com/horizon/resources/publish-upload-overview/)
- [提交应用](https://developers.meta.com/horizon/resources/publish-submit/)

---

*文档对应仓库状态：约 1.28.5（含正式 release 签名、PNG 静图、大图缩略图 OOM 修复）。完成某项后可把 `[ ]` 改成 `[x]`。*
