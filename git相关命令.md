# Git 提交与 GitHub Release

## 只提交并推到 GitHub

```bat
scripts\git-push.bat -Message "说明这次改了什么"
```

等价命令：

```bat
git add -u
git commit -m "说明这次改了什么"
git push origin HEAD
```

## 编译并发布 GitHub Release

版本号只改一个地方：`android/build.gradle` 里的 `def appVersionName`。
`versionCode` 由它自动推导（`major*10000 + minor*100 + patch`，`1.29.0` → `12900`），
`AndroidManifest.xml` 里不再写版本号。细节见 `开发环境.md`。

一键发版（改版本号 → 构建 pico+quest release → 验签 → 提交 → tag → 推送 → `gh release`）：

```bat
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Version 1.29.0 -NotesFile 发布说明.md
```

只构建、不合版本（例如给测试同事出包）：

```bat
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Release
```

常用开关：

| 参数 | 作用 |
|------|------|
| `-DryRun` | 只打印计划，不改文件、不构建 |
| `-Yes` | 跳过二次确认 |
| `-SkipPush` | 只改版本号并构建，不提交/不 tag/不推送 |
| `-SkipUpload` | 做到 tag 为止，不创建 GitHub Release |
| `-NotesFile <path>` | Release 正文文件；不传则用版本号当正文 |
| `-AllowDirty` | 允许工作区有其它未提交改动（默认拒绝，避免脏改动进 tag） |

发布前需要：

- `git` 已配置 `user.name` 和 `user.email`
- 已安装 [GitHub CLI](https://cli.github.com/)，并执行过 `gh auth login`（没有 `gh` 时只跳过 Release 上传）
- 当前分支是要发布的分支（一般是 `main`）
- tag `v版本号` 还不存在

成功后的地址形如 `https://github.com/yuquant/vr-player/releases/tag/v1.29.0`，
附件是两个包：`MemoVR-1.29.0-pico-release.apk`、`MemoVR-1.29.0-quest-release.apk`。

脚本里实际执行的步骤：

```bat
:: 1. 改 android/build.gradle 的 appVersionName
:: 2. 构建两个 flavor 的 release、验签、暂存到 dist\
:: 3. git add android/build.gradle && git commit -m "1.29.0 ..."
:: 4. git tag -a v1.29.0 && git push origin HEAD && git push origin v1.29.0
:: 5. gh release create v1.29.0 --title 1.29.0 --notes-file 发布说明 dist\*.apk
```

发行构建会正常跑 lint（`defaultConfig` 的 targetSdk 已是 34、Pico flavor 覆盖回 29，不需要再 `-x lintVital…`）。
只有在缓存里没有 `lint-gradle` 的离线机器上才需要临时跳过 lint 任务；跳过 lint 不改变 APK 内容。

## 两个平台怎么维护

- **单分支 `main` + 两个 product flavor**，不要开 `pico` / `quest` 两个长期分支：代码 95% 共享，
  双分支只会让两边反复漂移（Pico 构建就曾在 Quest 上架期间静默失效）。
- 需要给已上架版本打补丁时，才临时开 `release/1.28` 这类短分支，补完合回 `main` 并删除。
- CI（`.github/workflows/build.yml`）会在每次 push/PR 构建 pico/quest × debug/release，任一平台编不过都会红。
