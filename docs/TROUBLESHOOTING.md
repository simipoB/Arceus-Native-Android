# Troubleshooting Arceus Native

What to do when Pokémon Legends: Arceus doesn't start, looks wrong or runs badly on your phone. Written for Arceus Native **1.1.15**.

Try this page before you [open an issue](https://github.com/simipoB/Arceus-Native-Android/issues). Work through **First steps** before anything else, then find your phone's graphics chip below.

## Which graphics chip does my phone have?

What matters most is the **GPU**, not the phone's brand. Look up your phone's processor:

| Processor | GPU | Section |
| --- | --- | --- |
| Qualcomm Snapdragon | Adreno | [Adreno](#adreno-snapdragon) |
| MediaTek Dimensity / Helio, Google Tensor G1–G4, Samsung Exynos 1380 / 1330 and older | Mali or Immortalis | [Mali](#mali-mediatek-dimensity--helio-google-tensor-g1g4-older-exynos) |
| Samsung Exynos 2200, 2400, 1480, 1580 and newer | Xclipse | [Xclipse](#xclipse-samsung-exynos) |
| Some MediaTek Dimensity (7060 and others), Google Tensor G5 | PowerVR | [PowerVR](#powervr-some-dimensity-google-tensor-g5) |

In the game, ☰ → Display → **Performance overlay** shows your GPU's name at the top of the screen.

## First steps (every phone)

1. **Restart the game:** ☰ → System → **Restart the game**. Settings marked "next start" only apply after this.
2. **Graphics on Auto:** ☰ → Performance → Graphics → **Auto**. Auto rates your phone and picks settings to match.
3. **Turn mods off:** ☰ → Mods. If the game crashes with mods on, they are turned off at the next start, but turn them off yourself while you look for a problem.
4. **Free memory:** close other apps, especially games and browsers. 8 GB of RAM or more is best.
5. **Battery saver off:** Android's battery saver slows the phone down. The app tells you when it is on at start.
6. **Keep the app up to date:** ☰ → About → Updates. It only installs the official build.
7. **Use the phone's own graphics driver first.** Change it only when a section below says so.

## Setup problems

| Problem | What to try |
| --- | --- |
| Setup says the version is wrong | The app runs version **1.1.1** of the game. Dump it with that update applied. |
| Not enough space | Setup needs room for a copy of the game. Free some space, or let setup move the files into the app when it offers to. |
| Setup is very slow | Normal on many phones: shaders are prepared once, before you play. Keep the phone plugged in with the setup screen open. Don't switch apps for long. |
| Setup stopped part-way | Open the app and run setup again. Your saves are kept. |
| "Unofficial build" | You installed an APK from somewhere else. Official releases come only from this repository's Releases page and are signed with `a5f49b44…`. |

## Performance settings

All under ☰ → Performance.

| Setting | When to change it |
| --- | --- |
| Graphics | Auto, High, Low, Adaptive. Start with **Auto**; try **Low** if the game is slow or hot. |
| Lower specs | **On** shortens the draw distance and lightens shadows. **Lowest** turns shadows off. Use these on older or mid-range phones. |
| Mode | **Performance** (handheld) is lighter and cooler. |
| 3D render scale | Lower it (35–100 %) for more speed. Text and menus stay sharp. |
| Frame rate | **30** is the steadiest. 60 and Dynamic need a fast phone. |
| No reflections | Leave it **On** (the default). Off shows purple shadows on some phones. |
| Style move effects | Leave it **Off** (the default). On, the full-screen animation leaves grey boxes on many phones. |
| Textures | **Half** uses less memory. Try it if the game closes on phones with 6–8 GB of RAM. |

Turn on ☰ → Display → **Performance overlay** to see the frame rate, temperature, GPU and free memory while you change settings.

## By phone type

### Adreno (Snapdragon)

Adreno is the best-supported GPU.

| Problem | What to try |
| --- | --- |
| Polygons stretch or explode across the screen (some Snapdragon phones, #59) | Try the **Turnip** driver (☰ → System → Graphics driver), and Lower specs **On**. |
| The game closes at start on an older Snapdragon | Try **Turnip**. Older Qualcomm drivers crash where Turnip does not. |
| Slow on Snapdragon 8 Gen 2 and older | These are limited by the CPU. Use Lower specs **On** and Frame rate **30**. |

### Mali (MediaTek Dimensity / Helio, Google Tensor G1–G4, older Exynos)

Arm's own Mali driver causes most Mali problems. The **PanVK** driver is the usual fix. Drivers are downloaded separately and installed from ☰ → System → Graphics driver, or from the setup screen's *Change the driver* link if the game won't start at all.

| Problem | What to try |
| --- | --- |
| Characters and Pokémon are invisible | A problem with Arm's own driver. Use **PanVK** (☰ → System → Graphics driver): it draws them. Newer Malis (G610 and later, Immortalis) work best with **faux123's PanVK**; older ones with **FristOneRR's PanVK**. |
| The game closes at the same spot every start | Since 1.1.11 the app skips the shader the driver crashes on. Update the app if you are on an older version. |
| Stutter while walking around | Your GPU has to convert the game's textures while you play. Use Textures **Half** and Lower specs **On**. |

### Xclipse (Samsung Exynos)

Use the phone's own driver: Turnip and PanVK don't run on Xclipse.

| Problem | What to try |
| --- | --- |
| Shadows flicker | Try Lower specs **On** or **Lowest** (no shadows). |
| Stutter while walking around | Your GPU converts the game's textures while you play. Use Textures **Half**. |

### PowerVR (some Dimensity, Google Tensor G5)

| Problem | What to try |
| --- | --- |
| The game closes or draws wrongly | Use the **phone's own driver**, not Turnip or PanVK. PowerVR is untested; a debug report helps someone helping you. |

## By symptom (any phone)

| Problem | What to try |
| --- | --- |
| The game closes at start | Restart once. Then turn mods off. Then try Graphics **Low** and Textures **Half**. Then see your GPU's section for a driver to try. |
| White or black screen | See your GPU's section: on Mali this is the phone's own driver, and PanVK fixes it. On Adreno, try Turnip. |
| Slow or stuttering | Graphics **Low**, Frame rate **30**, a lower 3D render scale. Close other apps. A hot phone slows down, so let it cool. |
| The phone gets hot | Frame rate **30**, Mode **Performance**, and Power → **Battery saver** where the game has it. Take the case off while playing. |
| Short hitches the first time you see something | Normal: the phone prepares new graphics once. They become rarer as you play. |
| Sound crackles | Close other apps. Turn off Android's battery saver. |
| Touch sticks feel off | ☰ → Controls → Touch controls → Sticks → **Floating** puts the stick wherever your thumb lands. |
| A controller isn't recognised | Connect it before starting the game. Hold **−** and **+** together for 1 second to open ☰ from the controller. |
| Lost progress | ☰ → Saves, or the setup screen's **Save data**: export your save as a `.zip` regularly. **Start over** always keeps the old save as a backup. |

## Game-specific problems

| Problem | What to try |
| --- | --- |
| Objects pop in at the left and right edges with Picture → Widescreen | A known side effect of the wider camera. Use 16:9 if it bothers you. |
| Tapping a menu item does nothing | Since 1.1.15 only a battle's moves take taps by default. ☰ → Controls → **Menu taps** → **A elsewhere** or **Every menu** brings taps back to the other menus. |

## Mods and cheats

- Mods must be made for **Pokémon Legends: Arceus 1.1.1**. A mod for another version can stop the game at its first screen or crash it.
- If the game crashes with mods on, they are turned off at the next start. Turn them back on one at a time to find the one that causes it.
- ☰ → Mods → **Order and notes** warns when two mods replace the same files. The one higher in the list wins.
- Cheats are added in ☰ → Cheats. A cheat for another game version can crash the game: remove it if problems start after adding one.

## The older engine

If the picture is wrong or the game crashes with the new renderer and nothing above helps, the older engine is still included. Add the line `DM_RENDERER=old` to `env.txt` in `Android/data/com.nxnative.pokemonlegendsarceus/files`, then restart the game. Remove the line to go back. The app also switches by itself on phones where the new renderer can't run.

## If nothing helps

☰ → System → **Make a debug report** saves your logs and your phone's GPU and driver details in one ZIP in `Download/` (`PokemonLegendsArceus-debug-report.zip`), and the app shows where it saved it. It contains no game files or saves. Give it to someone helping you, for example in a community thread about Arceus Native.

The logs are also in `Documents/NXNative/Logs/` (`PokemonLegendsArceus-log.txt`). After a crash, the `…-log-previous.txt` file is the run that crashed.

Never share your game files, keys or firmware.
