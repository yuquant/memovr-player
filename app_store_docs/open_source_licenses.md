# MemoVR 第三方开源许可说明

对应待办 **第 21 项（建议）**。可放在应用「关于」页外链、官网，或随商店补充材料提供。  
版本号以当前工程 `android/build.gradle` / 本地 libs 为准（约 1.28.0）。

> 说明：APK packaging 配置中曾 `exclude 'META-INF/LICENSE*'` 等条目，因此**不宜依赖 APK 内嵌 META-INF 许可证文件**；请以本页或官网声明为准。

---

## 依赖一览

| 组件 | 用途 | 声明版本（工程内） | 常见许可 |
|------|------|-------------------|----------|
| Khronos OpenXR Loader for Android | Quest OpenXR 运行时加载 | `org.khronos.openxr:openxr_loader_for_android:1.1.63` | Apache-2.0（以上游为准） |
| OpenXR headers / sample-derived native code | XR 会话与渲染 | 工程内 `openxr_loader` / `openxr_program.cpp` 等 | Apache-2.0 / Khronos 许可（以文件头为准） |
| Oboe | 低延迟音频 | `libs/oboe-1.6.0.aar` | Apache-2.0 |
| smbj | SMB2/3 客户端 | `com.hierynomus:smbj:0.11.5` | Apache-2.0 |
| Bouncy Castle (`bcprov-jdk15to18`) | smbj 加密依赖 | `1.78.1` | MIT（Bouncy Castle） |
| Rapid7 dcerpc | Windows 共享枚举（SRVSVC） | `0.12.13` | 见上游仓库许可证 |
| Guava | dcerpc 等依赖 | `31.1-android` | Apache-2.0 |
| SLF4J NOP | 日志门面空实现 | `1.7.36` | MIT |

Android / Meta / 系统 SDK 按各自平台条款，不在本表展开。

---

## 简短「关于」页可用段落（英文）

```
MemoVR uses third-party open-source components including the Khronos OpenXR Loader, Google Oboe, hierynomus smbj, Bouncy Castle, Rapid7 dcerpc, Guava, and SLF4J. Their licenses (typically Apache-2.0 or MIT) remain with their respective copyright holders. Full notices: {{WEBSITE_URL}}/licenses or the project documentation.
```

## 中文

```
MemoVR 使用了包括 Khronos OpenXR Loader、Google Oboe、hierynomus smbj、Bouncy Castle、Rapid7 dcerpc、Guava、SLF4J 等第三方开源组件。许可协议（多为 Apache-2.0 或 MIT）归各版权方所有。完整说明见：{{WEBSITE_URL}}/licenses 或项目文档。
```

---

## 维护建议

- 升级依赖后同步更新本表版本号。  
- 若日后加入 FFmpeg 等 copyleft 组件，需单独评估发布义务后再上架。  
- 正式法务场景请核对各上游 `LICENSE` 原文，本页仅为开发者自用清单。
