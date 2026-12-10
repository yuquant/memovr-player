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
