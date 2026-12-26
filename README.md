# MemoVR Player

**让 VR 更简单地记录生活。** 一个跑在 VR 一体机上的本地 / 局域网 VR 视频播放器：把 VR 相机拍完的原片直接扔进头显就能看，不剪辑、不转码、不拼接。

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-PICO%20%7C%20Quest-lightgrey.svg)](#设备与系统要求)
[![Version](https://img.shields.io/badge/version-1.34.0-green.svg)](CHANGELOG.md)

- 中文 | [English](README.en.md)


## 路线图 / TODO

- [功能开发路线图和建议反馈](https://memovr.featurebase.app/zh-CN/roadmap)

## 特性

- **原片直读**：`.osv`（195° 双鱼眼、双路 HEVC Main 10）、QooCam 3 Ultra 上下双鱼眼（200°），以及魔改
  Insta360 X6 的 `.insv`（VR180 双路 HEVC Main 10，读取机身工厂标定、I-Log LUT 与 IMU）直接播放，
  不需要导出或代理文件。
- **实时防抖**：读取相机记录的陀螺姿态，用速度自适应的双向平滑抵消行走抖动
- **三种片源**：本机存储、USB 外接盘、局域网 SMB 共享（可开读写，直接删素材；按需流式读取，边下边播）。
- **VR180 照片**：JPG / PNG，按宽高比自动识别 SBS ERP VR180 或平面 2D；SMB 下自动预加载后续几张。
- **精选片段（Shorts）**：播放中按住扳机即标记一段，进度条上以红色区间显示，可单独浏览与播放。
- **浏览与管理**：缩略图网格（按创建 / 修改 / 访问时间、大小、名称排序）、收藏夹、批量删除、中英双语界面。

## 支持格式

| 类型 | 处理方式 |
|------|----------|
| `.osv` | DJI osmo 360双鱼眼原片，按 195° 鱼眼播放，支持实时防抖 |
| `.insv` | 魔改 Insta360 X6 VR180 原片：按文件内工厂镜头标定（UCM）去畸变，I-Log 自动套用官方 LUT，实时 IMU 防抖（左右眼各自曝光时间轴） |
| QooCam 3 Ultra 上下双鱼眼 | 宽高比约 1:2 → 上下鱼眼（200°），支持实时防抖 |
| 其他 `.mp4` | 宽高比约 2:1 → 左右并排 SBS ERP VR180；其余按平面 2D |
| `.jpg` / `.jpeg` / `.png` | 宽高比约 2:1 → 左右并排 SBS ERP VR180；其余按平面 2D |

## 设备与系统要求

| 平台 | flavor | 系统要求 |
|------|--------|----------|
| PICO 4 | `pico` | PICO OS 5（Android 10 / API 29）起 |
| PICO OS 6（Space Pro） | `pico` | 同一个 APK 覆盖 OS 5 与 OS 6，按 `SDK_INT` 选择存储权限 |
| Meta Quest 3 / 3S | `quest` | Android 12（API 32）及以上，Khronos OpenXR Loader |


## 快速开始

### quest3/3s用户
商店搜索“memovr”可以直接免费安装并自动更新

### pico用户暂时手动下载（上架中）

1. 在 [Releases](https://github.com/yuquant/vr-player/releases) 下载对应平台的 APK
   （`MemoVR-<版本>-pico-release.apk` / `-quest-release.apk`）。
2. 头显开启开发者模式与 USB 调试，`adb install -r MemoVR-<版本>-pico-release.apk`。

操作速查（扳机呼出控制条、摇杆快进、按住扳机标记片段……）见 **[使用说明](docs/user-guide.md)**，
内容与 App 内「关于」页一致。

### 从源码构建

需要 JDK 17、Android SDK Platform 35、NDK 27.2.12479018、CMake 3.22.1：

```powershell
# 编译并安装到已连接的头显（默认 pico flavor）
powershell -ExecutionPolicy Bypass -File .\install.ps1

# Quest 3
$env:VR_FLAVOR = 'quest'; powershell -ExecutionPolicy Bypass -File .\install.ps1

# 只编译，不安装：四个变体 + 验签，产物按版本号暂存到 dist\
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Both
```

完整的环境清单、SDK / NDK 安装命令、产物路径与常见编译报错见 **[构建指南](docs/build.md)**。

## 文档

| 文档 | 内容 |
|------|------|
| [docs/architecture.md](docs/architecture.md) | 代码结构、运行时分层、解码 / 立体同步 / 鱼眼渲染约定、23 条「不要回退的坑」 |
| [docs/build.md](docs/build.md) | 工具链版本锁定、SDK 与 NDK 安装、编译与安装 |
| [docs/release.md](docs/release.md) | 版本号规则、发版脚本、GitHub Release、CI、分支策略、PICO Vibe Lab 提交 |
| [docs/user-guide.md](docs/user-guide.md) | 头显内操作速查与格式说明（中文，与 App 内置「关于」页同源） |
| [docs/user-guide.en.md](docs/user-guide.en.md) | User guide（English） |
| [docs/case-studies/quest3-osv-stripe-artifact.md](docs/case-studies/quest3-osv-stripe-artifact.md) | 案例：Quest 3 播放 OSV 时的雪花 / 斜条伪影，根因与修复过程 |
| [CHANGELOG.md](CHANGELOG.md) | 全部版本记录 |
| [CONTRIBUTING.md](CONTRIBUTING.md) | 如何报告问题、提交 PR、不要提交哪些文件 |

## 仓库结构

```
vr-player/
├── README.md / README.en.md      项目说明
├── CHANGELOG.md                  版本记录
├── CONTRIBUTING.md / NOTICE      贡献指南 / 第三方组件归属
├── install.ps1                   编译并 adb install（单平台调试）
├── android/                      真正的工程（Gradle + CMake）
│   ├── build.gradle              唯一的版本号来源、flavor、签名、依赖
│   ├── app/                      Java 启动层 + Native 解码 / 渲染
│   │   ├── java/com/vrcam/osvplayer/
│   │   ├── *.cpp / *.h
│   │   ├── manifests/{pico,quest}/AndroidManifest.xml
│   │   └── assets/               内置使用说明（构建时从 docs/ 同步）
│   ├── openxr_loader/            PICO OpenXR loader（预编译 so + 头文件）
│   ├── jniLibs_quest/            Quest 侧 loader 依赖
│   └── libs/oboe-1.6.0.aar       音频
├── scripts/                      build-all.ps1 / release.ps1 等发版脚本
├── docs/                         架构、构建、发版、使用说明、案例
├── tools/vibelab/                PICO Vibe Lab 提交仓库同步工具
└── .github/workflows/build.yml   CI：pico/quest × debug/release 矩阵
```


## 许可

本项目以 [Apache License 2.0](LICENSE) 开源。第三方组件与上游代码的归属见 [NOTICE](NOTICE)，
其中 `MemoVR` 名称、应用图标与徽标不在 Apache-2.0 授权范围内（见 NOTICE 的 TRADEMARKS 一节）。

## 联系

- 作者：memovr · memovr180@gmail.com

