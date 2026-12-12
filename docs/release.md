# 版本、发版与分支

版本号规则、构建产物、GitHub Release、CI 与分支策略。工具链与环境安装见 **[build.md](build.md)**。

## 版本号

只有一个来源：`android/build.gradle` 的

```gradle
def appVersionName = "1.33.1"
```

`versionCode` 由它自动推导，不手写、也不写进 `AndroidManifest.xml`（清单里的值会被 Gradle 覆盖，已删除）：

```
versionCode = major*10000 + minor*100 + patch
1.28.15 → 12815      1.29.0 → 12900      1.33.1 → 13301
```

两个 flavor 共用同一个号；Quest 通过 `versionNameSuffix "-quest3"` 只在显示名上区分。**不要**给两个
flavor 分别编号。

> 旧规则 `1280 + patch` 在 1.29.0 会算出 1290（小于已上架的 1295）导致商店拒收，才换成上面的公式。

## 发版

一键发版（改版本号 → 构建 pico + quest release → 验签 → 提交 → tag → 推送 → `gh release`）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Version 1.33.1 -NotesFile 发布说明.md
```

脚本内部依次做：

```text
1. 校验版本号大于当前版本（按上面的公式比较），否则报错
2. 改 android/build.gradle 的 appVersionName
3. 构建两个 flavor 的 release、验签、暂存到 dist\
4. git add android/build.gradle && git commit -m "<版本号> ..."
5. git tag -a v<版本号> && git push origin HEAD && git push origin v<版本号>
6. gh release create v<版本号> --title <版本号> --notes-file <发布说明> dist\*.apk
```

| 参数 | 作用 |
|------|------|
| `-Version <x.y.z>` | 目标版本号，必填，必须大于当前版本 |
| `-NotesFile <path>` | Release 正文文件；不传则用版本号当正文 |
| `-DryRun` | 只打印计划，不改文件、不构建 |
| `-Yes` | 跳过二次确认 |
| `-SkipPush` | 只改版本号并构建，不提交 / 不 tag / 不推送 |
| `-SkipUpload` | 做到 tag 为止，不创建 GitHub Release |
| `-AllowDirty` | 允许工作区有其它未提交改动（默认拒绝，避免脏改动进 tag） |

发布前需要：

- `git` 已配置 `user.name` 与 `user.email`
- 已安装 [GitHub CLI](https://cli.github.com/) 并执行过 `gh auth login`（没有 `gh` 时脚本跳过 Release 上传并提示手动上传）
- 当前分支是要发布的分支（一般是 `main`），tag `v<版本号>` 尚不存在
- 本地有 `android/keystore.properties` 与正式 keystore（签名密钥不进 CI、不进版本库）

成功后地址形如 `https://github.com/yuquant/vr-player/releases/tag/v1.33.1`，
附件是两个包：`MemoVR-1.33.1-pico-release.apk`、`MemoVR-1.33.1-quest-release.apk`。

发布说明写什么、模板放在哪，见 `dist/Release-Notes-<版本>.md` 的历史例子（`dist/` 已 gitignore，
发版前临时放一份，脚本读它作为 Release 正文）。

## 只构建、不发版

给测试同事出包，或者只想确认四个变体都能编过：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Release   # 或 Debug / Both
```

产物按版本号暂存到 `dist/MemoVR-<版本>-<flavor>-<type>.apk`，并对每个 release 包执行
`apksigner verify --verbose`，必须看到 **v2 scheme: true**，否则脚本直接失败。

## 只提交并推送

```powershell
scripts\git-push.bat -Message "说明这次改了什么"
```

等价于 `git add -u && git commit -m "..." && git push origin HEAD`（只提交已跟踪文件的改动，
不会把未跟踪文件加进来）。

## 产物与约定

| 项 | 值 |
|----|-----|
| 构建产物 | `android/build/outputs/apk/{pico,quest}/{debug,release}/MemoVR-*.apk` |
| 发版暂存 | `dist/MemoVR-<版本>-<flavor>-<type>.apk`（已 gitignore） |
| 校验 | `apksigner verify --verbose <apk>` 需 v2 scheme: true（脚本强制检查） |
| tag | `v<版本>`，一个 tag 同时对应两个平台的包；不要 `v1.33.1-pico` 这种平台后缀 |
| 上传 | PICO Store 用 pico 包，Meta Quest Store 用 quest 包，两者同版本号 |

签名相关：`android/keystore.properties` + 本地 `.jks`（均不入库，样例见 `keystore.properties.example`）。
缺少 properties 时 release 构建回退到 debug 签名，**不能用于商店上传**。

## 两个平台怎么维护

- **单分支 `main` + 两个 product flavor**，不要开 `pico` / `quest` 两个长期分支：代码 95% 共享，
  双分支只会让两边反复漂移（PICO 构建就曾在 Quest 上架期间静默失效）。
- 需要给已上架版本打补丁时，才临时开 `release/1.28` 这类短分支，补完合回 `main` 并删除。
- CI（`.github/workflows/build.yml`）在每次 push / PR 构建 pico / quest × debug / release 四个变体，
  任一平台编不过都会红。

## PICO Vibe Lab 提交

Vibe Lab 要求一个只有 Pico 变体、不带签名、根目录即 Gradle 根的仓库。用同步脚本从本仓库生成，
不要手工维护第二份代码：

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\vibelab\sync.ps1
```

细节（同步内容、版本号 +1 规则、真机签名包）见 [tools/vibelab/README.md](../tools/vibelab/README.md)。
红线：提交给平台的 commit 不要 force push 或删除分支，每次更新都要新 commit 并重新审核。

## 发版检查清单

- [ ] `CHANGELOG.md` 顶部加了本版本的条目
- [ ] 用户可见的行为变化同步到 `docs/user-guide.md` 与 `docs/user-guide.en.md`
- [ ] 结构性改动同步到 `docs/architecture.md`
- [ ] 两个平台上各跑一遍受影响的路径（本地 / SMB、视频 / 照片、OS 5 与 OS 6）
- [ ] `release.ps1` 跑完确认 Release 页面两个 APK 都在、校验和为 v2
