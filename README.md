<p align="center">
  <img src="sce_sys/icon0.png" alt="Astral Chain PS5 home-screen icon" width="192">
</p>

# Astral Chain PS5 Port

Play **Astral Chain** on a homebrew-enabled PS5, from your own copy of the game.
The port runs the game as native recompiled code with a PS5 Vulkan renderer,
DualSense controls, stereo audio and its own illustrated launcher.

**PS5 port by [KongaTime](https://github.com/KongaTime).**

<p align="center">
  <img src="docs/images/launcher.png" alt="The Astral Chain Recomp launcher with Play, Settings and Exit" width="720">
</p>

## Features

- **Native PS5 rendering** through Mesa/RADV and PS5 Vulkan.
- **60 FPS default profile.** A tested gameplay sample averaged 59.9 FPS at 720p.
- **Resolution settings:** 720p, 1080p, **1440p** and **4K**, saved between launches.
- **DualSense controls** with PlayStation button prompts.
- **Stereo audio** through the PS5's AudioOut service.
- **Title menu** with **Play**, **Settings** and **Exit** in the Astral Chain style.
- **Prepare Game** before setup, with a small progress bar and game-file verification.
  Extracted-data import and original-archive reading/verification have been
  tested on the console.
- **Shader caching** to reuse prepared shaders and pipelines between sessions.

## What you need

- A PS5 set up to run homebrew.
- Your own copy of **Astral Chain**, updated to **1.0.1**.
- A PC with the PS5 homebrew toolchain to build the title from your game files.

This repository contains the port's source. It does not include game archives,
keys, extracted game data, generated game code or a prebuilt `eboot.bin`.
See the [build notes](docs/BUILD.md) to make the title from your own files.

## Getting it on your PS5

1. [Build the title](docs/BUILD.md) and its shader resources on your PC.
2. Copy the resulting **PPSA99430** folder into `/data/homebrew/` on the PS5.
   Keep its `assets`, `sce_sys`, `sce_module`, `licenses` and `data/shaders`
   folders alongside `eboot.bin`. Register the title with ShadowMount+.
3. Put your game data in the `input` folder using one of the layouts below.
4. Open **Astral Chain** and choose **Prepare Game**. Once preparation finishes,
   the menu changes to **Play**, **Settings** and **Exit**.

If the title already has prepared data under `data/exefs` and `data/romfs`, it
opens directly to **Play**. Updates should retain your existing `profile` folder
and `astralchain.ini` so your saves and settings carry over.

### Already extracted game data — tested on PS5

```text
/data/homebrew/PPSA99430/
  input/
    exefs/
      main
      sdk
      rtld
      main.npdm
    romfs/
      romfs.bin
```

Prepare Game checks the game code and the complete merged RomFS against the
supported 1.0.1 build. On the same filesystem, it verifies the files before moving
them into `data/`; otherwise it copies through staging. The matching RomFS index
is packaged with the launcher. Your saves are kept separately in `profile/`.

### Original game files

```text
/data/homebrew/PPSA99430/
  input/
    game.xci
    update.nsp
    prod.keys
```

Use the base game XCI, the **1.0.1** update NSP and your own keys. Prepare Game
checks the game code and every byte of the merged RomFS against the supported
release hashes. It saves the small ExeFS and an archive descriptor, then reads
RomFS directly from your original archives during play.

An isolated PS5 benchmark completed preparation in **79 seconds**, with the
full release-hash check. This excludes uploading the files. Play has reached the opening movie with archive-backed loading; longer
gameplay is still being tested. Allow **64 MiB of free space** beyond your uploaded files.
**Keep `game.xci`, `update.nsp` and `prod.keys` in `input/` after preparation**;
archive-backed play needs them. Changed or missing inputs require preparation
again. Existing installations with a full `romfs.bin` remain supported.

<p align="center">
  <img src="docs/images/prepare-game.png" alt="Prepare Game with its small progress bar" width="720">
</p>

## Settings

Choose **Settings** in the launcher, select a resolution, and press Cross to save
it. The choice applies when you press **Play**.

| Setting | Options |
| --- | --- |
| Render resolution | 720p (default), 1080p, **1440p**, or **4K**. |
| Back | Return to the main menu. |

1440p and 4K are render-resolution choices. Display output follows the modes
supported by the connected screen. 4K performance has not yet been characterized;
the measured 59.9 FPS sample used the default 720p profile.

<p align="center">
  <img src="docs/images/settings.png" alt="Resolution settings with 1440p selected and 4K available" width="720">
</p>

## Controls

| Button | In the launcher |
| --- | --- |
| D-pad / left stick | Move the selection. |
| Cross | Confirm, prepare the game, start Play or save a resolution. |
| Circle | Return from Settings. |

In the game, use the DualSense sticks, face buttons, shoulders and triggers,
following the PlayStation prompts. The port uses the upstream game's input
mapping and motion-sensor paths.

## PS5 capture

Captured on the PS5 during the opening motorcycle sequence.

<p align="center">
  <img src="docs/images/ps5-capture-01.png" alt="Astral Chain's opening motorcycle sequence running on PS5" width="720">
</p>

The launcher images above are previews rendered by the port's UI code.

## Current status

Gameplay, picture, sound and controller input have been tested on a PS5.
The launcher, saved resolution settings, extracted-game preparation, Play after
preparation, and Exit have also been checked on hardware. The earlier
trigger-related crash and the repeated texture-upload issue were fixed during
bring-up.

The archive-backed preparation path has completed a full, unassisted PS5
verification in 79 seconds in an isolated benchmark directory. The earlier
full-image extraction path was tested with a PC-assisted resume and remains
available as a developer fallback. Archive-backed Play has reached the opening movie and passed 4,000 frames.
Longer gameplay with this backend needs further hardware validation; the
gameplay performance results above used a full extracted image.
The complete campaign, every scene and 4K performance have not been verified.
This is an active homebrew port, with more testing ahead.

## Build and source

See [docs/BUILD.md](docs/BUILD.md) for the toolchain, pinned upstream checkout,
patches, game preparation, shader resources and native title packaging.
The [PS5 platform code](ps5/src), [upstream patches](patches) and
[host checks](ps5/tests) are included here.

## Contributors and credits

- **[KongaTime](https://github.com/KongaTime)** — project owner, PS5 port developer
  and contributor, and console testing. See [CONTRIBUTORS.md](CONTRIBUTORS.md).
- **captainj-sparrow and the Astral Chain PC Recomp contributors** for the
  [PC recompilation project](https://github.com/captainj-sparrow/astral-chain-pc-recomp).
- **Cloudiny and the PS5 TotK Recomp contributors** for the working PS5 reference
  and platform code. [TotK PS5 Recomp](https://github.com/Cloudiny/totk-ps5-recomp)
- **mihawk-99 and the Mesa/RADV contributors** for the Vulkan stack on PS5.
  [PS5 Vulkan](https://github.com/mihawk-99/PS5_Vulkan)
- **SciresM and the hactool contributors** for the NCA/BKTR reader, and the
  **mbed TLS contributors** for the cryptographic library.
- **Christian Robertson** for the Roboto font used in the launcher.

Third-party license notices are kept in [licenses](licenses) and
[ps5/vendor](ps5/vendor).

Astral Chain is a trademark of Nintendo. This is an unofficial fan project,
not affiliated with or endorsed by Nintendo, PlatinumGames or Sony.
You need your own copy of the game; no game files or keys are included.
