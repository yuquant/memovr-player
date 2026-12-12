# 参与贡献

感谢你愿意改进 MemoVR Player。这个项目是给 VR 一体机（PICO 与 Quest）用的本地 / 局域网 VR 视频播放器，
代码由 Java（UI、存储、SMB）与 C++（OpenXR、解码、GLES 渲染）两部分组成，绝大多数问题都能在头显上复现和验证。

## 开始之前

- 先读 [docs/architecture.md](docs/architecture.md)。里面的「改代码时不要回退的坑」一节记录了二十多条
  已经踩过的坑（双 extractor、OES 纹理抽取顺序、调色档位、眼缓冲分辨率、JNI 签名……），
  动解码 / 渲染 / HUD 之前请务必对照检查。
- 构建环境见 [docs/build.md](docs/build.md)，发版与分支约定见 [docs/release.md](docs/release.md)。

## 报告问题

在 [Issues](https://github.com/yuquant/vr-player/issues) 提交，请尽量包含：

1. **设备与系统**：PICO 4 / PICO OS 6（Space Pro）/ Quest 3 / Quest 3S，系统版本号。
2. **App 版本**：关于页或 `adb shell dumpsys package com.vrcam.osvplayer | grep versionName`。
3. **片源类型**：`.osv`、QooCam 3 Ultra 原片、普通 MP4（分辨率 / 帧率 / 码率）、JPG / PNG；
   以及来源是本地、USB 还是 SMB。
4. **复现步骤**与出现频率（伪影、卡顿这类稀疏问题请说明大概播了多久出现几次，短时间「没看到」没有统计效力）。
5. **日志**：`adb logcat -d -s player:V > player.log`（native 层日志 tag 是 `player`）。
   涉及渲染分辨率、刷新率时再附 `adb shell dumpsys display | grep -i refresh`。

如果问题与某个片源绑定，麻烦说明该片源能否公开（多数 VR 相机原片体积很大，不要直接贴在 issue 里）。

## 提交代码

1. Fork 后从 `main` 开分支，命名如 `fix/smb-delete-busy`、`feat/lut-import`。
2. **一个 PR 做一件事**。渲染、解码、HUD 混合改动会让头显上的回归验证很难定位。
3. 提交信息用中文，首行是简短结论，例如：
   ```
   修复 SMB 视频删除被自家读句柄挡住
   ```
   发版提交沿用版本号开头（`1.33.1 修复……`），由维护者打 tag 时产生，PR 里不需要这样写。
4. 没有硬件也能验证的部分（纯 Java、构建、lint）请本地跑一遍：
   ```powershell
   cd android
   .\gradlew.bat assemblePicoDebug assembleQuestDebug
   ```
   编译不过、或让另一个 flavor 挂掉的 PR 不会合并（CI 会对 pico / quest × debug / release 四个变体做矩阵构建）。
5. 涉及平台差异时优先用**运行时能力探测**（`#if defined(VR_PLATFORM_QUEST)` 目前只有 swapchain 尺寸两处），
   不要把某个平台的假设写死。

## 不要提交的内容

| 内容 | 原因 |
|------|------|
| `*.osv`、其他测试片源 | 体积从几百 MB 到 1 GB+，已在 `.gitignore` |
| `android/keystore.properties`、`*.jks`、`*.keystore` | 正式签名密钥，泄露等于把上架权限交出去 |
| `android/local.properties` | 本机 SDK 路径 |
| `dist/`、`*.apk` | 构建产物，发版由 Release 页提供 |
| `diag/`、`logs/` | 本机排障用的抓包、日志、眼缓冲 dump |

`keystore.properties.example` 可以提交，用来告诉别人需要哪几个字段。

## 代码风格

- Java 与 C++ 都跟随现有文件风格：4 空格缩进、不加 tab、文件内布局自上而下（常量 → 成员 → 公共方法 → 内部工具）。
- 新增的阈值、缩放系数、颜色统一放到文件顶部的 `k*` 常量里，不要散落在函数体中；
  HUD 的位置 / 字号 / 面板缩放都已有对应常量，调整时只改常量。
- 注释写「为什么」，不写「做了什么」；踩过的坑请把现象与结论一起写进注释，方便下一个人不要再踩。
- 中英文都要出现在界面上的文案，走已有的语言资源，不要硬编码单语字符串。

## 文档

- 用户可见的操作变化 → 更新 [docs/user-guide.md](docs/user-guide.md)（App 内置「关于」页与它同源，
  构建时由 `install.ps1` 同步到 `android/app/assets/user_guide.md`）与
  [docs/user-guide.en.md](docs/user-guide.en.md)。
- 结构性改动 → 更新 [docs/architecture.md](docs/architecture.md)。
- 每个版本的用户可见变化 → 在 [CHANGELOG.md](CHANGELOG.md) 顶部加一节。

## 许可

提交 PR 即表示你同意以 [Apache License 2.0](LICENSE) 授权你的贡献。
