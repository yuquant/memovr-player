# MemoVR Player

**Make VR a simpler way to record life.** A local / LAN VR video player for standalone headsets. Drop the
files your VR camera just shot into the headset and watch them — no export, no transcoding, no stitching.

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-PICO%20%7C%20Quest-lightgrey.svg)](#requirements)
[![Version](https://img.shields.io/badge/version-1.33.1-green.svg)](CHANGELOG.md)

- Package: `com.vrcam.osvplayer` · Native library: `libplayer.so` (OpenXR + OpenGL ES)
- [中文](README.md) | English

## The problem

VR cameras shoot **dual-fisheye stereo video**: the raw file has no stitched sphere, so ordinary players show
two circles. The usual workflow is to export, stitch and transcode on a desktop into SBS/ERP, then copy the
result back to the headset — tens of minutes per clip, which makes a large library unusable.

MemoVR Player parses the raw footage on the headset itself and does **per-pixel fisheye reprojection plus
real-time gyro stabilization** while it plays.

## Features

- **Plays camera originals** — `.osv` (195° dual fisheye, dual HEVC Main 10) and QooCam 3 Ultra top/bottom
  fisheye (200°) straight from the file; no proxy, no intermediate render.
- **Real-time stabilization** — reads the camera's recorded gyro (`djmd` / `kfix`) and cancels walking shake
  with a speed-adaptive bidirectional smoother; long clips can pre-compute the first seconds before playback.
- **Three sources** — on-device storage, USB drives, and LAN SMB shares (read/write, so footage can be deleted
  from the headset; streamed on demand).
- **VR180 photos** — JPG / PNG, SBS ERP VR180 or flat 2D chosen by aspect ratio; prefetches the next frames on SMB.
- **Shorts** — hold the trigger during playback to mark a range; ranges are shown in red on the scrubber and get
  their own browse page. Clips are keyed by the MD5 of the first 128 KB, so moves/renames can be re-linked.
- **Complete in-headset UI** — ray-interaction transport bar, font-rasterized timecodes and file names, media
  volume of the headset itself, two-step delete, loop / auto-next, 0.2x slow motion with cross-fade frames,
  per-file playback position and brightness.
- **Browsing** — thumbnail grid with sortable order, favorites, batch delete, Chinese / English UI.

## Supported formats

| Type | Handling |
|------|----------|
| `.osv` | DJI-style dual fisheye, played as 195° fisheye with real-time stabilization |
| QooCam 3 Ultra dual fisheye | Aspect ~1:2 → top/bottom fisheye (200°), real-time stabilization |
| Other `.mp4` | Aspect ~2:1 → SBS ERP VR180; otherwise flat 2D |
| `.jpg` / `.jpeg` / `.png` | Aspect ~2:1 → SBS ERP VR180; otherwise flat 2D |

## Requirements

| Device | Flavor | OS |
|--------|--------|----|
| PICO 4 | `pico` | PICO OS 5 (Android 10 / API 29) and up |
| PICO OS 6 (Space Pro) | `pico` | Same APK covers OS 5 and OS 6; storage permission picked by `SDK_INT` |
| Meta Quest 3 / 3S | `quest` | Android 12 (API 32)+, Khronos OpenXR Loader |

`arm64-v8a` only. Rendering is OpenGL ES only.

## Getting started

### Install

1. Download the APK for your headset from [Releases](https://github.com/yuquant/vr-player/releases)
   (`MemoVR-<version>-pico-release.apk` / `-quest-release.apk`).
2. Enable developer mode and USB debugging on the headset, then
   `adb install -r MemoVR-<version>-pico-release.apk`.

Controls are documented in the **[user guide](docs/user-guide.en.md)** (same text as the in-app About page).

### Build from source

JDK 17, Android SDK Platform 35, NDK 27.2.12479018, CMake 3.22.1:

```powershell
# Build and install to the connected headset (pico flavor by default)
powershell -ExecutionPolicy Bypass -File .\install.ps1

# Quest 3
$env:VR_FLAVOR = 'quest'; powershell -ExecutionPolicy Bypass -File .\install.ps1

# Build all four variants, verify signatures, stage into dist\
powershell -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Type Both
```

The toolchain table, SDK / NDK install commands and common build errors are in
**[docs/build.md](docs/build.md)** (Chinese).

## Documentation

| Document | Contents |
|----------|----------|
| [docs/architecture.md](docs/architecture.md) | Code layout, runtime layers, decode / stereo sync / fisheye rendering rules, 23 regressions not to reintroduce |
| [docs/build.md](docs/build.md) | Pinned toolchain, SDK install, build and install, version numbering |
| [docs/release.md](docs/release.md) | Version rules, release script, GitHub Release, CI, branching, PICO Vibe Lab submission |
| [docs/user-guide.md](docs/user-guide.md) / [.en.md](docs/user-guide.en.md) | Controls and supported formats |
| [docs/case-studies/quest3-osv-stripe-artifact.md](docs/case-studies/quest3-osv-stripe-artifact.md) | Case study: Quest 3 stripe/snow artifacts on OSV playback |
| [CHANGELOG.md](CHANGELOG.md) | Full version history |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Reporting issues, pull requests, files not to commit |

Most documents are written in Chinese; English translations of the user-facing parts are provided.

## License

[Apache License 2.0](LICENSE). Third-party components and upstream code are attributed in [NOTICE](NOTICE).
The `MemoVR` name, app icon and logo are **not** covered by the Apache-2.0 grant (see TRADEMARKS in NOTICE).

## Contact

- Author: memovr · memovr180@gmail.com
- Questions and bug reports: [GitHub Issues](https://github.com/yuquant/vr-player/issues)
