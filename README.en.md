# Dreama

**A VR cinema player that turns any 2D video into stereoscopic 3D in real time, on the headset.**

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
![Platform](https://img.shields.io/badge/platform-PICO%204%20%7C%20OpenXR-6f42c1)
![Status](https://img.shields.io/badge/status-alpha-orange)

[中文](README.md) · [Technical notes (Chinese)](docs/technical-notes.md) · [Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md)

Dreama runs on VR headsets (currently mainly the PICO 4). Local files, NAS shares, cloud drives, media servers, PC game streaming, and phone or iPad casting all go through a monocular depth model on the headset itself and come out as stereo video. The screen floats in passthrough or a virtual cinema. You can drag it, pull it closer or push it away, and danmaku (bullet comments) and subtitles are placed in 3D around it.

> **Alpha.** Features move fast and many recent ones are not yet verified on a headset (see the [changelog](CHANGELOG.md)). Most documentation is in Chinese for now; issues and pull requests in English are welcome.

## Features

**2D to 3D**
- [ZipDepth](https://github.com/fabiotosi92/ZipDepth) depth inference runs on the headset, aligned per frame and in lip sync. No PC is needed and no video leaves the device.
- Depth post-processing runs on the GPU: letterbox cropping, a compression curve, logo protection, subject-anchored auto-convergence and cubic warp sampling.
- Native side-by-side and top-bottom 3D sources play as real stereo.

**Sources**
- Local storage, **SMB** (Windows, Samba, NAS; SMB2/3), **WebDAV**, **Jellyfin** and **Emby**.
- **DLNA**: cast from phone video apps.
- **AirPlay** screen mirroring from iPad and iPhone.
- **PC streaming** based on Moonlight, with the macOS companion app *Dreama Host* (`host/`; built-in streaming engine, system audio, PIN-less pairing).
- **Dreama Host Streaming Preview** (`host/mac/`), Dreama's own Mac streaming server that does not need Sunshine or Moonlight. Once it is verified on the headset it will be folded into the companion app Dreama Host, replacing its built-in streaming engine, so there will be one Mac app. While it captures and encodes the screen, the Mac runs Depth Anything V2 Small on the Neural Engine and sends each frame's depth along with the video, so the headset skips its own inference and, by default, shows each frame together with its own depth (about 40 ms of extra delay; a low-latency setting skips the wait). PIN pairing, encrypted end to end, mouse and keyboard sent back to the Mac.
- **Plugins**: third-party sources run in a QuickJS sandbox (`plugins/`, `tools/plugin-kit/`, [docs/plugin-dev.md](docs/plugin-dev.md)). Plugins in their own repositories: [Bilibili](https://github.com/yexrob/dreama-plugin-bilibili).

**Cinema**
- Poster wall home, library, continue watching and federated search.
- A hand-held palette on the left controller for 3D strength, screen, danmaku, subtitles, audio tracks and quality.
- A draggable screen that always faces you, 0.5–40 m away and resizable, with a one-tap giant screen 30 m out, in a passthrough room or a virtual cinema.
- Stereoscopic danmaku (above, below, surround, across or inside the screen). Surround comments stay level where you look and fade where they cross subtitles.
- Subtitles in VR: embedded SRT, ASS, PGS, VobSub and more, plus external SRT, ASS and VTT.

**Formats**
- Containers: MP4, MKV, WebM, TS, M2TS (including Blu-ray streams), AVI, FLV, MPG and more.
- Video decodes on the headset's hardware.
- Audio uses hardware decoders plus bundled FFmpeg (TrueHD, DTS and DTS-HD MA, E-AC-3, AC-3, FLAC, Opus, and others), downmixed to stereo.
- Formats that cannot play (RMVB, WMV, VC-1, Blu-ray LPCM) are labelled in the library instead of failing on open.

## Supported devices

| Headset | Status |
|---|---|
| PICO 4 | Main development and test device |
| Other PICO headsets | Untested, expected to work |
| Quest 2 / Pro / 3 / 3S | Untested; the code has a platform layer, and reports are welcome |
| Other OpenXR Android headsets | Untested |

The app needs Android 6.0 (API 23) or later. The companion app *Dreama Host* (`host/`) needs macOS 14 or later; *Dreama Host Streaming Preview* (`host/mac/`) needs macOS 13 or later and works best on Apple silicon (the depth model runs on the Neural Engine).

## Building

There are no prebuilt releases yet.

### Headset app (`player/`)

You need JDK 17 and the Android SDK and NDK (the NDK version is pinned in `player/app/build.gradle`).

```bash
cd player
export JAVA_HOME=/path/to/jdk17 ANDROID_HOME=$HOME/Library/Android/sdk
./gradlew assembleNonRootDebug
adb install -r -g app/build/outputs/apk/nonRoot/debug/app-nonRoot-debug.apk

./gradlew :app:testNonRootDebugUnitTest   # JVM unit tests
make -C app/src/test/cpp clean test       # native renderer tests
```

- **TMDB (optional):** to build with a TMDB key, put `TMDB_READ_TOKEN=...` or `TMDB_API_KEY=...` in `player/local.properties`. That file is never committed. Without a key, users can enter their own in the app.
- **FFmpeg:** the audio-only static libraries are prebuilt in `player/app/src/main/jni/ffmpeg-audio/`. To rebuild them, run `build-ffmpeg.sh` in that folder; it verifies the source tarball's SHA-256.

### macOS companion (`host/`)

```bash
host/scripts/build.sh --arch arm64 --config Release
```

See [host/README.md](host/README.md).

### Dreama Host Streaming Preview (`host/mac/`)

```bash
cd host/mac
scripts/fetch-model.sh        # downloads and converts Depth Anything V2 Small (Small only, Apache-2.0)
swift build -c release
scripts/build-app.sh          # produces host/mac/build/Dreama Host Streaming Preview.app
swift test                    # unit and loopback end-to-end tests
```

On first run, allow Screen Recording, Accessibility (for mouse and keyboard) and Local Network. The first time the headset connects, enter the 6-digit PIN the Mac shows. See [host/mac/README.md](host/mac/README.md) and the [protocol spec](docs/specs/dreama-host-protocol.md).

## Project layout

```
player/   headset app (Android/OpenXR; Kotlin, Java, C)
host/     macOS companion app Dreama Host (Swift/SwiftUI)
  mac/    Dreama Host Streaming Preview, without Sunshine (capture, encode, depth model, encrypted transport); to be folded into Dreama Host
plugins/  source plugins (reference, Jellyfin)
tools/    plugin-kit developer tools
proto/    desktop prototype (Python)
docs/     product plan, module specs, plugin docs, technical notes
```

## Contributing, security and license

- Read [CONTRIBUTING.md](CONTRIBUTING.md) and the [Code of Conduct](CODE_OF_CONDUCT.md) before contributing.
- Report vulnerabilities privately as described in [SECURITY.md](SECURITY.md).
- Dreama is licensed under the [GNU GPL v3.0](LICENSE). Bundled third-party code keeps its own GPLv3-compatible license; the full list is in [docs/technical-notes.md](docs/technical-notes.md#引入的第三方代码).

## Acknowledgements

- [MoonlightXR](https://github.com/Gilleece/moonlight-android-xr), which Dreama is derived from.
- [Moonlight](https://github.com/moonlight-stream/moonlight-android) for the streaming client.
- [ZipDepth](https://github.com/fabiotosi92/ZipDepth) and [MiDaS](https://github.com/isl-org/MiDaS) for the depth models.
- [Sunshine](https://github.com/SunshineStream/Sunshine) for the streaming engine.
- [Depth Anything V2](https://github.com/DepthAnything/Depth-Anything-V2) (Small model, Apache-2.0) for the depth model Dreama Host Streaming Preview runs on the Mac. The weights are not distributed with the repository; a script downloads them.
- [UxPlay](https://github.com/FDH2/UxPlay) for AirPlay.
- [Media3](https://github.com/androidx/media), [FFmpeg](https://ffmpeg.org/), [smbj](https://github.com/hierynomus/smbj) and [QuickJS](https://bellard.org/quickjs/).
- [LINUX DO](https://linux.do/) community.

## Disclaimer

- This product uses the TMDB API but is not endorsed or certified by TMDB.
- Dreama is an independent project, not affiliated with PICO, Meta, Apple or Google. AirPlay, DLNA and other names belong to their owners.
- Dreama is only a player and ships no content. Play only what you have the right to watch.
