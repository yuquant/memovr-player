# 案例：Quest 3 播放 `.osv` 时的「雪花 + 水波斜长条」伪影

一次完整的疑难排查记录：现象 → 被推翻的假设 → 决定性变量 → 修复与验证。
对应版本 **1.32.0**，代码改动在 `android/app/openxr_program.cpp`（`RequestDisplayRefresh()` /
`NeedsRefreshLock()`）。

## 摘要

| 项 | 结论 |
|----|------|
| 现象 | Quest 3 播放 OSV 时偶发出现斜长条 + 雪花，左右眼各一道，双眼叠加像 X 形，持续约 1 秒 |
| 关键观察 | 头转动时条带**钉在镜片上不动**（屏幕空间），本地文件与 SMB 都出现，PICO 4 从不出现 |
| 误判 | 一开始怀疑解码 / 立体配对 / 提交时序、层配置、GPU 降档、防抖插值 |
| 实际根因 | app 为 50 fps 鱼眼片源主动请求 **90 Hz**，Quest 3 长时间停在 90 Hz 稳态；该稳态下合成器 warp / ASW 非整数重投影 / DSC-DSI 时序裕量不足 |
| 修复 | 对「帧率与 72 / 90 都不整除」的重型鱼眼片源，改为请求**最低可用档（72 Hz）且只请求一次** |
| 验证 | `dumpsys display` 的稳态帧率、`player` 日志里的 `request refresh`、长播 ≥10 分钟统计出现次数 |

## 现象

- 画面出现**水波状斜长条**，有时伴随**雪花噪点**，暗场（背景黑）更容易看到。
- **左右眼各一道**，两眼叠加后有时呈 X 形。
- 持续不到 1 秒，出现时间随机，可能几分钟才一次，也可能连续几次。
- **头转动时条带钉在镜片上**，不随场景移动。
- 本地文件与 SMB 都出现；**PICO 4 没有**，Quest 3 有时出现。

## 环境

Quest 3 + 本工程 `quest` flavor，片源为改装 DJI Osmo 360 的 `.osv`（`3840×3840 @ 50 fps`，
双路 HEVC Main 10，195° 等距鱼眼）。日志通过 `adb logcat -d -s player:V` 与
`dumpsys display` 采集。

## 排查过程

### 第一轮：先怀疑解码与立体配对

`.osv` 是双路 HEVC，左右眼必须按 PTS 严格配对才上屏（见 [architecture.md 第 6 节](../architecture.md)）。
如果配对闸门有洞，「左眼已画、右眼未画」时塞进下一帧，就会表现为单眼坏一条、左右眼错位。

**怎么排除的**：把眼缓冲直接 dump 成 PPM（`debug.player.dump_eye`）。

- 6 张眼缓冲全部干净：伪影**不在 app 画出来的内容里**。
- 57 MB 完整日志里没有 Codec2 / kgsl fault，没有解码器报错。
- 逐项关掉可疑路径（`gl_sync` 的 glFlush / glFinish、`gpu_level` GPU 降档、`stab` 关掉陀螺防抖、
  `eye_scale` 改眼缓冲尺寸、`layer_settings` 改合成层参数）后，伪影出现频率**没有任何变化**。

结论：方向错了，问题在「帧提交之后到面板之间」。

### 第二轮：转向显示链路

「头转动时条带钉在镜片上」是最强的约束：球面是世界锁定的，如果坏带来自视频纹理，它会随画面滑走；
钉住不动说明它是**屏幕空间**的，也就是合成器 warp / 重投影 / 面板链路。

这一轮把注意力从「谁画坏了」转到「谁在合成时补帧」。日志里 `com.oculus.vrruntimeservice` 在退出播放时
打出 `ASW: AppMVSource / SpaceWarpDistortionMesh / SpaceWarp instance destroyed`，证明 ASW / SpaceWarp
在播放期确实在跑，而它的畸变网格是**按眼各一份**的——正好对上「左右眼各一道、叠成 X 形」。

### 第三轮：以为是「切换次数」太多（被推翻）

日志显示播放期间 `dsi_display_set_mode` 在 72 ↔ 90 Hz 之间反复切换，4 分钟内 8 次，中间还会
「回落 72 后 1~2 秒又回 90」。于是假设是**频道切换这个动作**本身把管线打断了。

**被推翻的方式**：把刷新率锁到 72 Hz 后伪影消失，但日志复核发现 `dsi_display_set_mode` **仍有 29 次**
（比修复前更多），只是形态翻转——72 变成稳态，`DisplaySyncGate` 每隔十几秒短暂探到 90，
0.2~1.5 秒后立刻回 72。

> 切换次数不降反升，伪影却消失了 ⇒ 致病条件是**稳态帧率**，不是切换瞬间。

### 第四轮：检查 app 为什么要 90 Hz

`ChooseRefreshHz()` 的逻辑是「取最接近片源帧率整数倍的档位」。50 fps → 50×2 = 100，最接近 90，
误差 10%，代码里「No integer match」的回退分支实际走不到，于是 app 每个会话都主动
`xrRequestDisplayRefreshRateFB(90)`。

而 90 / 50 = **1.8**，不是整数：

- ASW / PTW 的补帧与 warp 网格相位每帧都在漂（非整数外推）；
- 90 Hz 合成叠加双路 8K 10-bit 解码，DSC / DSI 时序裕量更紧；
- 左右眼各一份镜像 warp 网格 ⇒ 各一道、叠成 X 形；
- 未 resolve 的 tile / 未初始化显存 ⇒ 暗场雪花；
- 畸变把 tile 边界弯成长斜带 ⇒ 水波斜条。

PICO 4 的运行时刷新率策略不同，从不进入 90 Hz 稳态，所以一直没有这个现象。

## 修复

`android/app/openxr_program.cpp` 新增 `NeedsRefreshLock()`，并由 `RequestDisplayRefresh()` 调用：

```cpp
bool NeedsRefreshLock(const std::vector<float>& rates, float contentFps) const {
#if defined(VR_PLATFORM_QUEST)
    const bool heavyFisheye = m_options.VideoMode == "200-FISHEYE-TB" ||
                              m_options.VideoMode == "190-FISHEYE";
    if (!heavyFisheye || contentFps < 10.f) return false;
    for (float r : rates) {                 // 只看 fisheye 实际候选的档（<= 90 Hz）
        if (r < 60.f || r > 90.f) continue;
        const float ratio = r / contentFps;
        if (std::fabs(ratio - std::round(ratio)) < 0.02f) return false;   // 有整数倍档就不锁
    }
    return true;
#else
    return false;                           // pico flavor 保持原逻辑
#endif
}
```

命中时不再取 `ChooseRefreshHz()` 的结果，而是取 `rates` 里 ≥ 60 Hz 的**最低档**（Quest 3 上即运行时默认
72 Hz），且因为 `m_appliedRefreshHz` 去重，同一档只会请求一次。

- 只对 `190-FISHEYE`（OSV）与 `200-FISHEYE-TB`（QooCam 3 Ultra）这类重型鱼眼片源生效；
- `pico` flavor 不受影响（`NeedsRefreshLock()` 返回 false，仍走原逻辑）；
- **1.32.0 起默认生效，不需要任何 `setprop`**，装上新包重启一次 app 即可。

保留诊断覆盖 `debug.player.force_hz`，可在同一会话内热切做 A/B（不必重装）：

| 值 | 行为 |
|----|------|
| 未设置 / `0` | 修复后的行为（50 fps 鱼眼锁最低档 72 Hz） |
| `72` / `90` / `120` | 强制请求该档 |
| `-1` | 完全不调用 `xrRequestDisplayRefreshRateFB` |
| `-2` | 恢复修复前的 `ChooseRefreshHz` 行为（对照） |

## 怎么验证

```bash
adb shell dumpsys display | grep renderFrameRate               # 播放中稳态应为 72
adb logcat -d -s player:V | grep -i "request refresh"          # 应看到 request refresh 72.0 Hz
adb logcat -d | grep -E "dsi_display_set_mode|DisplaySyncGate" # 偶发 90 尖峰 0.2~1.5 s 即回落属正常
```

注意：**切换次数不会减少**（实测锁 72 后仍有 29 次），判断依据是稳态帧率而不是切换次数。
伪影是 <1 秒的稀疏随机事件，**长播 ≥10 分钟并记出现次数**才有统计效力，短时「没看到」不算验证。

## 可复用的经验

1. **先分清「世界锁定」还是「屏幕空间」**。头转动时伪影跟场景走，问题在内容生成；钉在镜片上，
   问题在合成 / 重投影 / 面板链路。这一条判断把排查范围砍掉一半。
2. **排除法要留证据**。眼缓冲 dump（PPM）、完整 logcat、每一项参数改动前后的出现次数，
   比「试了好像没用」有力得多。
3. **不要相信「某次改动后没再看到」**。稀疏随机问题必须先建立基线频率，再比较。
4. **区分「事件」与「稳态」**。同为 72↔90 切换，切换次数和稳态帧率是两个完全不同的变量，
   这次正是把两者混为一谈才多绕了一轮。
5. **优先做可热切的诊断开关**（`debug.player.*` 属性），一次只改一个变量，避免重装与重启带来的干扰。
