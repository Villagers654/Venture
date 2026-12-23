<div align="center">

<img src="docs/media/logo.svg" width="72" alt="">

# Venture

**The Meta Quest emulator**

**For PC, Steam Frame, Pico, Pimax, and more.**

Play the Meta Quest games you own on your PC or non-Meta headset, at full speed and resolution.<br>
No virtual machine. Free and open source.

[**Download**](https://github.com/Villagers654/Venture/releases/latest) · [Compatibility wiki](https://github.com/Villagers654/Venture/wiki/Compatibility) · [Website](https://venture-emu.org/) · [Report an issue](https://github.com/Villagers654/Venture/issues) · [Discord](https://discord.gg/Ey9hHszvwa)

<a href="https://ko-fi.com/Villagers654"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support on Ko-fi"></a>

<img src="docs/media/launcher.png" width="760" alt="The Venture launcher: game library, a download in progress and Batman: Arkham Shadow ready to play">

</div>

## Why Venture

- **Fast.** Venture had the highest average fps and 1% lows in all seven games we compared.
- **Compatible.** Over 150 Quest games are confirmed playable on PC.
- **Straight to your hardware.** Every game runs as an ordinary process that renders on your GPU and talks to your headset through OpenXR.
- **Simple.** Sign in with Meta, install, press Play. Your games can show up in your Steam library too.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/perf-dark.png">
  <source media="(prefers-color-scheme: light)" srcset="docs/media/perf-light.png">
  <img src="docs/media/perf-light.png" width="100%" alt="Average fps in seven games: Venture is faster in every one">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/media/lows-dark.png">
  <source media="(prefers-color-scheme: light)" srcset="docs/media/lows-light.png">
  <img src="docs/media/lows-light.png" width="100%" alt="1% low fps in seven games: Venture is faster in every one">
</picture>

### Install and play

1. Download `Venture-windows64-setup.exe` from [Releases](https://github.com/Villagers654/Venture/releases/latest) and run it.
   On Linux, install the package for your distribution (`.deb`, `.rpm`, AUR `venture-bin`, AppImage or Flatpak), or extract the `.tar.gz` anywhere.
2. Choose **Sign in with Meta** and use the account that owns your games. Let your browser open Venture, or paste the `oculus://` address into Venture.
3. Pick a game in your library and choose **Install**.
4. Start your headset's runtime, then choose **Play**.

### Mixed reality (passthrough)

Supported games show your surroundings by default. To stay in VR, turn off **Settings → Runtime → Passthrough (mixed reality)**. See [Mixed Reality](https://github.com/Villagers654/Venture/wiki/Mixed-Reality) for supported setups and streaming options.

### Something wrong?

After a crash, choose **Report issue**. Otherwise, use **Settings → Upload debug report**. Venture uploads the latest launcher and game logs to an unlisted paste that expires after 90 days. Anyone with the link can read it.

[Open an issue](https://github.com/Villagers654/Venture/issues/new/choose) with the game, steps to reproduce the problem and the report link. If the upload fails, choose **Show file** and attach the report. You can also ask for help on [Discord](https://discord.gg/Ey9hHszvwa).

**PICO shows “Verification failed: illegal signature” at launch.** [PICO documents this message](https://developer.picoxr.com/document/platform_service/user-entitlement-check/#2bec6e6b) for a build its store check rejects. Venture signs the adapted Android app with a key on your headset. Signing in to Meta again won't change that signature. If the game works in Venture on Windows, you can stream it with [PICO Connect and SteamVR](https://www.picoxr.com/global/software/pico-link?product=PICO+4+Ultra). For standalone play, use the publisher's PICO build if you have access to it. Back up local saves before uninstalling a game.

### Build (Windows)

```sh
python tools/bootstrap.py --jdk --angle      # pinned toolchain, JDK and ANGLE into .deps/
.deps/cmake/bin/cmake --preset windows-release
.deps/cmake/bin/cmake --build --preset windows-release
```

### Build (Linux)

```sh
python3 tools/bootstrap.py --jdk             # pinned CMake, Ninja and JDK into .deps/
.deps/cmake/bin/cmake --preset linux-release
.deps/cmake/bin/cmake --build --preset linux-release
```

## License

Venture is licensed under GPL-3.0-or-later: see [LICENSE](LICENSE).

It's built on other people's work, and we're grateful for it. Code from these projects is used under their own licenses, kept in [LICENSES/](LICENSES):

| License | Whose code |
|---|---|
| [GPL-3.0-or-later](LICENSE) | [Eden](https://eden-emu.dev/)'s fork of Dynarmic, by the Eden Emulator Project |
| [0BSD](LICENSES/0BSD.txt) | [Dynarmic](https://github.com/merryhime/dynarmic), by merryhime (MerryMage) and its contributors |
| [MIT](LICENSES/MIT.txt) | [musl](https://musl.libc.org/), by Rich Felker et al. |
| [LGPL-2.1](LICENSES/LGPL-2.1.txt) | [FFmpeg](https://ffmpeg.org/), by the FFmpeg developers |
| [BSD-2-Clause](LICENSES/dav1d.txt) | [dav1d](https://code.videolan.org/videolan/dav1d), by VideoLAN and the dav1d authors, built into FFmpeg for AV1 software decoding |
| [MIT](LICENSES/nv-codec-headers.txt) | [nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers), used by FFmpeg for NVIDIA hardware decoding |
| [MIT](LICENSES/libva.txt) | [libva](https://github.com/intel/libva) headers for Linux hardware decoding |
| [Apache-2.0](LICENSES/Apache-2.0.txt) | [layoutlib](https://developer.android.com/studio), from the Android Open Source Project (Android Studio's layout renderer), with the [Android framework](https://source.android.com/) code it is built from |
| [BSD-3-Clause](LICENSES/BSD-3-Clause.txt) | [Skia](https://skia.org/), by Google and the Skia authors, inside layoutlib's native library (its other components' licenses ship beside it in `layoutlib/licenses`) |

Thanks to the Eden and Dynarmic contributors, yuzu, Citra, Dolphin and the Android Open Source Project. Thanks also to AXRB for pioneering Quest emulation on PC VR.

Thank you to [SignPath.io](https://about.signpath.io/) and the [SignPath Foundation](https://signpath.org/) for providing free code signing for Venture’s Windows releases. [Code signing policy](https://venture-emu.org/code-signing/)

Venture is not affiliated with Meta; see [DISCLAIMER.md](DISCLAIMER.md).

## Star history

<a href="https://www.star-history.com/?type=date&repos=Villagers654%2FVenture">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&theme=dark&legend=top-left" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&legend=top-left" />
   <img alt="Star History Chart" src="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&legend=top-left" />
 </picture>
</a>
