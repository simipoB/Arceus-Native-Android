# Arceus Native

[![Latest release](https://img.shields.io/github/v/release/simipoB/Arceus-Native-Android?label=release)](https://github.com/simipoB/Arceus-Native-Android/releases/latest) [![Downloads](https://img.shields.io/github/downloads/simipoB/Arceus-Native-Android/total)](https://github.com/simipoB/Arceus-Native-Android/releases) [![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE) [![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/simipob)

**Pokémon Legends: Arceus (Switch, update 1.1.1) running natively on Android.** This is not emulation. The game's own ARM64 code runs on the phone, and its graphics are drawn by a native Vulkan renderer. Arceus Native is built on the [Galar Native](https://github.com/simipoB/Galar-Native-Android) engine.

> [!CAUTION]
> **Only Snapdragon (Adreno) and Exynos phones with an Xclipse GPU (2200, 1480 and newer) are supported.** Mali and PowerVR phones are not, and that includes older Exynos chips with a Mali GPU, MediaTek and Google Tensor. 1.2.0's engine was only played on a Snapdragon phone. If 1.1.16 runs well on your unsupported phone, stay on it: Android does not let you go back to an older version without uninstalling the app, which also removes its data. Export your save first if you try 1.2.0 anyway.

> [!NOTE]
> **Version 1.2.6** is current: [download it](https://github.com/simipoB/Arceus-Native-Android/releases/latest). 1.1.16 was announced as the last release; 1.2.0 was an extra one on top of it, with a lot of work on speed, heat and crashes, and 1.2.1 adds a fix for online rooms and a new settings menu. 1.2.2 adds the **BUG CAPTURE** button. 1.2.3 removes coloured patches from shaded ground and rocks, and keeps the performance overlay clear of rounded screen corners. 1.2.4 keeps the game running when the phone's audio gets stuck and tries graphics that crashed the driver again in a simpler form before leaving them out. 1.2.5 puts effects such as Flame Wheel, mist and glow back in the right place with Resolution set to 720p or 1440p. 1.2.6 brings over the fixes made for Paldea Native since then (picture faults, 60 fps, memory, Exynos, Mali and PowerVR) and makes playing with friends simpler: **Play together** in ☰ → Online. **It is the final version: no more updates are planned.**

> [!IMPORTANT]
> **No game files, code, shaders or keys are included.** You need your own copy of the game.

> [!WARNING]
> **AI disclaimer.** Much of Arceus Native's code, including the engine, the graphics fixes and the reverse engineering of the game, was written with the help of AI coding tools. It is tested on real phones before each release, but it is an unofficial fan project and may have bugs that hurt performance, cause graphics glitches or crash the game. Back up your saves, and report problems with a log ([Reporting a problem](#reporting-a-problem)).

**Contents:** [Get started](#get-started) · [What's new in 1.2](#whats-new-in-12) · [Playing](#playing) · [Settings](#settings-) · [Mods and cheats](#mods-and-cheats) · [Compatibility](#compatibility) · [Known problems](#known-problems) · [Reporting a problem](#reporting-a-problem) · [Support the project](#support-the-project) · [Building](#building) · [License](#license)

## Get started

**You need:**

- Android 12 or later, a 64-bit (arm64) phone, and Vulkan 1.0 or later.
- Free space for the game's files plus about 1 GB for translated shaders.
- 8 GB of RAM or more is best. On weaker phones, **Lower specs** turns on automatically.

**Steps:**

1. Install the newest `ArceusNative-v<version>.apk` (for example `ArceusNative-v1.2.1.apk`) from [Releases](https://github.com/simipoB/Arceus-Native-Android/releases/latest).
2. Set up the game in one of two ways:
   - **From your own dump:** tap **Choose game files** and pick the base game and the 1.1.1 update (`.nsp` or `.xci`). Then tap **Choose keys** and pick the `prod.keys` from your own Switch (add `title.keys` if your dump needs it). Your keys stay in the app's private storage and are never uploaded.
   - **From a Switch 2 console's dump in one `.nup` file:** tap **Choose game files** and pick that file alone. It needs no keys.
   - **From the older Arceus app:** if the earlier Arceus port is installed, tap **Set up from the installed app**. You don't need a dump or keys, and its save comes along.
3. Tap **Set up the game**. When it finishes, the game starts.

**Updating:** install the new APK over the old one. Your setup and saves are kept. The app can also update itself: ☰ → System → About → Updates finds new full releases here and installs them after you confirm. To turn the check off, use **Look for updates when the app starts**.

**Official builds** are signed with this key:
`SHA-256: a5f49b44b6181758d82504f3beb0851c92093f454c792b49688728130673a070`
Any other build shows "Unofficial build". The in-app updater only installs builds signed with this key.

## What's new in 1.2

- **Choose how the game runs** in ☰ → Performance: **Auto** (the app picks for your phone; the default), **Graphics** (full picture, 30 fps), **Performance** (60 fps, the 3D a little softer) or **Battery saver** (30 fps, cooler). Performance is offered on fast chips only.
- **Test this phone** (☰ → Performance): runs each mode for a moment where you stand, measures frame rate, late frames, power and heat, and says which one your phone holds. It takes about a minute and a half.
- **Play for…**: choose 1 to 4 hours, and the game saves power only when the battery would not last that long.
- **Cooler and steadier:** less work for the processor and the graphics chip, 30 fps while nobody plays, and several causes of late frames fixed.
- **Less stutter:** the game's graphics pipelines are prepared ahead instead of when something first comes into view.
- **Sharper below 100 %:** full-screen effects now read exactly the pixel they draw, so a lower 3D render scale loses less detail. FSR 1 works in the new renderer too.
- **Look around by touch:** drag anywhere on the picture, and the view turns with your finger, exactly as far as it moves, both walking and aiming. The older **Drag** and **Stick** ways are still in ☰ → Controls → **Touch camera**.
- **30 and 60 fps** can be switched while you play. On the fastest Snapdragon phones, Auto is 60.
- **Save backups while you play:** a copy every 20 minutes once the game has saved, on top of the one made at each start.
- **New control settings:** invert camera, vibration strength, aiming and gyro sensitivity. The touch stick follows the finger properly on 1440p screens.
- **Exynos (Xclipse):** a fix for a graphics hang. We have no such phone, so it is untested.
- **60 fps comes back** (1.2.6) about a second after a hitch or a loading screen, and the automatic resolution goes back up after a heavy scene or a warm phone.
- **Play together** (1.2.6, ☰ → Online): one tap makes a room, and friends join with its code. You see who is there, write short messages, and keep your place when the connection drops for a moment.

Each version's full notes are on the [releases page](https://github.com/simipoB/Arceus-Native-Android/releases).

## What's new in 1.1

- **New native Vulkan renderer**, on by default. It's faster and smoother on most phones. The older engine is still included for troubleshooting (see [Known problems](#known-problems)).
- **Locked 30 fps** on our test phone, with smoother frame pacing and less heat. Automatic resolution and a heat guard keep it steady.
- **Faster starts:** shaders are kept on disk after they are first built, so later starts are faster and have less stutter.
- **Graphics settings picked for your phone,** and the game's threads placed on your phone's own CPU cores.
- **Touch in menus:** in the Satchel and other menus, tap an item to pick it, and tap a choice in pop-ups. Since 1.1.15, ☰ → Controls → **Menu taps** sets which menus take taps; by default only a battle's moves do.
- **Fixed** streaks on rock edges, plus fixes to textures, shadows and memory.
- **Better support for Mali, Xclipse and PowerVR GPUs.** If the GPU stops responding, the crash message now says so and offers to send a report.
- Frame generation is off in this release.

Each version's full notes are on the [releases page](https://github.com/simipoB/Arceus-Native-Android/releases).

## Playing

Arceus is played by touch the way the game invites, on top of the usual on-screen controls: both sticks, A B X Y, L / R and ZL / ZR, the D-pad, **−**, **+** and **☰** (the settings menu). ☰ → Controls → **Right stick on screen** and **ZL / ZR buttons** hide those if you don't need them.

- **In the world:** tap to interact (A) and swipe up to throw. **ZL** aims and **ZR** throws, as on the console. Push the stick past its ring to dash. Swipe **+** left or right to change your ride Pokémon.
- **In menus:** in a battle, tap a move to pick it. Other menus take no taps by default: use the buttons. ☰ → Controls → **Menu taps** changes this: **Moves only** (the default), **A elsewhere** (a tap on any other menu presses A) or **Every menu** (a tap picks what is under your finger in any menu; it can pick the wrong item). In a menu that takes taps, the game's own **B Back** prompt is the back button. With **Every menu**, a drag also pans the map and a pinch zooms it.
- **Controllers:** connecting one hides the touch controls. Hold **−** and **+** together for 1 second to open ☰, or hold **−** for 3 seconds to remap buttons.
- **Touch controls** are frosted grey so they sit on top of the picture, and they fade when you don't touch them. You can move and resize them, or turn on L3 / R3, in ☰ → Controls.

## Settings (☰)

Settings marked "next start" are applied the next time the game starts. ☰ → Game → **Restart the game** does that for you. With a controller, move with the D-pad or the stick, press A to choose, L and R to change page and B to go back.

| Page | Setting | Choices |
| --- | --- | --- |
| Game | | Back to the game, screenshot, save backups, button remapping, performance overlay, the game clock, photo mode, Hide the HUD, Restart, Quit |
| Performance | How the game runs | Auto, Graphics, Performance, Battery saver, or Custom (your own mix of the settings below); **Test this phone** measures them |
| | Frame rate | Auto (60 on the fastest Snapdragon phones, else 30), 30, 60, Dynamic (60 where the phone can, 30 where it can't; the game speed stays right) |
| | 3D render scale | Auto, or 35–100 %. Text and menus stay sharp |
| | Resolution | 720p, 1080p, 1440p (next start) |
| | Shadows | Auto, Normal, Low (softer shadow edges, lighter on the GPU; next start) |
| | Draw distance | 50–200 % (next start) |
| | Lower specs | Auto, Off, On (shorter draw distance, lighter shadows), Lowest (no shadows) |
| | No reflections | On (default): smooth ground lighting, no purple shadows. Off: the ground's full lighting detail |
| | Style move effects | Off (default; the full-screen animation left grey boxes on many phones), On |
| Performance → Advanced | Graphics | Auto, High, Low, Adaptive |
| | Mode | Auto, Quality (docked), Performance (handheld) |
| | Textures | Auto, Full, Half |
| |  | Texture format, calibration, frame captures and tests for bug reports |
| Display | Picture | 16:9, Fill, 20:9, Widescreen (the camera made as wide as your screen; the HUD stays 16:9 in the middle) |
| | Colour | Natural, Vibrant, Cinematic |
| | Upscaling | Auto, Sharp, SGSR, FSR 1, Smooth |
| | Edge smoothing | Off, Light, Strong |
| | Steady picture | Off, On (spots that flicker every frame are held steady) |
| Controls | | Button layout, remapping, rumble, stick and camera sensitivity, touch camera (look, drag or stick), invert camera, gyro aiming, aiming sensitivity, vibration strength, touch gestures, menu taps, edge-run, ride button, fixed or floating sticks, L3 / R3, vibrate on press, touch control size, opacity and position |
| Mods, Cheats, Saves | | See [Mods and cheats](#mods-and-cheats); save export / import |
| Online | Local play | Off, On, a friend's VPN address, and **Play together**: rooms for players anywhere (see [Local play](#local-play)) |
| System | | Language, pause or keep playing in the background, graphics driver, debug report, About (version, official / unofficial build, Updates) |

**Auto** rates your phone's CPU, GPU and memory and picks settings to match. While you play, it keeps the frame rate steady and the phone cool. The menu shows what Auto picked. Your own choices always take priority.

**Graphics driver** (☰ → System → Graphics driver): the phone's own driver is the default and the safest choice. A driver package is optional, for speed or for a drawing problem on your phone:

- **Adreno 6xx–8xx:** Mesa **Turnip** (often faster), or a newer Qualcomm driver package.
- **Xclipse** (Exynos 2200 and newer): Mesa **RADV for Xclipse** (experimental), or a newer Samsung driver package.

Choose the package's `.zip` in that menu; the app ships and downloads none. A package made for another GPU is refused. If a package does not load, fails the driver check, or closes the game twice while it starts, the app goes back to the phone's own driver by itself and the menu says why. Choosing the package again tries it again.

**Languages:** English, Español, Português, Français, 日本語, 한국어 (Korean), 简体中文 (Simplified Chinese), 繁體中文 (Traditional Chinese). Auto follows the phone.

## Local play

Link trades work as on a Switch, with:

- **Phones on the same Wi-Fi:** turn on ☰ → Online → **Local play** on each phone, then use the game's own local play menus. The phones find each other by themselves.
- **Friends anywhere, over a VPN (free, no server):** install a VPN app such as [Tailscale](https://tailscale.com) on each phone and sign in to the same network (the free plan is enough). In ☰ → Online → **Play with friends over a VPN**, enter your friend's address as the VPN app shows it (like `100.101.102.103`); they enter yours. Then play as on the same Wi-Fi.
- **Players anywhere, online (free):** in ☰ → Online → **Play together**, tap **Make a room** and send your friends the invitation; they enter its code under **Join with a code**. In the room, trade at the village's trading post as usual, with someone nearby: the others in the room are the players nearby. It uses the project's free room server unless you set your own; **Find rooms** lists the open rooms for this game. Works on mobile data too. Anyone can host the server for free on Cloudflare in about 5 minutes ([how](dm/server/cloudflare/README.md)), or on a PC ([dm/server](dm/server/README.md)).

Good to know:

- Everyone needs the same game version, and best the same app version (versions from 12-17 on use a new local play protocol and don't see older ones).
- Mods and cheats stay on in local play if you have them on: it's up to you. Play with the same mods as the others (or none): different game data can desync or crash a link battle, trade or raid.
- Local play uses Wi-Fi or the VPN, never mobile data on its own. Online play works on any connection.
- Anyone on the same Wi-Fi or VPN network can see your game's room, as a Switch nearby could; the game's own link codes and passwords decide who joins. A listed online room can be joined by anyone using the same server: give it a password, or make it **Code only**, to keep it to your friends. Play with people you know: their game sends data that yours reads.
- Nintendo's online services (online trades and battles, ranked play, Mystery Gift over the internet) are not available.
- How it works: [docs/LOCAL_PLAY.md](docs/LOCAL_PLAY.md).

## Mods and cheats

- **Mods:** import a mod `.zip` (`romfs/` file replacements, `exefs/*.pchtxt` patches for 1.1.1) and turn mods on or off in ☰ → Mods. **Order and notes** sets the load order (higher wins) and warns when two mods replace the same files. If the game crashes with mods on, they are turned off at the next start. The **No reflections** fix is built in, so you don't need a mod for it.
- **Cheats:** add them by hand or import a cheat `.txt` in ☰ → Cheats.

## Compatibility

1.2's engine was played on a Galaxy S26+ (Snapdragon) in the developer's own build, 1.1 on a Galaxy S25+. Nothing else was tested by us.

| GPU | Status |
| --- | --- |
| **Adreno 7xx–8xx** (Snapdragon 8 Gen 1 and later) | Plays at a locked 30 (tested on Adreno 830). |
| **Older Adreno** | Should run, and Lower specs helps. Exploding polygons were reported on some phones (#59). |
| **Mali, Immortalis, PowerVR** | Not supported. |
| **Xclipse** | Untested by us. Earlier versions had shadow flicker (#20, #31). |

## Known problems

- Nintendo's online services are not available.
- Frame generation is off in this release.
- Widescreen: objects can pop in at the left and right edges.
- Exploding polygons on some Snapdragon phones (#59).
- Occasional short hitches during play.
- If the new renderer misbehaves on your phone, the older engine is still included: add the line `DM_RENDERER=old` to `env.txt` in the app's `Android/data/…/files` folder, then restart the game. Please also report the problem.

## Reporting a problem

The project is finished, so new reports are no longer worked on. The steps below still help you find out what is wrong on your phone.

Something not working? Start with the [troubleshooting guide](docs/TROUBLESHOOTING.md): fixes by phone type (the Mali and PowerVR parts are for 1.1.16 and are no longer kept up).

**Best way:** when the problem shows, tap the red **BUG CAPTURE** button at the top right of the game (or ☰ → System → **Record a bug**) and keep playing for ten seconds. You can hide the button in ☰ → System. The app writes down the frame times, its log, three pictures and one whole frame, makes a debug report with them in `Download/`, and opens a GitHub issue with your phone, GPU and version filled in. Attach the ZIP there: GitHub cannot add it by itself. No game files or saves are included.

If you cannot do that, open an issue by hand. Give your phone model, GPU, Android version, the graphics driver you use, and the log:

- `Documents/NXNative/Logs/PokemonLegendsArceus-log.txt`
- After a crash, attach `…-log-previous.txt` (the run before). If the Documents folder can't be written, logs go to `Download/`.
- **Easiest:** ☰ → System → **Make a debug report** puts the logs and your phone's GPU and driver details into one ZIP in `Download/` (`PokemonLegendsArceus-debug-report.zip`) and shows where it saved it. No game files or saves are included.
- For a picture problem, ☰ → Performance → Advanced → **Capture a frame** saves the next frame as pictures and notes in `Download/` (a ZIP ending in `frame-capture.zip`). For a slow scene, **Record the frame's passes** saves a file ending in `framegraph.txt` there. Share either one with the debug report.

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
- **[ZeroFG](https://github.com/ZeroFGLabs/ZeroFG)** (Apache-2.0): built in, but frame generation is off in this release. **AMD FidelityFX Super Resolution 1** (MIT): the FSR 1 upscaler.
- **[Peanuts Native](https://github.com/igawa6/peanuts-native)** (MIT): the GPU clock floor, the game notification, and ideas such as Play for and splitting a frame into parts.
- **[Snapdragon Game Super Resolution](https://github.com/SnapdragonStudios/snapdragon-gsr)** (Qualcomm, BSD-3-Clause): the SGSR upscaler.
- **[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)**, **yuzu**: references.
- **SPIRV-Cross**, **CPython**, **capstone**, **LZ4**, **libvpx**, **stb_vorbis**, **Vulkan Headers**, **DejaVu Sans**, **native_app_glue**.

Pokémon and Pokémon Legends: Arceus are trademarks of Nintendo, Creatures Inc. and GAME FREAK inc. This project is not affiliated with or endorsed by them.
