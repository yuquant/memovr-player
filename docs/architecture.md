# MemoVR Player — 代码结构说明

面向后期维护。工程从 Pico `OpenXR_VideoPlayer_Demo`（OpenXR SDK 示例）改来，目标是在 **PICO 4 / PICO OS 6 /
Quest 3** 上直接播放改装版大疆 Osmo 360 的 `.osv`（195° 鱼眼双目，模式名仍叫 `190-FISHEYE`）。

包名：`com.vrcam.osvplayer`  
成品 APK：项目根目录 `MemoVR.apk`  
Native 库：`libplayer.so` + PICO `libopenxr_loader.so`（Quest flavor 用 Khronos loader）

> 相关文档：[构建与安装](build.md) · [发版与分支](release.md) · [使用说明](user-guide.md) ·
> [案例：Quest 3 播放伪影](case-studies/quest3-osv-stripe-artifact.md) · [变更记录](../CHANGELOG.md)

---

## 1. 目录

```
vr-player/
├── README.md                项目说明 / 路线图
├── README.en.md             英文说明
├── CHANGELOG.md             版本记录
├── CONTRIBUTING.md          贡献指南
├── LICENSE / NOTICE         许可与第三方组件归属
├── install.ps1              编译并 adb install（单平台调试）
├── android/                 真正的工程（Gradle + CMake）
│   ├── build.gradle         版本号唯一来源 / flavor / 签名 / 依赖
│   ├── app/
│   │   ├── java/com/vrcam/osvplayer/   Java 启动层
│   │   ├── *.cpp / *.h                 Native 播放 / 渲染
│   │   ├── manifests/{pico,quest}/AndroidManifest.xml
│   │   ├── assets/                     内置使用说明（构建时从 docs/ 同步）
│   │   └── CMakeLists.txt              上游 Demo 残留，实际不用
│   ├── CMakeLists.txt                  真正参与编译的 CMake
│   ├── openxr_loader/                  PICO OpenXR loader（预编译 so + 头文件）
│   ├── jniLibs_quest/                  Quest 侧 loader 依赖
│   └── libs/oboe-1.6.0.aar             音频
├── scripts/                 build-all.ps1 / release.ps1 / git-push.ps1
├── docs/                    本文 + 构建 / 发版 / 使用说明 / 案例
├── tools/vibelab/           PICO Vibe Lab 提交仓库同步工具
└── .github/workflows/build.yml  CI：pico/quest × debug/release
```

日常只动 `android/app/`。`graphicsplugin_d3d*`、`graphicsplugin_vulkan*`、桌面 platform 插件仍在目录里，但 **CMake 已排除**，Pico 上只走 OpenGL ES。

---

## 2. 运行时分层

```
文件管理器 / 启动页
        │  Intent / 路径 / fd
        ▼
LauncherActivity (Java)
        │  videoPath 或 videoFd
        ▼
VrActivity (NativeActivity)
        │  android_main
        ▼
main.cpp ──► IPlatformPlugin + IGraphicsPlugin + IOpenXrProgram
                 │                      │
                 │                      ├── CreateVideoSurfaces (OES + Surface)
                 │                      └── RenderView（每眼一帧）
                 ▼
            CPlayer 解码线程
                 AMediaExtractor（单 demux）
                 AMediaCodec × 2 → Surface（左右眼）
                 Oboe 音频
```

两条线程：

| 线程 | 职责 |
|------|------|
| OpenXR / GL 线程（`android_main` 循环） | `xrWaitFrame` → 每眼 `updateTexImage` + 画球面 → `xrEndFrame` |
| `CPlayer::runStereo`（detach） | demux、喂解码器、PTS 配对后 `releaseOutputBuffer(..., true)` |

**不要**在 XR 线程里做 4K YUV 拷贝；**不要**在解码线程里调 GL。

---

## 3. 启动顺序（改这里容易把 Surface 建早）

`main.cpp` 里顺序是固定的：

1. `CreateInstance`
2. `InitializeSystem`（这里才 `InitializeDevice`，GL 上下文就绪）
3. `InitializeSession`（可选 `xrSetColorSpaceFB(Rec709)`）
4. `CreateSwapchains`（按 Pico 屏幕约 2160 超采样）
5. **`StartPlayer`** ← 必须在 GL 就绪之后，才能 `CreateVideoSurfaces`

`StartPlayer`（`openxr_program.cpp`）：打开 `.osv` → `CreateVideoSurfaces` → `CPlayer::start(leftWin, rightWin, sync)`。

Java 侧：

- `LauncherActivity`：扫描 `.osv`、系统文件选择器、处理 `ACTION_VIEW`
- `VrActivity`：加载 `openxr_loader` + `player`，把路径/`fd` 交给 native（`getVideoPath` / `getVideoFd`）
- Manifest 注册了 `.osv` / `video/*`，文件管理器点文件会进 Launcher，再进 VR

路径拿不到时用 `ParcelFileDescriptor.detachFd()`，native 用 `setDataSourceFd`。大文件不要复制到缓存。

---

## 4. 关键源文件

### 4.1 Java

| 文件 | 作用 |
|------|------|
| `LauncherActivity.java` | 非 VR UI：列表、权限、把文件交给 `VrActivity`；左侧「精选片段」页与设置页「重建视频索引」 |
| `VrActivity.java` | `NativeActivity`，静态字段传路径/fd；HUD 文字栅格化、收藏/精选片段 JNI 桥 |
| `ShortsStore.java` | 精选片段存储：前 128 KiB MD5 → UID、起止时间、路径索引（见 7.3） |

### 4.2 Native 主循环

| 文件 | 作用 |
|------|------|
| `main.cpp` | `android_main`：读 Java 路径、建插件、OpenXR 循环 |
| `options.h` | 默认 `VideoMode = "190-FISHEYE"` |
| `openxr_program.cpp` | Session、swapchain、输入、每帧合成、启动播放器 |
| `openxr_program.h` | `IOpenXrProgram` |
| `platformplugin_android.cpp` | `XR_KHR_android_create_instance` |

### 4.3 解码

| 文件 | 作用 |
|------|------|
| `player.h` | `CPlayer`、`VideoSurfaceSync` |
| `player.cpp` | 单 extractor 双 HEVC + 音频；成对 present |

### 4.4 渲染（真正干活的是 GLES）

| 文件 | 作用 |
|------|------|
| `graphicsplugin.h` | 图形插件接口 + 手柄输入 + 视频 Surface |
| `graphicsplugin_opengles.cpp` | OES 纹理、鱼眼网格、片元调色、超采样相关采样 |
| `graphicsplugin_factory.cpp` | 按 `Options.GraphicsPlugin` 选实现；Pico 用 OpenGLES |
| `logger.cpp` | logcat tag = **`player`** |

---

## 5. `.osv` 与解码约定

`.osv` 本质是 MP4 容器，双路 HEVC Main 10：

| 轨道 | 含义 |
|------|------|
| `0:v:0` | **右眼** |
| `0:v:1` | **左眼** |
| `0:a:0` | AAC，跟左眼那路在一起 |

典型规格：`3840×3840 @ 50fps`，`yuv420p10le (tv, bt709)`，画面是 **195° 等距圆形鱼眼**（不是等距柱状 180 SBS 一张图）。

`player.cpp` 里眼映射：

```cpp
int hevcToEye[2] = {1, 0};  // 第一路 HEVC → 右眼索引 1；第二路 → 左眼 0
```

**必须单 extractor 选中两路视频再喂两个 decoder。**  
曾经用双 extractor 解析 1GB 级文件时，第二路起不来，左眼黑。

`info.size == 0` 在 Surface 解码里很常见（帧在 GPU 上），不能当空帧丢掉。

### 5.1 Insta360 X6 `.insv`（模式名 `INSV`）

`.insv` 是同样的 MP4 双路 HEVC Main 10（流内 3840²，X6 双轨顺序 stream 0 = 右眼 = 标定入口 2、stream 1 = 左眼 = 入口 1），文件尾额外带 Insta360 私有 trailer（32 字节 magic `8db42d69…` 结尾的 78 字节 footer + 记录目录）：

| 记录 ID | 内容 |
|---------|------|
| `0x0101` | identity protobuf：型号、固件、`gamma_mode`、帧率、`rolling_shutter_time`、`gyro_timestamp`、`window_crop_info`、IMU 量程、轨道顺序、镜头标定字符串 |
| `0x0003` | IMU：每条 20 字节 `[u64 t_us][3×u16 acc][3×u16 gyr]`（偏移二进制） |
| `0x0004` / `0x000c` | 每帧曝光戳：16 字节 `[u64 t_end_us][f64 exposure_s]`；`0x000c` 为 stream 0（右眼）用，`0x0004` 为 stream 1（左眼） |

- `insv.{h,cpp}`：解析 trailer / identity / 标定字符串（27 token/镜头：UCM ξ、fx、fy、cx、cy、yaw/pitch/roll、radial、tail 等），并把原生传感器标定按 `InsvStreamGeometry::resolve` 映射到流像素（`stream=(native−origin)·scale`，`scanTracks` 通过 `InsvSetStreamSize` 告知流尺寸）。`main.cpp` 在创建 GL / XR 前 `InsvLoad`；`InsvIsActive()` 之后全局可读。
- 渲染：`graphicsplugin_opengles.cpp` 的 `"INSV"` 复用 195° 鱼眼网格，片元 `insvProject()` 按 `uInsvEye` 取该眼镜头参数做 UCM 正向投影（含 `ξ·Z+1≤0` 折叠判定），`uInsvLut` 是 `insv_lut.h` 里的 33³ I-Log→Rec.709 3D LUT；`eyeIndex` 即 OES 通道（0 = 左眼 = stream 1 = `lens[0]`）。
- 防抖：`osv_stab.cpp::runInsvStab` 直接读 trailer 的 IMU 和帧戳，按 `t_end − exposure/2 + (gyro_timestamp−0.63ms)` 求每帧姿态；左眼按 `δ⁻¹`（`δ=q_a⁻¹q_b`）从右眼稳定矩阵换算。`OsvStabMatrixEye(pos, eyeChannel, …)` 按容器 PTS 表定位帧（`InsvFrameIndexForUs`，允许相机丢帧造成的空洞）；`.osv` 走 `OsvStabMatrix` 等价于 `eyeChannel=1`。
- `insv frame pts` 的 PTS 表由 `player.cpp::scanTracks` 用一次性 extractor + `selectTrack` 扫描（注意 `AMediaExtractor_advance` 返回 `bool`，不是 `media_status_t`）。

---

## 6. 立体同步（改解码时优先看这里）

目标：左右眼 **同一 PTS** 才上屏，且不要在「左眼已画、右眼未画」时再送下一对。

`presentPaired()`（`player.cpp`）：

1. 两眼都有输出帧，且 `|PTS差| ≤ 1ms` 才算一对（50fps 一帧是 20ms，以前 20ms 容差等于允许差一帧）。
2. 落后的眼丢旧帧追齐；对不上就本轮不上屏。
3. `VideoSurfaceSync::inStereoRender == true` 时 **禁止** `releaseOutputBuffer(..., true)`。
4. 已经配成对的帧不要再被更新的解码输出顶掉（`pullEye(..., keepPending=true)`）。

XR 侧（`openxr_program.cpp`）：

```
UpdateVideoTextures()   // inStereoRender = true，并处理循环 drain
for each eye: RenderView  // 该眼才 updateTexImage
EndVideoFrame()         // inStereoRender = false
```

**每眼单独 `updateTexImage`。**  
同一函数里连续更新左右两路 `GL_TEXTURE_EXTERNAL_OES` 时，Adreno 会把先更新的那路作废，左眼全黑。这是 Pico / XR2 上验证过的坑。

循环播放：EOS → **先 seek 再 flush 解码器**（seek 失败则重建 extractor），**不要**对两路 OES 连抽 `updateTexImage`（Adreno 会把纹理抽黑）。`inStereoRender` 一并清掉。

---

## 7. 鱼眼渲染

`VideoMode == "190-FISHEYE"`（以及 `200-FISHEYE-TB`）走**投影路径**——鱼眼网格直接画进 projection eye buffer。Equirect2 合成层只给 `SBS-ERP-VR180` 用（`WantsVideoEquirectLayer()`），所以鱼眼片源在日志里看到 `Equirect2 video layers unavailable — projection path` 是正常的，不是运行时缺扩展。

**使用 Equirect2 合成层（仅 `SBS-ERP-VR180`，需要 `XR_KHR_composition_layer_equirect2`）**

- 整帧解码结果 blit 一次进高分辨率 swapchain，左右眼各一层（`eyeVisibility` + `subImage` 裁 SBS 两半），合成器做球面采样（纹理只采一次）
- 眼缓冲投影层只画 HUD/射线（透明 alpha），叠在 Equirect2 之上
- `XR_FB_composition_layer_settings`：Quality Super Sampling + Sharpening（有扩展才加）
- **8K+ 的 `compositor-direct` 路径**（`CreateAndroidVideoSurface` + `XR_KHR_android_surface_swapchain`，解码器 Surface 直接当 Equirect2 层采样，不占 GL 拷贝和 8K 交换链）要求运行时**真正实现** `XR_FB_composition_layer_image_layout` 的 `VERTICAL_FLIP`：解码器缓冲是 top-down 的，不翻转画面就上下颠倒。Quest 3 实现了；PICO XRT 3.0.1 枚举到扩展但从不读 `XrCompositionLayerImageLayoutFB`（`XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB` 常量不存在于其任何原生库），flip 是空操作。`CanFlipDecoderSurface()` 按 `runtimeName` 排除 Pico，此时禁用 compositor-direct：4K ERP 走 GL blit（着色器翻正），8K+ ERP 走投影路径（见下）；`ResumeSuspendedPlayback` 同一判断。诊断开关 `debug.player.erp_path=projection|blit|compositor` 可强制选路（重启生效）。

**投影路径（鱼眼，以及没有 equirect2 时的回退）**

- 网格：半径约 12m 的 195° 球冠，圆心朝 **-Z**，`angle_span = 2°`（每眼约 8.9k 顶点 / 17k 三角形）。UV 既然在片元里按视线方向逐像素算，网格只负责覆盖视场，2° 的射线误差约 0.35 个源像素（1° 是 0.09，但三角形多 4 倍；4° 开始到 1.4 像素）。Quest 3 上把 1° 降到 2° 直接省掉约 25% 的视频 pass，画面无可辨差异。
- UV **不要**靠顶点插值（会糊）。片元里用视线方向做等距鱼眼：
  `r = theta / (fov/2)`，`fov = 195°`（`options.h` 的 `kOsvFisheyeFovDeg`），圆外丢弃为黑。
  径向方向用 `normalize(dir.xy)` 直接得到，**不要**再写 `atan` + `sin/cos`：两者数学上相等（实测 UV 误差 4e-16），后者每像素多 3 个超越函数。
- 画进 projection eye buffer

- 纹理：`AMediaCodec → Surface → SurfaceTexture → samplerExternalOES`
- 滤波：LINEAR + 设备最大各向异性（`samplerExternalOES` 没有 mipmap，缩小时只剩 2×2 双线性）
- Swapchain：见 7.4

其它 `VideoMode`（`360` / `3D-SBS` / `2D`）是上游 Demo 残留，产品路径默认鱼眼。

### 7.4 眼缓冲分辨率（Pico 4 必须到面板原生）

分辨率不能拍脑袋定，按运行时的三个数算：`recommendedImageRect*`、`maxImageRect*`、`layerView.fov`。Pico 4（A8110，运行时 XRT 3.0.1）实测：

| 项 | 值 |
|----|----|
| 面板 | 4320×2160，**每眼 2160×2160** |
| `recommendedImageRect` | 1440×1584（`sdk_eyebufferX/Y` 同值） |
| `maxImageRect` | 2560×2560 |
| `layerView.fov` | L/R/U/D = ±0.907 rad → **104°×104°/眼** |
| `.osv` 片源密度 | 3840 px / 195° = **19.7 px/度**（等距鱼眼，圆心附近各向同性） |

于是：

| 眼缓冲 | 中心 px/度 | 与片源 | 与面板 | 结果 |
|--------|-----------|--------|--------|------|
| 1800×1980（1.25× recommended） | 17.3×19.0 | **0.88×（缩小）** | 0.83×/0.92×（合成器上采样 1.20×/1.09×） | 圆心附近轻微欠采样 + 非整数非等比上采样 + 层锐化 → 摩尔纹/发虚 |
| 2160×2376（1.5× recommended，Pico 现用） | 20.8×22.9 | 1.06×（放大） | 1.00×/1.10× | 横向与面板 1:1，片源不再被缩小 |

关键结论：**Pico 4 的 recommended 只有面板的 67%，1.25× recommended 仍然在面板以下**。所以 Pico 分支里鱼眼视频和照片/2D 用同一个目标：`max(recommended*3/2, 2160)` → 2160×2376（高度多出的 10% 是运行时推荐的 0.909 宽高比，给合成器的镜头 warp 留的余量，**不要**改成 2160×2160 方图）。Quest 3 的 recommended 已经≈面板，所以仍保持 1.25×（2100×2200）。

代价（Pico 4，90Hz session，`PxrMetric` 的 `FrmGpu`/`GPU`）：1800×1980 约 6.9–8.1 ms / 65–74%；2160×2376 约 9.5–10.5 ms / **95–99%**。两种情况都保持 `FPS=90/90`、`FrmLate=0`，50fps 片源 `play fps` 51–52 不受影响，但高分辨率在 Pico 4 上几乎没有 GPU 余量（长片连续播放会顶到温度墙，实测 72–77℃）。要退回：`setprop debug.player.eye_scale 0.8333`（见 11.3）。

### 7.5 调试开关（`debug.player.*`，诊断用，生产默认关闭）

`__system_property_get` 读，改完要重启应用（swapchain 在启动时建）：

| 属性 | 作用 |
|------|------|
| `debug.player.eye_scale` | 眼缓冲目标尺寸倍率，0.25–2.0，默认 1.0。`0.8333` = 旧的 Pico 1800×1980 |
| `debug.player.dump_eye <前缀>` | 渲染约 240 帧后把**左右眼缓冲**各存一张 P6 PPM（视频画面，未叠 HUD）到 `<前缀>_e{0,1}_{w}x{h}.ppm`，每进程一次。Pico 的 `screencap`/`screenrecord` 拿不到 VR 层（白屏），这是唯一能看真实渲染像素的办法；用完记得 `setprop debug.player.dump_eye ''` 并把文件删掉（每张 15 MB，路径要可写，例如 `/data/data/com.vrcam.osvplayer/files/eye`，用 `run-as` 取回） |
| `debug.player.stab` | `0` = 关掉 `.osv` / `.insv` 的陀螺仪稳定（`uStab` 恒 identity），用来区分「稳定矩阵算错」和「解码/投影问题」 |
| `debug.player.insv_basis` | `.insv` 防抖的 IMU→相机安装矩阵覆盖，9 个逗号分隔浮点（行优先 `r00,…,r22`），默认用 X6 实测矩阵 |

读 PPM 的脚本是作者本地的排障工具（`diag/eye_dump_ppm.py` 把 PPM 转 PNG、并把 sRGB 缓冲被 `glReadPixels`
解成线性的值重新编码回来；`diag/eye_crop_compare.py` 按同一视角裁两张图并排比较分辨率），
`diag/` 目录不随仓库发布。

### 7.1 HUD 文字（时间 / 缓冲速度 / 慢放标签）

进度条两端的时间、缓冲网速和 `0.2x` 是**字体纹理**，不再用片元着色器里的 7 段数码管（那套描边宽度是字形框的固定比例，只在某一个眼缓冲分辨率下合适，换分辨率就发虚/发毛）：

- `VrActivity.makeHudTextRgba(text, textPx, whOut)` 用 Android `Paint`/`Canvas` 把整串字画成白字透明底的 RGBA 位图（`DEFAULT_BOLD`，`tnum` 等宽数字）。
- `OpenGLESGraphicsPlugin::DrawHudText()` 按**眼缓冲实际像素高度**选字号：`HudPixelScaleFor()` 用 `layerView.fov` 的 `tan` 跨度和 `imageRect` 像素尺寸算出「每局部单位多少像素」，X/Y 分开算（眼缓冲像素不一定是正方形），再把位图按 1 texel = 1 像素贴到四边形上。
- `(字号, 文字)` 做 LRU 缓存（24 条）：时间每秒只重建一条几十 KB 的小纹理；分辨率变化时字号变，缓存键跟着变，自动重新栅格化。
- 滚动提示条用 `00:00` 模板量宽度，避免「9:59 → 10:00」时整条布局跳动。
- 拿不到 `Activity` / JNI / 纹理时自动回退到原来的 mode 3/4/5 七段绘制，不会空一块。
- 「删除」菜单文字仍走 `makeHudLabelRgba`（CJK 单串纹理），`DrawUIElement` 的 mode 12 负责贴图。

调字号/字重：改 `makeHudTextRgba` 的字重和调用处的 `glyphH`；**不要**把字号写死成像素值——它随眼缓冲分辨率变化。

### 7.2 HUD 删除二次确认

播放页 `⋮ → 删除` 不再直接 unlink，先弹 `DrawDeleteConfirmDialog()` 的模态面板，文案与浏览页 `AlertDialog` 一致（标题「删除」、`VrActivity.getHudDeleteConfirmText()` 的「确定删除「文件名」？此操作不可恢复。」、`getHudCancelLabel()` 的「取消」+「删除」按钮）：

- 正文由 `VrActivity.makeHudDialogTextRgba()` 用 `StaticLayout` 按面板像素宽度自动换行、超长文件名末行省略，再按 1 texel = 1 像素贴到面板上；`(px, maxWidth, maxLines, text)` 变化时才重建纹理。
- 面板、按钮、字号与内部间距都由文件顶部 `kHudDialogScale` 统一缩放（当前 `0.5`，即原设计的一半）；调大小时只改这一个系数，不要单独改某个坐标。
- 只画实体面板，不再在背后铺半透明遮罩：HUD 操作栏保持原来的亮度（提示打开期间仍不可点）。
- `m_deleteConfirmOpen` 为真时 `IsPlaybackHudVisible()` 恒真（不会被 4s 计时收掉），`UpdateHudInteraction` 只处理两个按钮（点面板外取消），并跳过进度条、上下一项、摇杆快进/切图等命中。
- 确认后才调 `deleteCurrentMedia()`：视频仍是先退出 VR 再由 Launcher 等播放器释放后删除（见 1.28.13），图片删除后留在浏览页；失败/SMB 权限不足沿用原来的 Toast 与居中提示。
- **删除失败先看 `STATUS_SHARING_VIOLATION (0xc0000043)`**：Windows 只要还有别的程序开着这个文件、且它的共享模式里没有 `FILE_SHARE_DELETE`，就拒绝任何删除（电脑上下载工具还在做种、播放器或预览窗口都是常见原因；同目录其它文件能删就是证据）。`SmbRepository.isSharingViolation()` 认出这种情况后由 Launcher 弹「文件被占用」对话框，**不要**只发一条 Toast——返回浏览页时系统会把 Toast 立刻收掉（logcat `Toast already killed`），用户会以为「什么都没发生」。
- **自己的读句柄也不能挡自己的删除**：播放管道 `share.openFile(...)` 的共享模式必须带 `FILE_SHARE_DELETE`（`SmbRepository.openPlayPipeWith`），否则 `DiskShare.rm()` 以 `DELETE` 访问重新打开会被本进程的读句柄挡掉。`PlayPipe.close()` 又是在 `smb-pipe-close` 线程里异步收尾的，所以删除前要 `SmbRepository.awaitPlayPipeCloses(...)`，并对 `isSharingViolation()` 做短重试（`SmbRepository.delete()` 里 200ms × 8）。

### 7.3 HUD 精选片段（Shorts）

播放视频时**按住扳机不动**即标记片段：`SetInputAction` 里按手记录 `m_markHoldActive/m_markHoldArmed`，超过 `kShortMarkHoldSec`（0.55s）且射线没有压在任何 HUD 控件上（`m_handOverControl`）、没有在拖进度条/摇杆快进、没有打开删除提示时进入标记；松手调 `VrActivity.addShort()`，由 Java 侧异步算 UID 并落盘。标记期间：

- **主控制条收起**：`IsScrubHintVisible()` 在 `m_shortMarking` 时返回 true，`DrawPlaybackHudControls()` 直接 return，射线也一起隐藏。
- **改用快进小进度条**：`DrawScrubHint()` 在标记时用当前播放位置画下方小条，已保存片段与正在标记的区间都按红色叠加；松手后 `RepositionHud()` 把主 HUD 重新放到当前视线前方再显示。
- **红心**：`DrawShortMarkIndicator()` 每帧按 `m_lastViewPose` 重新放置一颗跳动的红心（`uMode=6` 心形 + 正弦缩放），不绑定固定 HUD 矩阵，转头也不会跑出视野。

- 已保存片段由 `getShortsForHud()` 每 400ms 拉取一次（`RefreshHudShorts`，按手/按片段操作后 `force` 刷新），进度条上按 `[start/dur, end/dur]` 画红色块；标记中的实时区间颜色略淡。红色统一用 `graphicsplugin_opengles.cpp` 顶部的 `kShortRedAlpha`（**0.50**）——大 HUD 条和小快进条都按 50% 透明度叠在已播进度上，片段再长也不会把播放头和轨道盖死；调浓淡只改这一个常量（标记中那条是 `kShortMarkRedAlpha`，默认 0.8×）。
- 扳机按在红色块上时**先不 seek**（`m_progressPressMode=1`）：短按松手仍按原逻辑跳到该位置（`FinishProgressPress`），按住超过 `kShortDeleteHoldSec` 才弹 `OpenShortDeleteConfirmDialog()`；拖动超过 2% 自动降级为普通拖动。删除确认复用 7.2 的模态面板，`m_shortDeleteConfirm` 区分文案，确认后调 `deleteShortAt()`。
- **点空白关闭 HUD 改为松手时生效**（`m_pendingEmptyClick`）：同一次按压要先留给「按住标记」，否则 HUD 会在按下瞬间被收掉、红心与红条都看不到。
- 数据在 `ShortsStore`：每个视频以**前 128 KiB 的 MD5** 作 UID，片段只存 `{startUs,endUs}`，另附 name/path/smb/size/host 作为定位缓存（`g:<uid>` / `p:<prefsKey>` 两个前缀）。播放页与浏览页都只按 UID 取片段，不依赖路径；路径失效时由设置页「重建视频索引」扫描已登录 SMB 主机共享（并检查本地片段原目录）重新关联。
- 浏览页左侧「精选片段」页：`ShortsStore.listAll()` 列出所有片段，封面用 `ThumbnailCache.loadCover()/saveCover()`（键为 UID+startUs，磁盘在 `cache/osv_shorts`），首次用 `ThumbnailCache.extractVideoAtFile()` / `SmbThumbFetcher.fetch(..., timeUs)` 按片段起点抽帧，抽帧后仍走 `processFrame()`，所以裁切与缩略图完全一致。点卡片把 `VrActivity.pendingStartPositionUs` 设为片段起点（只用于首次 seek），片段起止本身由 `shortsQueue[index]` 提供：native 在 `SetPlayer` 里读 `getPlaybackStartUs()` / `getPlaybackEndUs()` 存进 `m_shortPlaybackStartUs/m_shortPlaybackEndUs`，`TickShortPlaybackEnd()` 到点按 HUD 的循环/连播处理（见下条）。用户拖进度条或摇杆快进时清掉 end 标记。
- **卡片样式与本地视频网格一致**：片段格子直接复用本地视频的网格参数（`gridIconSize()` / `gridColumnCount()` / `browseContentWidth()`），结构同 `makeGridCell()`——圆角 10、方形缩略图、⋮ 叠在缩略图右上、下方 14sp 文件名 + 12sp 灰色信息行（片段时间范围 + 本地/SMB）。`makeShortCard()` 负责这一格；`addShortOverflowMenuButton()` 是网格里的 ⋮（不要再把它放回卡片右侧）。
- **HUD 上一个/下一个按片段切换**：`showShorts()` 顺手把整页片段按显示顺序建成 `VrActivity.ShortClip` 列表（`mShortsClips`），`playShortAt()` 播放前调 `VrActivity.setShortsQueue(clips, index)`（内部**先拷贝再清空**，并单独维护 `shortsPlayback` 标志，见第 10 节第 20 条）。native 的 `hasPrevVideo()` / `hasNextVideo()` / `requestPlayAdjacent()` 会先看 `VrActivity.isShortPlayback()`，片段模式时按片段索引 ±1 判断；队列异常时按钮只会变灰，**不会**落到 `playQueue`（当前目录）。退出 VR 后由 `LauncherActivity.consumePendingAdjacentPlay()` 用 `playShortAt(clips, idx)` 打开相邻片段（带它自己的 start/end）；普通播放走 `playEntry()` 会 `setShortsQueue(null, -1)`，外部 `ACTION_VIEW` 的 `playUri()` 同样清空。片段队列只在内存里，删除源文件时 `removePendingDeletedFromPlaylists()` 一并剔除对应片段。
- **循环 / 连播（HUD 按钮行左端切换，不再是设置项）**：按钮行最左边是一个方形箭头按钮，图标是两个首尾相接的循环箭头；中间有「1」表示循环当前视频/片段，没有「1」表示连播（`DrawUIElement` 的 `uMode=13`，`uTimeFmt=1` 才画那个「1」）；`kHudPlayModeL/R` 定位，`DrawPlaybackHudControls()` 画、`UpdateHudInteraction()` 命中，点一下在两种状态间切换；状态存 `VideoPrefs.loadPlayAutoNext()`（全局，跨启动保留），native 在 `SetPlayer` 里用 `getPlayAutoNext()` 读一次，点击时 `setPlayAutoNext()` 写回。
  - **普通视频**：循环 = `CPlayer` 自己的 EOS 回到 0（原有行为）；连播 = `TickAutoNext()` 在距结尾 `kAutoNextLeadUs`（0.3s）时请求 `requestPlayAdjacent(1)` 并退出 VR，Launcher 打开目录队列里的下一个视频。目录里最后一个没有下一个，仍按循环播。
  - **精选片段**：循环 = seek 回 `m_shortPlaybackStartUs` 重复这一段（`m_shortRewindPending` 等 seek 落地，避免同一帧反复 seek）；连播 = `VrActivity.advanceShortClipForLoop()`（`()[J`）把 `shortsQueueIndex` +1 并回绕到 0，返回 `{start,end,sameFile,index}`——**同一个源文件**就地 seek 到下一段（`m_shortPlaybackStartUs/EndUs` 换成新片段，`m_adjacentAvailCached` 置 false 让上/下一个可用性重算）；**换文件**时 Java 置 `pendingShortLoopNext`，native 置 `m_wantsExitPlayback` 退出 VR，Launcher 的 `consumePendingShortLoopNext()` 用已经前进过的索引 `playShortAt()` 打开下一段（会有一两秒黑屏，和手按「下一个」同一条通道）。
  - 片段太短（< 0.3s）或拿不到队列时退回原来的「seek 到结尾并暂停」。

### 7.6 HUD 文件名（进度条上方标题）

HUD 进度条上方有一行居中的文件名，视频和照片共用，只跟随 HUD 的显隐（不单独常驻）：

- **文案**：`VrActivity.getHudMediaTitle()`。优先 `playQueue[playQueueIndex].name`（SMB、`content://` 也拿到纯文件名），外部 `ACTION_VIEW` 没有队列时回退 `videoPath` 的 basename。native 的 `RefreshHudTitle(force)` 把结果缓存进 `m_hudTitle`，拿到后每帧直接返回；取不到时最多每秒重试一次（不是每帧一次 JNI）。
- **照片翻页**：`playQueueIndex` 变化就 `force` 重取（`m_hudTitlePhotoIndex` 记录上次的 index），所以摇杆切图后标题跟着变；视频在一次播放里文件不会变，`SetPlayer` / `SetPhotoMode` 清空缓存。
- **栅格化**：`VrActivity.makeHudTitleRgba(text, textPx, maxWidthPx, whOut)` 先用 `TextUtils.ellipsize` 按 `kHudTitleMaxW * ps.x` 截断再加省略号，返回紧贴字形的 RGBA 位图；字号由 `kHudTitleGlyphH`（当前 `0.024`，比时间码的 `0.030` 小）决定，字重是常规体（`Typeface.DEFAULT`，不是时间码的 bold）。native 的 `AcquireHudTextTexture(..., maxWidthPx)` 复用同一个 LRU（键里带 `t|px|maxWidth`），`DrawHudTitle()` 按 1 texel = 1 像素贴在进度条上方居中。
- **位置与底板**：`kHudTitleGlyphH / kHudTitleLineH / kHudTitleGap / kHudTitlePadT / kHudTitleMaxW`（`graphicsplugin_opengles.cpp` 顶部）。`DrawHudBackdrop()` 在 `m_hudTitle` 非空时把板上沿抬高一行，标题仍压在灰板上；调字号/行高只改这几个常量。
- 名字过长只省略末尾，不换行（中英文都由 Android 断字）；标题在进度条上方，不会盖到时间码和按钮。

---

## 8. 颜色（D-Log M）

Osmo 360 10bit 片源是 **D-Log M**，文件却常标 `bt709`。当 Rec.709 直出会发白。

片元着色器在 `graphicsplugin_opengles.cpp`：

- D-Log M → 线性：Thatcher Freeman Pocket 3 DCTL（Osmo 同族）
- 电影 D-Log：DJI X7 白皮书 / colour-science（手柄模式 4）
- **缓冲格式决定默认调色，与 flavor 无关**：`SelectColorSwapchainFormat()` 在两边都优先 `GL_SRGB8_ALPHA8`（Pico 4 也支持，log 里格式表 `[35907]`=0x8C43），写缓冲时 `glDisable(GL_FRAMEBUFFER_SRGB)`。合成器会把 sRGB 缓冲解码回线性，所以 shader 要写 **显示编码** 值：
  - `.osv`（D-Log M）→ 默认模式 **2 D-Log M + Rec.709 OETF**
  - Q3U / SBS / 2D（Rec.709 相机信号）→ 固定模式 **0 直出**
- **回退**：运行时只给线性缓冲（无 sRGB 格式）时，自动改用模式 **1 D-Log M 线性**，配色空间扩展（`XR_FB_color_space` Rec.709）才正确。
- 这个判断集中在 `ConfigureColorPipeline()`：`onxr_program` 选完 swapchain 格式后调用一次，按实际格式设置默认档位。

> 坑：Pico 4 的运行时（XRT 3.0.1）**不再提供** `XR_FB_color_space`（日志 `colorSpace=0`）。早期按「Pico = 线性缓冲 + 模式 1」写死会让 Q3U/SBS 的直出画面在 sRGB 合成下发白、发雾；只有跟随缓冲格式选档才不会偏。

**不要**再对 OES 结果做硬 10bit limited 拉伸当默认（会放大雪花）。Limited（X 键）用软 16–235 展开。

### 手柄调色（调试用，未接 UI）

左下角色块表示当前模式（Y 可关）。

| 输入 | 作用 |
|------|------|
| A | 切换模式 0–5 |
| B | 复位曝光/对比度/伽马/饱和度 |
| X | 10bit limited 展开 |
| Y | 色块开关 |
| 右摇杆 上下 / 左右 | 曝光 / 对比度 |
| 左摇杆 上下 / 左右 | 伽马 / 饱和度 |

| 色块 | 模式 |
|------|------|
| 红 | 0 直出 |
| 绿 | 1 D-Log M 线性（仅线性缓冲回退时默认） |
| 蓝 | 2 D-Log M + Rec.709 OETF（sRGB 缓冲默认） |
| 黄 | 3 D-Log M + Rec.1886 |
| 品红 | 4 电影 D-Log + Rec.709 |
| 白 | 5 只做 limited |

logcat：`adb logcat -s player:E`  
切模式会打 `color mode=... exp=... con=...`

把某一档写死产品默认时，改 `ConfigureColorPipeline()` 里的取档逻辑（按缓冲格式给 `m_colorMode`），不要写回 `m_colorMode` 的成员初始值——它只是占位，会在选完 swapchain 格式后被覆盖。

---

## 9. 数据流（一帧）

```
.osv
  → AMediaExtractor（两路 HEVC + AAC 同选）
  → 左/右 AMediaCodec 输出到各自 ANativeWindow
  → 成对 PTS 且不在 stereo render 中，才 render=true 送屏
  → [Equirect2] RenderVideoEquirectEye ×2 + RenderHudOnly 投影层
  → [回退] RenderView 鱼眼球 ×2
  → xrEndFrame（Equirect 层 + HUD 层 / 或单投影层；可选锐化）
```

音频：同一 extractor 的音频轨 → `AMediaCodec` → Oboe。视频以配对 PTS 的时钟为准；音频目前独立写出，极端卡顿时可能略偏，以左右眼对齐为优先。

---

## 10. 改代码时不要回退的坑

1. **双 extractor 拆左右** — 大文件第二路起不来。
2. **CPU 拷 NV12/P010 再 `glTexImage2D`** — 双 4K50 会卡死。
3. **同一帧连续 `updateTexImage` 两路 OES** — 左眼黑。
4. **没新帧就 `glClear` 黑** — 90Hz vs 50fps 会闪。应重画上一帧。
5. **`queued` 限制最多 2 帧才送屏** — 握手减不掉会卡住，画面停、声音还在。
6. **Surface 的 `size==0` 当丢帧** — 左眼起不来。
7. **D-Log M 当 Rec.709 直出，或线性缓冲上再 OETF** — 发白。
8. **按 flavor 写死默认调色档位** — Pico 4 运行时可能没有 `XR_FB_color_space`，写死「Pico=线性」会让 sRGB 合成下的直出内容发白；档位要跟随 `ConfigureColorPipeline()` 选到的缓冲格式。
9. **limited 展开 + 暴力伽马** — 颗粒变重。
10. **XR 线程里 `ksGpuWindow_SwapBuffers`** — 会卡住合成。
11. **在 `InitializeDevice` 之前建 Surface** — 没有当前 GL 上下文。
12. **把鱼眼网格细分开回 1°，或在片元里用 `atan`+`sin/cos` 算 UV** — 画面一样，但 Quest 3 视频 pass 会从 1.54ms/眼涨回 2.4–2.6ms/眼（GPU 43% → 57%）。
13. **每帧查慢放插帧设置 / 每个鱼眼 1x 帧都取 SurfaceTexture 时间戳** — 普通播放用不到，白白多几次 JNI；设置改为 0.5s 轮询 + 切换时立即刷新。
14. **SMB 读句柄不带 `FILE_SHARE_DELETE`、或在 `PlayPipe.close()` 完成前就去 `rm()`** — 播放页 HUD 删除报 `STATUS_SHARING_VIOLATION`，视频看起来没删掉（见 7.2）。
15. **浏览页进度条用当前 `pos`，或只在 1%–98% 时才画** — 循环播放回到 0、看完停在结尾时条会消失，已看过的视频看起来像没播过。要用 `VideoPrefs.State.maxPositionUs`（prefs 里的 `maxpos`，只增不减）；只要标记过已播放就一定画。
16. **改 `VrActivity.savePlaybackState` 的参数列表时不同步改 native 的签名串** — `openxr_program.cpp` 里 `GetMethodID(..., "(JJJIFFFFZ)V")` 找不到方法会直接返回、静默不写进度（logcat 没有 `saved prefs`）。
17. **HUD 点击共用一个全局 trigger 标志** — 两只手柄的射线都在画（`DrawRays`），若「扳机按下了 / 正按住」只存一份，右手扳机就会点到左手瞄准的按钮（反之亦然），按住时还会用另一只手的射线拖进度条、音量。`m_triggerPressedPending[2]`（按下边沿）与 `m_triggerHeld[2]`（按住）必须按手分开，`UpdateHudInteraction` 里只用**按下那只手**的命中做点击，空白点击（关闭 HUD / 取消删除提示）也只由它决定；「双击扳机收藏」按手计时，左右手各按一次不算双击。
18. **精选片段用文件路径当 ID** — 必须用前 128 KiB 的 MD5（`ShortsStore`），片段只记起止时间；路径只作定位缓存，移动/改名后靠设置页重建索引修复。改 `addShort` 的 JNI 签名时同步改 native 的 `GetMethodID(..., "(JJJ)V")`。
19. **按下扳机就立刻收起 HUD** — 同一次按压要留给「按住标记」，空白点击必须延到松手再收（`m_pendingEmptyClick`），否则标记期间看不到红心/红条，红条长按删除也无从触发。
20. **`VrActivity.setShortsQueue()` 先 `clear()` 再拷贝** — HUD 上一个/下一个传入的列表就是 `VrActivity.shortsQueue` 本身，先 clear 会把源列表一起清空，`isEmpty()` 随后返回 true，队列被静默丢掉、`shortsQueueIndex` 回到 -1。现象很隐蔽：**第一次点上一个/下一个正常（它已经取到了要播的片段），之后 HUD 的按钮就退回所在目录的队列**，跳到目录里的下一个视频。必须先 `new ArrayList<>(clips)` 拷贝再 clear。另外 `shortsPlayback` 标志与队列内容分开维护：`isShortPlayback()` 只看这个标志，队列万一被清空时 HUD 按钮只会变灰，不会掉进目录队列；`playShortAt()` 装完队列会核对大小与索引，不匹配就打 `shorts queue not installed` 警告。
21. **Pico 4 的鱼眼眼缓冲停在 1.25× recommended（1800×1980）** — 该运行时的 recommended 只有面板的 67%，1.25× 仍在 2160×2160 面板以下：合成器要把画面放大 1.20×/1.09×（非整数、非等比），层上还开着 Quality Sharpening，细密纹理就会出现摩尔纹/发虚；同时 1800 宽只有 17.3 px/度，比 195° 片源的 19.7 px/度还低，圆心附近变成**缩小**采样（`samplerExternalOES` 没有 mipmap）。Pico 分支必须用 1.5× recommended + 2160 下限（2160×2376）。别为了省 GPU 退回 1.25×，也别把高度改成 2160（丢 warp 余量）。见 7.4。
22. **为了让日志好看而把 GL 调试回调都打到 Info** — Pico 运行时每帧发一条 `vr-marker,frame_end` 通知，`DebugMessageCallback` 原来 Info 级输出＝每帧一次字符串分配 + logd 写，90Hz 下几秒钟就把 logcat ring buffer 冲掉（一次性诊断日志全丢）。通知走 Verbose，只有 HIGH/MEDIUM 才进 Error/Warning。
23. **HUD 标题的 JNI 签名多写一个 `I`** — Java 的 `makeHudTitleRgba(String, int, int, int[])` 只有两个 int，描述符是 `(Ljava/lang/String;II[I)Ljava/nio/ByteBuffer;`。写成 `(Ljava/lang/String;III[I)` 时 `GetMethodID` 返回 null 并留下 pending `NoSuchMethodError`：标题当然不会出现，下一帧任何 JNI 调用（哪怕是 `GetObjectClass`）都会 `JNI DETECTED ERROR … Abort` 直接把进程打掉，看起来像随机闪退。`AcquireHudTextTexture()` 在 `GetMethodID` 之后会清一次异常并当作「没有文字」，但签名仍必须和 Java 对齐；照片翻页只在 index 变化时重取（见 7.6）。
24. **SMB 缓存了旧 Wi-Fi `Network` 或已关闭 / 半开的 browse 会话却不刷新** — Wi-Fi 重连 / VPN 切换后旧 `Network` 失效，`bindSocket` 报 `ENONET` 且一直失败；缓存的 `DiskShare` 关闭或连接半开时 `list()` 反复报错却不重建。`SmbNetwork.prepareLanSocket()` 必须先 `ensureFreshWifi()` 校验 Network 仍可用（非 VPN 的 Wi-Fi/以太网），失败后刷新重试一次；`SmbRepository.list()` / `listShares()` / `delete()` 持锁执行，`isTransportFailure()` 认出传输类错误后 `closeBrowseLocked()` + 重试一次（只动浏览会话，不关播放会话）；`LauncherActivity.onDestroy()` 必须 `mIo.shutdownNow()`，否则旧实例任务会和新实例并发操作单例仓库、互相拆掉会话（`connectAndShowShares()` 另用 `mConnectingHost` 防连点叠加）。

---

## 11. 编译与安装

依赖版本、安装清单与环境变量见 **[build.md](build.md)**。

一键（头显需开 USB 调试）：

```powershell
# Pico（默认）
powershell -ExecutionPolicy Bypass -File .\install.ps1

# Quest 3
$env:VR_FLAVOR = 'quest'; powershell -ExecutionPolicy Bypass -File .\install.ps1
```

无设备时仍会打出 APK 到项目根目录。仅编译（`cd android`）：

```powershell
.\gradlew.bat assemblePicoDebug    # → build/outputs/apk/pico/debug/MemoVR-pico-debug.apk
.\gradlew.bat assembleQuestDebug   # → build/outputs/apk/quest/debug/MemoVR-quest-debug.apk
```

只要结果、不管细节时用脚本（四个变体 + 验签 + 按版本号暂存到 `dist/`）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Both
```

CMake 产物名是 `player`（`libplayer.so`），`VrActivity` 的 `android.app.lib_name` 必须与此一致。

### 11.1 两个 flavor 的差异（改代码时确认落到哪边）

| 项 | `pico` | `quest` |
|----|--------|---------|
| CMake 宏 | `-DVR_PLATFORM=PICO` → `VR_PLATFORM_PICO=1`（默认分支） | `-DVR_PLATFORM=QUEST` → `VR_PLATFORM_QUEST=1` |
| OpenXR loader | 仓库内 `openxr_loader/arm64-v8a/libopenxr_loader.so` | Maven `org.khronos.openxr:openxr_loader_for_android`（`OpenXR::openxr_loader`） |
| 头文件 | `openxr_loader/include`（Pico SDK，1.0.24） | 同一个目录优先，因此也按 1.0.24 编译 |
| minSdk / targetSdk | 26 / 35（一个 APK 覆盖 PICO OS 5 与 OS 6） | 29 / 34 |
| 清单 | `app/manifests/pico/AndroidManifest.xml`（传统存储权限、`pvr.app.type`） | `app/manifests/quest/AndroidManifest.xml`（Khronos OpenXR 权限） |
| 色彩 | 眼缓冲都优先 `GL_SRGB8_ALPHA8`，默认档位由 `ConfigureColorPipeline()` 按实际格式决定（D-Log=2，Q3U/SBS/2D 直出=0；仅线性缓冲时回退 1） |
| 眼缓冲 | 约 2160，超采样 1.5× | 约 2208，超采样 1.75× |

代码里用 `#if defined(VR_PLATFORM_QUEST)` 分流，现在只剩 2 处、1 个文件：swapchain 目标尺寸（`openxr_program.cpp` 宽/高各一处）。色彩、equirect2、`XR_FB_composition_layer_settings`、刷新率、线程设置都按运行时能力动态启用，Pico 缺哪个就走回退路径，不要用平台宏去写死。

**Pico 的 minSdk 是 26**，Android 28 才有的 NDK 符号（如 `AMEDIAFORMAT_KEY_PRIORITY` / `OPERATING_RATE`）在 Pico 构建里编译不过；`player.cpp` 的 `ApplyCodecTuning()` 改用字符串 key + `android_get_device_api_level()` 运行时判断，新增 NDK 调用时注意同样处理。

### 11.2 版本号与发版

版本号只有一个来源：`android/build.gradle` 的 `def appVersionName`，`versionCode` 由它推导（`major*10000 + minor*100 + patch`，1.28.15 → 12815）。`AndroidManifest.xml` 里不再写版本号；两个 flavor 共用一个号，Quest 只靠 `versionNameSuffix "-quest3"` 区分显示名。

一次发版：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Version 1.33.1 -NotesFile 发布说明.md
```

它会改版本号 → 构建 pico/quest release → 验签 → 提交 → 打 `v1.33.1` → 推送 → `gh release`（两个 APK 都挂上）。工作区有其它改动默认拒绝执行，避免脏改动进 tag；`-DryRun` / `-SkipPush` / `-SkipUpload` 可按需拆步。CI 见 `.github/workflows/build.yml`，每次 push/PR 都会构建 pico/quest × debug/release 四个变体。

完整流程与参数见 **[release.md](release.md)** 与 **[build.md](build.md)**。

---

## 12. 常见维护任务该改哪

| 需求 | 位置 |
|------|------|
| 左右眼对调 | `player.cpp` `hevcToEye` |
| 同步更严/更松 | `player.cpp` `kPairSlackUs`、`inStereoRender` |
| 鱼眼 FOV / 投影 | `options.h` 的 `kOsvFisheyeFovDeg`（改这一个值即可，片元 `halfFov` uniform、`calculateFisheyeAttribute` 与 equirect 回退都跟着变） |
| 默认调色 | `OpenGLESGraphicsPlugin::ConfigureColorPipeline()`（档位由缓冲格式决定）；D-Log 曲线在 `dlogmToLinear` |
| 清晰度 / 分辨率 | 眼缓冲尺寸与算法见 **7.4**（`CreateSwapchains` 的 `targetW/H`）；Equirect2 视频层 `CreateVideoEquirectSwapchains`；OES 各向异性；调试倍率 `debug.player.eye_scale`（7.5） |
| HUD 文字（时间/网速/慢放） | `graphicsplugin_opengles.cpp` `DrawHudText()`；Java 侧 `VrActivity.makeHudTextRgba()`（见 7.1） |
| HUD 文件名（进度条上方） | `graphicsplugin_opengles.cpp` 的 `kHudTitle*` / `RefreshHudTitle()` / `DrawHudTitle()`；Java 侧 `VrActivity.getHudMediaTitle()` / `makeHudTitleRgba()`（见 7.6） |
| HUD 删除确认 | `graphicsplugin_opengles.cpp` `OpenDeleteConfirmDialog()` / `DrawDeleteConfirmDialog()`；检查 `m_deleteConfirmOpen`；Java 侧 `VrActivity.getHudDeleteConfirmText()` / `makeHudDialogTextRgba()`（见 7.2） |
| 精选片段 / 封面 / 重建索引 | 存储 `ShortsStore.java`；HUD 标记与红条 `graphicsplugin_opengles.cpp` `m_shortMarking` / `RefreshHudShorts`；浏览页 `LauncherActivity.loadShorts()`；抽帧 `ThumbnailCache.extractVideoAtFile`；索引 `LauncherActivity.rebuildIndex()`（见 7.3） |
| 精选片段页卡片样式 | `LauncherActivity.makeShortCard()` / `addShortOverflowMenuButton()`，网格参数与 `makeGridCell()` 共用（见 7.3） |
| 循环 / 连播（HUD 切换） | `graphicsplugin_opengles.cpp` `DrawPlaybackHudControls()`（按钮行左端的循环箭头，`uMode=13`）+ `UpdateHudInteraction()`；状态 `VideoPrefs.loadPlayAutoNext()`；普通视频 `TickAutoNext()`；片段 `TickShortPlaybackEnd()` / `advanceShortClipForLoop()` / `consumePendingShortLoopNext()`（见 7.3） |
| HUD 上一个/下一个 | `VrActivity.hasPrevVideo()` / `hasNextVideo()` / `requestPlayAdjacent()`（先看 `shortsQueue`，否则 `playQueue`）；浏览页 `consumePendingAdjacentPlay()`（见 7.3） |
| 文件关联、权限 | `AndroidManifest.xml`、`LauncherActivity.java` |
| 手柄绑定 | `openxr_program.cpp` `InitializeActions` / `PollActions` |
| HUD 射线点击 / 悬停 / 按住拖动 | `graphicsplugin_opengles.cpp` `SetInputAction`（按下边沿、按住，按手记录）→ `UpdateHudInteraction`（每只手各自命中，只有按下那只手能点击） |
| 循环播放 | `player.cpp` EOS 分支 |
| 浏览页已播进度条 | `LauncherActivity.addWatchedProgressBar()`；`VideoPrefs.progressFraction()`（读 `maxpos` 高水位）；`CPlayer::getMaxPositionUs()` / `notePositionUs()` |

产品化时建议：去掉左下角色块、把手柄调色收进正式菜单（见 [README 路线图](../README.md#路线图--todo)：LUT、校准）。
