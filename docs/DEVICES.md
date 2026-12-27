# Compatible devices

Which phones and tablets run Arceus Native (Pokémon Legends: Arceus). Only our own test phone, a Galaxy S25+, was tested for 1.1. The rest of this page sums up what players reported, by graphics chip.

What matters most is the **graphics chip (GPU)**, more than the phone's brand. To find yours, look up your phone's processor: Snapdragon chips have an **Adreno** GPU, Samsung Exynos chips an **Xclipse** (or Mali on older ones), MediaTek Dimensity and Helio chips a **Mali** (some cheaper ones a PowerVR), Google Tensor G1–G4 a **Mali**, Tensor G5 a **PowerVR**.

**What every device needs:** Android 12 or newer, a 64-bit phone, Vulkan 1.0 or later, free space for the game's files plus about 1 GB for translated shaders, and your own copy of the game. 8 GB of RAM or more is best. On weaker phones, **Lower specs** turns on by itself.

## Tested

| Device | Chip | GPU | Notes |
|---|---|---|---|
| Samsung Galaxy S25+ | Snapdragon 8 Elite | Adreno 830 | Our test phone. A locked 30 fps |

## By graphics chip

| GPU | Status |
|---|---|
| **Adreno 7xx–8xx** (Snapdragon 8 Gen 1 and later) | Plays at a locked 30 (tested on Adreno 830). |
| **Older Adreno** | Should run, and Lower specs helps. Exploding polygons were reported on some phones (#59). |
| **Mali** | Untested by us. With Arm's own driver, characters and Pokémon were invisible in earlier versions (#4, #10, #13, #47, #58). If that still happens, the **PanVK** driver (☰ → System → Graphics driver, downloaded separately) draws them. |
| **Xclipse** | Untested by us. Earlier versions had shadow flicker (#20, #31). |
| **PowerVR** | Untested. |

For fixes by phone type, see the [troubleshooting guide](TROUBLESHOOTING.md).

## Your device isn't listed?

If it doesn't play, [open an issue](https://github.com/simipoB/Arceus-Native-Android/issues): give your phone's name, its chip and GPU and the app version, and make a debug report (☰ → System → **Make a debug report**: a ZIP in `Download/`). The logs are also in `Documents/NXNative/Logs/`: after a crash, `PokemonLegendsArceus-log-previous.txt` is the run that crashed.
