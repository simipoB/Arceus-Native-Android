# Arceus Native

[![Latest release](https://img.shields.io/github/v/release/simipoB/Arceus-Native-Android?label=release)](https://github.com/simipoB/Arceus-Native-Android/releases/latest) [![Downloads](https://img.shields.io/github/downloads/simipoB/Arceus-Native-Android/total)](https://github.com/simipoB/Arceus-Native-Android/releases) [![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE) [![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/simipob)

**Pokémon Legends: Arceus (Switch, update 1.1.1) running natively on Android.** This is not emulation. The game's own ARM64 code runs on the phone, and its graphics are drawn by a native Vulkan renderer. Arceus Native is built on the [Galar Native](https://github.com/simipoB/Galar-Native-Android) engine.

> [!NOTE]
> **Version 1.1** is current: [download it](https://github.com/simipoB/Arceus-Native-Android/releases/latest). It adds a new native Vulkan renderer that holds a locked 30 fps on a Galaxy S25+ (Snapdragon 8 Elite, Adreno 830). Other phones may behave differently: see [Compatibility](#compatibility).

> [!IMPORTANT]
> **No game files, code, shaders or keys are included.** You need your own copy of the game.

> [!WARNING]
> **AI disclaimer.** Much of Arceus Native's code, including the engine, the graphics fixes and the reverse engineering of the game, was written with the help of AI coding tools. It is tested on real phones before each release, but it is an unofficial fan project and may have bugs that hurt performance, cause graphics glitches or crash the game. Back up your saves, and report problems with a log ([Reporting a problem](#reporting-a-problem)).

**Contents:** [Get started](#get-started) · [What's new in 1.1](#whats-new-in-11) · [Playing](#playing) · [Settings](#settings-) · [Mods and cheats](#mods-and-cheats) · [Compatibility](#compatibility) · [Known problems](#known-problems) · [Reporting a problem](#reporting-a-problem) · [Support the project](#support-the-project) · [Building](#building) · [License](#license)

## Get started

**You need:**

- Android 12 or later, a 64-bit (arm64) phone, and Vulkan 1.0 or later.
- Free space for the game's files plus about 1 GB for translated shaders.
- 8 GB of RAM or more is best. On weaker phones, **Lower specs** turns on automatically.

**Steps:**

1. Install `ArceusNative-v1.1.apk` from [Releases](https://github.com/simipoB/Arceus-Native-Android/releases/latest).
2. Set up the game in one of two ways:
   - **From your own dump:** tap **Choose game files** and pick the base game and the 1.1.1 update (`.nsp` or `.xci`). Then tap **Choose keys** and pick the `prod.keys` from your own Switch (add `title.keys` if your dump needs it). Your keys stay in the app's private storage and are never uploaded.
   - **From the older Arceus app:** if the earlier Arceus port is installed, tap **Set up from the installed app**. You don't need a dump or keys, and its save comes along.
3. Tap **Set up the game**. When it finishes, the game starts.

**Updating:** install the new APK over the old one. Your setup and saves are kept. The app can also update itself: ☰ → About → Updates finds new full releases here and installs them after you confirm. To turn the check off, use **Look for updates when the app starts**.

**Official builds** are signed with this key:
`SHA-256: a5f49b44b6181758d82504f3beb0851c92093f454c792b49688728130673a070`
Any other build shows "Unofficial build". The in-app updater only installs builds signed with this key.

## What's new in 1.1

- **New native Vulkan renderer**, on by default. It's faster and smoother on most phones. The older engine is still included for troubleshooting (see [Known problems](#known-problems)).
- **Locked 30 fps** on our test phone, with smoother frame pacing and less heat. Automatic resolution and a heat guard keep it steady.
- **Faster starts:** shaders are kept on disk after they are first built, so later starts are faster and have less stutter.
- **Graphics settings picked for your phone,** and the game's threads placed on your phone's own CPU cores.
- **Touch in menus:** in the Satchel and other menus, tap an item to pick it, and tap a choice in pop-ups.
- **Fixed** streaks on rock edges, plus fixes to textures, shadows and memory.
- **Better support for Mali, Xclipse and PowerVR GPUs.** If the GPU stops responding, the crash message now says so and offers to send a report.
- Frame generation is off in this release.

Each version's full notes are on the [releases page](https://github.com/simipoB/Arceus-Native-Android/releases).

## Playing

Arceus is played by touch the way the game invites. Only the movement stick, **−**, **+** and **☰** (the settings menu) are on screen. Everything else happens on the game itself.

- **In the world:** tap to interact (A) and swipe up to throw. The **Poké Ball button** aims and throws, and the **lock-on button** sits above it. Push the stick past its ring to dash. Swipe **+** left or right to change your ride Pokémon.
- **In menus:** tap items directly. The game's own **B Back** prompt is the back button. On the map, drag to pan and pinch to zoom.
- **Controllers:** connecting one hides the touch controls. Hold **−** and **+** together for 1 second to open ☰, or hold **−** for 3 seconds to remap buttons.
- **Touch controls** are frosted grey so they sit on top of the picture, and they fade when you don't touch them. You can move and resize them, or turn on L3 / R3, in ☰ → Controls.

## Settings (☰)

Settings marked "next start" are applied the next time the game starts. ☰ → System → **Restart the game** does that for you.

| Page | Setting | Choices |
| --- | --- | --- |
| Display | Picture | 16:9, Fill, 20:9, Widescreen (the camera made as wide as your screen; the HUD stays 16:9 in the middle) |
| | Upscaling | Auto, Sharp, SGSR, FSR 1, Smooth |
| | Colour | Natural, Vibrant, Cinematic |
| | Performance overlay | Off, On (fps, temperature, GPU, memory, battery) |
| Performance | Graphics | Auto, High, Low, Adaptive |
| | Mode | Auto, Quality (docked), Performance (handheld) |
| | Resolution | 720p, 1080p, 1440p (next start) |
| | 3D render scale | Auto, or 35–100 %. Text and menus stay sharp |
| | Frame rate | Auto (30), 30, 60, Dynamic (60 where the phone can, 30 where it can't; the game speed stays right) |
| | No reflections | On (default): smooth ground lighting, no purple shadows. Off: the ground's full lighting detail |
| | Lower specs | Auto, Off, On (shorter draw distance, lighter shadows), Lowest (no shadows) |
| | Draw distance | 50–200 % (next start) |
| | Style move effects | Off (default; the full-screen animation left grey boxes on many phones), On |
| | Textures | Auto, Full, Half |
| Controls | | Button layout, remapping, rumble, stick and camera sensitivity, touch camera (drag or stick), gyro aiming, touch gestures, edge-run, ride button, fixed or floating sticks, L3 / R3, vibrate on press, touch control size, opacity and position |
| Mods, Cheats, Saves | | See [Mods and cheats](#mods-and-cheats); save export / import |
| System | | Graphics driver, language, pause or keep playing in the background, Quit, Restart |
| About | | Version, official / unofficial build, Updates |

**Auto** rates your phone's CPU, GPU and memory and picks settings to match. While you play, it keeps the frame rate steady and the phone cool. The menu shows what Auto picked. Your own choices always take priority.

**Graphics driver:** use the phone's own driver, Mesa **Turnip** (Adreno) or **PanVK** (Mali), or install any driver package (`.zip`). Drivers are downloaded separately.

**Languages:** English, Español, Português, Français, 日本語 (Auto follows the phone).

## Mods and cheats

- **Mods:** import a mod `.zip` (`romfs/` file replacements, `exefs/*.pchtxt` patches for 1.1.1) and turn mods on or off in ☰ → Mods. **Order and notes** sets the load order (higher wins) and warns when two mods replace the same files. If the game crashes with mods on, they are turned off at the next start. The **No reflections** fix is built in, so you don't need a mod for it.
- **Cheats:** add them by hand or import a cheat `.txt` in ☰ → Cheats.

## Compatibility

Only the Galaxy S25+ was tested for 1.1. Reports from other phones help a lot.

| GPU | Status |
| --- | --- |
| **Adreno 7xx–8xx** (Snapdragon 8 Gen 1 and later) | Plays at a locked 30 (tested on Adreno 830). |
| **Older Adreno** | Should run, and Lower specs helps. Exploding polygons were reported on some phones (#59). |
| **Mali** | Untested by us. With Arm's own driver, characters and Pokémon were invisible in earlier versions (#4, #10, #13, #47, #58). If that still happens, the **PanVK** driver (downloaded separately) draws them. |
| **Xclipse** | Untested by us. Earlier versions had shadow flicker (#20, #31). |
| **PowerVR** | Untested. Textures are decoded fully (#32). Awaiting reports. |

## Known problems

- Nintendo's online services are not available.
- Frame generation is off in this release.
- Mali with Arm's own driver: characters and Pokémon may be invisible (use PanVK).
- Widescreen: objects can pop in at the left and right edges.
- Exploding polygons on some Snapdragon phones (#59).
- Occasional short hitches during play.
- If the new renderer misbehaves on your phone, the older engine is still included: add the line `DM_RENDERER=old` to `env.txt` in the app's `Android/data/…/files` folder, then restart the game. Please also report the problem.

## Reporting a problem

[Open an issue](https://github.com/simipoB/Arceus-Native-Android/issues) with your phone model, GPU, Android version, the graphics driver you use, and the log:

- `Documents/NXNative/Logs/PokemonLegendsArceus-log.txt`
- After a crash, attach `…-log-previous.txt` (the run before). If the Documents folder can't be written, logs go to `Download/`.
- **Easiest:** ☰ → System → **Make a debug report** puts the logs and your phone's GPU and driver details into one ZIP in `Download/` and opens a GitHub issue with them filled in. No game files or saves are included.
- For a slow scene, ☰ → System → **Bug reports** records a frame you can attach.

See [CONTRIBUTING.md](CONTRIBUTING.md) for more.

## Support the project

Arceus Native is free, and it will stay free. If you enjoy it and want to say thanks, you can buy me a coffee:

<a href="https://buymeacoffee.com/simipob"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me a Coffee" height="45"></a>

It's never required, and every version stays free either way. A bug report with a log helps just as much: see [Reporting a problem](#reporting-a-problem).

## Building

```sh
GAME=01001F5010DFA000 bash scripts/build_apk_pc.sh    # → ArceusNative.apk
```

Runs on Linux, or on Windows through WSL. The script fetches the tools it needs. See [docs/BUILDING.md](docs/BUILDING.md). Your own builds show "Unofficial build".

## License

Arceus Native is free software under the **GNU General Public License, version 3 or later** ([LICENSE](LICENSE), [NOTICE](NOTICE)). You may use, share and change it. Anything you distribute that is based on it must use the same license and come with its source. The code that came from d2r-mobile / nxnative, and the engine's code from before the switch to the GPL, also remain under their original [MIT notice](LICENSE-MIT). Lossless Scaling is not included: its frame generation option uses the `Lossless.dll` from your own copy.

## Credits

- **[Galar Native](https://github.com/simipoB/Galar-Native-Android)**: the engine and app this is built on.
- **[d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile)** and **nxnative** (MIT): the engine Galar Native is built on.
- **Ryujinx** (MIT): shader translator. **[LibHac](https://github.com/Thealexbarney/LibHac)**: NSP / XCI reading.
- **Eden** (GPL-3.0): the Lossless Scaling frame-generation chain. **dxbc-spirv** (MIT): converting the imported shaders.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)** (BSD-2-Clause) and **Mesa Turnip / PanVK**: custom drivers.
- **[Snapdragon Game Super Resolution](https://github.com/SnapdragonStudios/snapdragon-gsr)** (Qualcomm, BSD-3-Clause): the SGSR upscaler.
- **[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)**, **yuzu**: references.
- **SPIRV-Cross**, **CPython**, **capstone**, **LZ4**, **libvpx**, **stb_vorbis**, **Vulkan Headers**, **DejaVu Sans**, **native_app_glue**.

Pokémon and Pokémon Legends: Arceus are trademarks of Nintendo, Creatures Inc. and GAME FREAK inc. This project is not affiliated with or endorsed by them.
