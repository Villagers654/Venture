<div align="center">

<img src="docs/media/logo.svg" width="72" alt="">

# Venture

**A Meta Quest emulator for PC VR.**

Play the Meta Quest games you own on your PC headset, at full PC speed and resolution.<br>
No virtual machine. Free and open source.

[**Download**](https://github.com/Villagers654/Venture/releases/latest) · [Website](https://venture-emu.org/) · [Report an issue](https://github.com/Villagers654/Venture/issues) · [Discord](https://discord.gg/Ey9hHszvwa)

<a href="https://ko-fi.com/Villagers654"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support on Ko-fi"></a>

<img src="docs/media/launcher.webp" width="760" alt="The Venture launcher: game library, a download in progress and Batman: Arkham Shadow ready to play">

</div>

## Why Venture

- **Fast.** Venture is by far the fastest way to play Quest games on PC, with steady frame times.
- **Compatible.** Runs all 25 games we tested; see the [compatibility wiki](https://github.com/Villagers654/Venture/wiki/Compatibility). The next best runs 7.
- **Straight to your hardware.** Every game runs as an ordinary PC process that renders on your GPU and talks to your headset through OpenXR.
- **Simple.** Sign in with Meta, install, press Play. Your games can show up in your Steam library too.

<img src="docs/media/perf.jpg" alt="Average fps in seven games: Venture is faster in every one">

<img src="docs/media/lows.jpg" alt="1% low fps in seven games: Venture is faster in every one">

<img src="docs/media/compat.jpg" alt="Venture runs all 25 games tested; the next best runs 7">

### Install and play

1. Download `Venture-windows64-setup.exe` from [Releases](https://github.com/Villagers654/Venture/releases/latest) and run it.
   On Linux, install the package for your distribution (`.deb`, `.rpm`, AUR `venture-bin`, AppImage or Flatpak), or extract the `.tar.gz` anywhere.
2. Start Venture and choose Sign in with Meta and use the account that owns your Quest games.
   Meta's sign-in opens in your browser. When it asks, let it open Venture; or copy the oculus:// address it shows and paste it into Venture.
3. Pick a game in your library and choose **Install**.
4. Start your headset's runtime, then choose **Play**.

### Games from somewhere else

The **Import** page adds games that aren't in your Meta library:

- **From a headset:** connect a Quest with developer mode on (USB, or Wi-Fi debugging) and choose **Scan headset**. Nothing on the headset is changed.
- **From this computer:** choose or drop an APK, a ZIP, or a folder with the APK and its data.

### Save backups

On an installed game's page, open **More options → Save backups**. Choose **Back up now** while the game is closed, or change **Automatic backups** from **Off** to **After every session**, **Daily** or **Weekly**. The schedule applies to the selected account and game. Venture checks it when the game exits normally. Daily and weekly backups run on the first such exit after 24 hours or seven days since the last automatic copy. The first eligible exit creates a copy immediately.

The folder icon opens your local backups. Venture keeps five automatic copies and all manual copies. Choose **Restore** beside a backup and confirm to restore its private and shared saves together. Venture keeps replaced saves under **Before restore**. Choose that entry to undo the restore. Pinned versions have separate saves and do not use this schedule.

### Play from Steam

Turn on **Add games to Steam** in Settings. Installed games appear in Steam and SteamVR the next time Steam starts.

### Mods

Everything about a game's mods is on its **Mods** tab in your library.

- **Modded expansion file (OBB)**, such as for RE4 VR Definitive Edition: choose **Replace…** next to the expansion file, or drop the file on the game's page. It is written over the game's own file, which is not kept; **Restore** downloads the store's file again from Meta.

Games modded with a mod loader (Scotland2 or QuestLoader, as QuestPatcher and ModsBeforeFriday set up on a Quest) work the same way here:

- **Patched APK**: drop the patched APK of the installed version onto the Venture window. It replaces the game's APK in place, so its expansion files, saves and settings stay. **Restore original APK** on the game's **Mods** tab puts the store APK back. For Scotland2, Venture downloads the loader (`libsl2.so`) from its release, as the patchers do; you can also drop `libsl2.so` on the game's page.
- **Mods (.qmod)**: drop `.qmod` files onto the window, or choose **Add mods** on the game's **Mods** tab. Mods it needs are downloaded from the links in its `mod.json`. Each mod can be turned off or removed there.
- **Files your mods take**, such as sabers or playlists: drop them on the game's page once the mod that takes them is installed. They are listed on the **Mods** tab.

At each launch Venture puts the enabled mods where their loader reads them (`/sdcard/ModData/<package>/Modloader/` for Scotland2, `/sdcard/Android/data/<package>/files/` for QuestLoader). Files a mod or the game changes there, such as its settings, stay yours.

### Mixed reality (passthrough)

Games that use Quest passthrough show your surroundings when your VR runtime or
headset can: through the runtime's own passthrough (`XR_FB_passthrough` or
`XR_HTC_passthrough`), its see-through blend mode, the headset's cameras through
SteamVR, or (for now) the Steam Link native passthrough companion. A color key
for streaming tools that key a color can be chosen instead. It is on by default;
**Settings → Runtime → Passthrough (mixed reality)** keeps every game in VR. See [Mixed Reality](https://github.com/Villagers654/Venture/wiki/Mixed-Reality) on the wiki for known setups.

### Something wrong?

If a game crashes, click **Report issue** on the banner that appears. Otherwise, use **Upload debug report** in Settings. Either way, Venture collects the launcher and game logs from your last launch into one debug report, uploads it as an unlisted paste that expires after 90 days, and gives you a link to copy. If the upload fails, attach the report file instead (**Show file**). The report starts with what happened in the last run and its likely cause; `venture-cli report [GAME] --upload` writes the same from a terminal.

[Open an issue](https://github.com/Villagers654/Venture/issues/new/choose) with the game, what happened, how to make it happen again and the debug report link. To watch a game's output live, turn on **Show runtime console** in Settings. For help or to chat, join the [Discord](https://discord.gg/Ey9hHszvwa).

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
| [Apache-2.0](LICENSES/Apache-2.0.txt) | [layoutlib](https://developer.android.com/studio), from the Android Open Source Project (Android Studio's layout renderer), with the [Android framework](https://source.android.com/) code it is built from |
| [BSD-3-Clause](LICENSES/BSD-3-Clause.txt) | [Skia](https://skia.org/), by Google and the Skia authors, inside layoutlib's native library (its other components' licenses ship beside it in `layoutlib/licenses`) |

Thank you to the Eden Emulator Project, whose Dynarmic fork Venture's JIT is built on; to merryhime and everyone who has worked on Dynarmic, which made a fast, accurate ARM JIT possible; and to the emulator projects it grew up with and borrows from, yuzu, Citra and Dolphin (Gekko); and to the Android Open Source Project, whose layoutlib draws Venture's Android 2D windows. Thank you also to AXRB for pioneering Quest emulation on PC VR.

Venture is not affiliated with Meta; see [DISCLAIMER.md](DISCLAIMER.md).

## Star history

<a href="https://www.star-history.com/?type=date&repos=Villagers654%2FVenture">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&theme=dark&legend=top-left" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&legend=top-left" />
   <img alt="Star History Chart" src="https://api.star-history.com/chart?repos=Villagers654/Venture&type=date&legend=top-left" />
 </picture>
</a>
