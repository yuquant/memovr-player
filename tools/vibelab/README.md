# VibeLab 提交仓库同步工具

`vr-player-psp` 是 PICO Vibe Lab 的提交仓库：根目录就是 Gradle 工程，只含 Pico 一个应用，
由平台统一签名。日常开发仍在 `vr-player` 仓库（双 flavor），不要直接改提交仓库。

## 用法

在 `vr-player` 仓库根目录执行：

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\vibelab\sync.ps1
```

脚本会：

1. 用 `git archive HEAD android` 导出当前 HEAD 的受跟踪文件（自动排除 keystore、
   local.properties、build 产物）；
2. 覆盖 `vr-player-psp` 根目录；
3. 套用 `tools/vibelab/templates/` 里的 VibeLab 专用配置：
   Gradle 8.13 / AGP 8.13 / SDK 35 / 单 Pico 模块 / 无签名 / 合并后的 manifest；
4. 从源工程读取版本号并把 minor 位 +1、patch 归零（1.32.0 → 1.33.0），写入提交工程；
5. 删除 quest flavor 相关文件；
6. 检查仓库内没有 `local.properties` / keystore / 私钥等敏感文件。

同步完成后到 `vr-player-psp` 手动提交：

```bash
cd ../vr-player-psp
./gradlew assembleRelease          # 确认只产出一个 APK
git add -A
git commit -m "VibeLab 1.33.0"
git rev-parse HEAD                 # 40 位 commit id，填到 Vibe Lab 平台
```

> **红线**：提交给平台的 commit 不要 force push 或删除分支；每次更新都要新 commit
> 并重新审核。

## 编译带证书的包（真机测试用）

VibeLab 提交仓库的 release 包**故意不签名**（平台统一签名），所以那个 unsigned APK
不能直接装到真机。给朋友/真机测试时，用下面的脚本签名：

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\vibelab\sign-release.ps1
```

脚本会：

1. 读 `android/keystore.properties` 里的正式 keystore（`memovr-release.jks`，alias `memovr`）；
2. 在 `vr-player-psp` 执行 `assembleRelease` 产出 unsigned 包（加 `-SkipBuild` 可跳过）；
3. 用正式证书做 v1+v2+v3 签名，输出到 `tools/vibelab/dist/MemoVR-<版本>-signed.apk`（已 gitignore）；
4. 验证签名并打印 `adb install` 命令。

因为用的是**正式 keystore**，这个包和你现有的正式版是同一证书，朋友覆盖升级不会冲突。
如果设备上装过不同证书的包（如 debug 包），需要先 `adb uninstall com.vrcam.osvplayer` 再装。

> 注意：这个带证书的包**只用于真机测试**，不要提交给 Vibe Lab 平台；平台要的是
> unsigned 包 + GitHub 仓库地址和 commit SHA，由平台自己签名。
