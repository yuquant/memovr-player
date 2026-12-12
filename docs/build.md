# 构建与安装

在本机编译、安装 MemoVR Player（PICO / Quest，`arm64-v8a`）。版本以工程文件为准，本文只记录工具链清单、
安装步骤与常见报错。发版（改版本号、打 tag、上传）见 **[release.md](release.md)**。

## 工具链版本（权威来源）

| 组件 | 要求 | 定义位置 |
|------|------|----------|
| JDK | 17（推荐 Microsoft Build of OpenJDK 17 或 Temurin 17） | 本文 / `install.ps1` |
| Java 源 / 目标级别 | 17 | `android/build.gradle` `compileOptions` |
| Android Gradle Plugin | 8.13.0 | `android/build.gradle` `buildscript` |
| Gradle | 8.13 | `android/gradle/wrapper/gradle-wrapper.properties` |
| compileSdk | 35 | `android/build.gradle` `android.compileSdk` |
| minSdk（default / pico） | 26 | `android/build.gradle` `defaultConfig` |
| minSdk（quest） | 29 | `android/build.gradle` `productFlavors.quest` |
| targetSdk（pico） | 35 | `android/build.gradle` `productFlavors.pico` |
| targetSdk（quest） | 34 | `android/build.gradle` `productFlavors.quest` |
| NDK | 27.2.12479018 | 主工程未钉 `ndkVersion`，AGP 8.13 默认用这个版本；CI 与 Vibe Lab 提交工程显式安装它 |
| CMake | 3.22.1 | `android/build.gradle` `externalNativeBuild` |
| Build-Tools | 35.0.0（与 compileSdk 对齐即可） | Android SDK |
| ABI | 仅 `arm64-v8a` | `android/build.gradle` `abiFilters` |

> `defaultConfig.targetSdk` 必须写两个 flavor 里的较大值（35）。Lint 的 `ExpiredTargetSdkVersion`
> 只读 `defaultConfig`，若默认值写 29 而 35 只放在 `pico` flavor 里，`assembleQuestRelease` 会报
> “Google Play requires that apps target API level 30 or higher”。Quest 在 `productFlavors.quest`
> 里覆盖回 34。

## 本机需安装

1. **JDK 17**，并设置 `JAVA_HOME`。
2. **Android SDK**（可用 `cmdline-tools`，不必装 Android Studio），设置 `ANDROID_SDK_ROOT`（或 `ANDROID_HOME`）。
3. 用 `sdkmanager` 安装：

```powershell
$env:JAVA_HOME      = 'C:\Program Files\Microsoft\jdk-17.0.20.101-hotspot'   # 按本机路径改
$env:ANDROID_SDK_ROOT = 'C:\Android\Sdk'                                     # 按本机路径改
$sdk = "$env:ANDROID_SDK_ROOT\cmdline-tools\latest\bin\sdkmanager.bat"
& $sdk --sdk_root=$env:ANDROID_SDK_ROOT --licenses
& $sdk --sdk_root=$env:ANDROID_SDK_ROOT `
  "platform-tools" `
  "platforms;android-35" `
  "build-tools;35.0.0" `
  "ndk;27.2.12479018" `
  "cmake;3.22.1"
```

4. 在 `android/local.properties` 写入 SDK 路径（勿提交，已在 `.gitignore`）：

```properties
sdk.dir=C\:\\Android\\Sdk
```

Windows 下反斜杠要写成 `\\`。

## 环境变量

| 变量 | 含义 |
|------|------|
| `JAVA_HOME` | JDK 17 根目录（`install.ps1` 优先用已有的值，未设置时才回退到脚本内的默认路径） |
| `ANDROID_SDK_ROOT` | Android SDK 根目录（`install.ps1` 同上） |
| `ANDROID_HOME` | 同上，部分工具认这个名字 |
| `VR_FLAVOR` | `install.ps1` 的目标平台：`pico`（默认）/ `quest` |
| `ADB_SERIAL` | 同时连接多台设备（例如头显 + 模拟器）时指定目标 |
| `Path` | 建议包含 `%JAVA_HOME%\bin`、`%ANDROID_SDK_ROOT%\platform-tools` |

## 编译与安装

工程有两个 product flavor：`pico`（PICO 4 / PICO OS 6，一块 APK 通吃）与 `quest`（Quest 3 / 3S，
Khronos OpenXR Loader）。头显需开启开发者模式与 USB 调试。

一键（编译 + `adb install`）：

```powershell
# PICO（默认）
powershell -ExecutionPolicy Bypass -File .\install.ps1

# Quest 3
$env:VR_FLAVOR = 'quest'
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

`install.ps1` 还会把 `docs/user-guide.md` 同步到 `android/app/assets/user_guide.md`，保证 App 内
「关于」页与仓库文档一致。没有连接设备时仍会编译，并把 APK 拷到项目根目录 `MemoVR.apk`。

仅编译：

```powershell
cd android
.\gradlew.bat assemblePicoDebug --no-daemon
.\gradlew.bat assembleQuestDebug --no-daemon
```

产物：

- Pico：`android/build/outputs/apk/pico/debug/MemoVR-pico-debug.apk`
- Quest：`android/build/outputs/apk/quest/debug/MemoVR-quest-debug.apk`

四个变体一起构建（含 release 与验签，按版本号暂存到 `dist/`）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Both
```

## 常见编译 / 安装报错

| 现象 | 原因与处理 |
|------|-----------|
| `ExpiredTargetSdkVersion`（`assembleQuestRelease`） | Lint 只读 `defaultConfig.targetSdk`，必须写成 35；Quest 的 34 放在 flavor 里覆盖 |
| Pico 构建报某个 `AMEDIAFORMAT_KEY_*` 未定义 | `minSdk 26` 不能用 API 28 才有的 NDK 符号；`player.cpp` 的 `ApplyCodecTuning()` 已改成字符串 key + `android_get_device_api_level()` 运行时判断，新增 NDK 调用照此处理 |
| 依赖冲突、`smbj` / `bcprov` 重复类 | `android/build.gradle` 里已排除 `dcerpc` 传递进的 `smbj` 与 `bcprov-jdk18on`，只保留显式声明的版本；升级依赖时保持这个排除 |
| `INSTALL_FAILED_VERSION_DOWNGRADE` | 头显上残留更高的本地版本，`install.ps1` 会自动改用 `adb install -r -d`，应用数据保留 |
| `more than one device/emulator` | 设 `ADB_SERIAL`，或只连一台设备 |
| CMake 找不到 `libopenxr_loader.so` | `pico` 用仓库内 `android/openxr_loader/arm64-v8a/`，`quest` 用 Maven 的 Khronos loader；确认没删错目录、没把 `abiFilters` 扩到别的 ABI |
| 离线机器上 lint 挂住 | 缓存里没有 `lint-gradle` 时才临时 `-x lintVital…`；跳过 lint 不改变 APK 内容 |

## 版本号

版本号只有一个来源：`android/build.gradle` 的

```gradle
def appVersionName = "1.33.1"
```

`versionCode` 由它推导（`major*10000 + minor*100 + patch`，`1.33.1` → 13301），不再手写、也不写进
`AndroidManifest.xml`。两个 flavor 共用同一个号，Quest 只靠 `versionNameSuffix "-quest3"` 区分显示名。
发版流程见 **[release.md](release.md)**。

## 可选

- **Android Studio**：打开 `android/` 目录即可，SDK / NDK / CMake 版本需与上表一致。
- **真机**：PICO 4 / PICO OS 6 设备 / Quest 3。无线调试可 `adb tcpip 5555` 后 `adb connect <ip>:5555`。

## 相关文件

| 文件 | 作用 |
|------|------|
| `install.ps1` | 编译并 `adb install`（单平台调试），同步内置使用说明 |
| `scripts/build-all.ps1` | 四个变体一起构建、验签、按版本号暂存到 `dist/` |
| `scripts/release.ps1` | 改版本号 → 构建 → 提交 → tag → `gh release` |
| `android/build.gradle` | SDK / NDK / CMake / AGP，以及唯一的版本号来源 |
| `android/gradle/wrapper/gradle-wrapper.properties` | Gradle 发行版 |
| `android/keystore.properties.example` | Release 签名字段样例（真密钥不入库） |
| `.github/workflows/build.yml` | CI：pico / quest × debug / release 矩阵构建 |
| [architecture.md](architecture.md) | 工程结构与运行时分层 |
