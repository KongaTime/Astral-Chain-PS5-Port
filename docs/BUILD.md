# Building the Astral Chain PS5 port

Run the commands in this guide from the repository root. A PC with the PS5
homebrew toolchain is required. The generated game code, translated shaders,
ExeFS, RomFS, keys, SDK and prebuilt title are not included in this repository.
Prepare them from your own Astral Chain 1.0.1 game files and your local toolchain.

```sh
git clone https://github.com/KongaTime/Astral-Chain-PS5-Port.git
cd Astral-Chain-PS5-Port
git clone https://github.com/captainj-sparrow/astral-chain-pc-recomp.git upstream
git -C upstream checkout 58aa0276d38f3395f46c458a9953b9ec27f90025
git clone https://github.com/Cloudiny/totk-ps5-recomp.git refs/totk-ps5-recomp
```

This is an advanced source-build workflow. The environment variables and generated
inputs described below must exist before `ps5/tools/build_ps5_title.sh` can produce
a title; cloning the repository alone does not produce a playable executable.


This source snapshot continues the supplied `PPSA99430` port. The direct-display adapter connects the upstream NVN-to-Vulkan renderer to a `VK_KHR_display` surface. It selects a compatible display, mode and plane, reports the chosen extent and refresh rate, and checks whether the device queue can present to the surface.

The native PS5 build packages and launches on hardware through the existing homebrew environment. Hardware testing has reached gameplay with Vulkan rendering, AudioOut and DualSense controls. The initial trigger-related crash was traced to an eager RomFS copy overwriting the main module's data segment; that copy has been removed. A gameplay sample averaged 59.9 FPS at the default 720p profile. This is a tested sample, not verification of every scene or the entire game.

## Startup menu and game preparation

Startup opens the supplied illustrated menu with native DualSense controls. D-pad or left stick moves the selection, Cross confirms, and Circle returns from Settings. A prepared installation offers **Play**, **Settings**, and **Exit**. Settings saves the render resolution to `astralchain.ini`: 720p, 1080p, **1440p**, or **4K**. The resolution applies when Play starts the runtime. Higher-resolution performance depends on the scene and has not been characterized.

Before setup, the menu offers **Prepare Game** and **Exit**. Place your own files at these exact locations and press Prepare Game:

```text
/data/homebrew/PPSA99430/input/game.xci
/data/homebrew/PPSA99430/input/update.nsp    (Astral Chain 1.0.1)
/data/homebrew/PPSA99430/input/prod.keys
```

The preparer also accepts a previously extracted 1.0.1 dump at `input/exefs/{main,sdk,rtld,main.npdm}` and `input/romfs/romfs.bin`, without requiring keys again. This import path is tested against the full game data and on PS5. The default original-archive path has completed full console-only verification in an isolated PS5 benchmark in 79 seconds (excluding upload). Reopening plus 512 random reads matched the verified full image on PS5. Archive-backed Play has reached the opening movie and passed 4,000 frames; longer gameplay remains unverified. The older full-image extraction was validated with a PC-assisted resume.

Preparation runs on a worker while the menu presents its small progress bar. The native reader selects the game's Program NCAs, reads the update ticket in memory, decrypts ExeFS, merges BKTR RomFS through the bundled hactool reader, and verifies exact release hashes. The fixed RomFS index is a packaged, hash-verified asset matching this compiled game build. Incorrect inputs do not replace installed files. A preparation marker prevents booting a partially published installation after interruption. Original XCI/NSP inputs and saves are retained. When importing an extracted dump on the same filesystem, all files are verified in place before moving them into `data/`; cross-filesystem imports copy through staging. An interrupted import resumes using the files still in `input/` and those already published under `data/`.

Raw preparation verifies the entire merged RomFS without writing a 10 GB image. It publishes `data/romfs/romfs.archive`, containing source file identities and the verified release hash, and needs 64 MiB of free space beyond the original inputs. Keep `input/game.xci`, `input/update.nsp` and `input/prod.keys` in place for gameplay. On opening, the reader rejects changed file identities. PS5 mount device numbers are excluded because application sandboxes report different numbers for the same `/data` files; inode, size and nanosecond modification/change timestamps are checked. Runtime reads use positional I/O and stack-local CTR state, with no allocation, mutex or shared cursor in the read-fault path. `AC_PS5_ARCHIVE_ROMFS=0` selects the older full-image extractor, which needs about 10 GiB free and supports verified resume. An extracted dump on the same filesystem needs 64 MiB of free space; a cross-filesystem import needs about 10 GiB. Temporary staged copies are cleaned after success or failure. The packaged shader seed belongs under `data/shaders`; shader translation remains a host build step.

`ps5/tools/build_launcher_assets.py` uses Pillow to convert `ps5/assets/launcher-background.png` into the native BGRA asset and packages the upstream Roboto font. Set `PS5_ROMFS_INDEX` to the verified 1.0.1 `romfs-index.bin` when building a fresh title folder; by default the build uses `dist/PPSA99430/data/romfs/romfs-index.bin`. Assets are installed under `dist/PPSA99430/assets/`.

## Renderer integration

Apply the included patch from a checkout of [upstream commit 58aa027](https://github.com/captainj-sparrow/astral-chain-pc-recomp/commit/58aa0276d38f3395f46c458a9953b9ec27f90025).

```sh
git -C upstream apply --check ../patches/upstream-direct-display.patch ../patches/upstream-ps5-startup.patch ../patches/upstream-ps5-input.patch ../patches/upstream-ps5-compiler.patch ../patches/upstream-ps5-mixer.patch ../patches/upstream-ps5-romfs.patch ../patches/upstream-ps5-vulkan-link.patch
git -C upstream apply ../patches/upstream-direct-display.patch ../patches/upstream-ps5-startup.patch ../patches/upstream-ps5-input.patch ../patches/upstream-ps5-compiler.patch ../patches/upstream-ps5-mixer.patch ../patches/upstream-ps5-romfs.patch ../patches/upstream-ps5-vulkan-link.patch
git -C upstream apply ../patches/upstream-ps5-shader-capture.patch
git -C upstream apply ../patches/upstream-ps5-write-watch.patch
```

The patch gives the window adapter access to the selected physical device. PS5 builds include `ps5_gfx_window.c` and `ps5_vk_radv.c` in `ac_ps5_platform`, replacing the desktop window adapter. The adapter requires Vulkan headers and Vulkan Memory Allocator headers. CMake accepts `VULKAN_HEADERS_DIR` and `VMA_INCLUDE_DIR` when they are outside the normal include paths.

The adapter uses upstream's configured window extent and prefers 60 Hz. It picks the closest available extent first, then the closest refresh rate. Mode changes take effect when the surface is recreated. Upstream's Vulkan device and swapchain code owns device requirements, shader loading and presentation. These paths have been exercised through gameplay on the current target driver. The launcher saves internal render resolution; the physical display mode is negotiated separately.

## Startup and audio

After Play, the launcher passes the runtime its supported ExeFS, RomFS and profile arguments. It requires `data/exefs/{main.npdm,main,sdk}` and `data/romfs/romfs-index.bin`, with either `romfs.bin` or a valid `romfs.archive` plus its original inputs under the configured title path. Existing host-prepared data remains compatible. It reads the shader cache from `data/shaders` and uses the cache's `ac_xlate.id` when present.

Compile the patched runtime with `AC_TARGET_PS5=1`. Its existing virtual-core scheduler uses cooperative checkpoints for this target. Select `ps5_audio_out.c` in place of the desktop audio backends. The PS5 audio adapter submits stereo at 48 kHz, folds a requested 5.1 mix through the upstream fill callback, and keeps audio time advancing when the device is unavailable.

The native platform archive includes the MIT TotK reference's direct-memory reservation and write-watch implementation, adapted to Astral Chain's platform API. The PS5 RomFS fault path fills a full 16 KiB host page, clipped to the image. Fixed-address memory, write tracking and shader-cache loading have been exercised in hardware testing.

The PS5 renderer aligns its used-memory tracking and write-watch queries to 16 KiB hardware pages. This lets a query reset all four 4 KiB guest-page siblings together, preventing unchanged textures from being uploaded repeatedly while preserving the platform's conservative dirty-page reporting.

New title builds include a 1280×720 rendering profile targeting 60 fps. Existing title settings are retained during packaging. The display adapter presents to the selected display mode. Verbose performance logging is disabled by default because per-texture synchronous log writes can stall rendering.

## DualSense

The PS5 build uses one DualSense via `scePad`, with the same binding, stick dead-zone, trigger threshold, and motion paths as upstream. Select `ps5_input_sdl.c` in place of the desktop SDL window and input adapters. It provides the gamepad functions that `runtime/input.c` uses. The PS5 platform build needs SDL3 headers (`SDL3_HEADERS_DIR`), Vulkan headers and VMA headers. A simulated-controller check covers buttons, trigger and stick ranges, sensor units, rumble timeout and disconnect. Controller behavior on hardware still needs testing.

## Development ELF

The title includes a 512-pixel PNG converted from upstream's existing `runtime/astralchain.ico`. ShadowMount requires this icon to register the title on the home menu.

`ps5/tools/build_ps5_title.sh` builds the scaffold archive and runs the PS5_Vulkan RADV link recipe when its target inputs are available. It requires `PS5_PAYLOAD_SDK`, `PS5_VULKAN_DIR`, `RADV_ARCHIVE`, and `PS5_RUNTIME_LINK_ARGS`. The last is an LLD response file containing the separately built PS5 runtime and lifted game objects, target startup objects, and import libraries. Run `ps5/tools/build_ps5_lift.py` with the verified extraction, the upstream lift directory, a Prospero compiler and archiver to build `libac_ps5_lifted.a` and RomFS metadata. The runtime build accepts `PS5_GENERATED_DIR`, `PS5_BUILD_HEADERS_DIR` and `PS5_LIFTED_ARCHIVE`. Run upstream's `tools/ffx_sdk.py` into the same directory as the generated RomFS configuration. In this mode the response file supplies target startup objects and dependency libraries. The script generates the Vulkan dispatch wrappers from the compiled archives and publishes `build-ps5/astralchain_ps5.elf` after a successful link. The default title packager uses the installed PS5_Vulkan homebrew tooling.

The default packaging step uses PS5_Vulkan's installed `ps5-native-tool` to convert the linked ELF, write the homebrew `dist/PPSA99430/eboot.bin`, and inspect its integrity. It copies the verified `runtime/libc.prx` and title metadata into the title directory. Set `PS5_TITLE_PACKAGER` to an executable wrapper to replace this step. A wrapper receives the linked ELF and output eboot path.

Build the target static Zstandard library with `-DZSTD_TRACE=0` in its C compiler flags. Optional Zstandard trace callbacks otherwise appear as unresolved weak imports, which the PS5 title ELF converter cannot bind. The link also uses the RADV application symbol map to keep the C++ allocation operators private to the executable.

## Shader cache

Use upstream's `tools/prepare_shaders.py --no-run` to write the seed files from the verified extraction and the matching release's shader-answer metadata. The Linux helper `ps5/tools/prepare_ps5_shaders.c` translates that seed with a host build of `ac_xlate`. It uses the default stock PS5 RADV profile of Float64, unrestricted storage-buffer offsets, 64/32/32 lanes for vertex/fragment/compute, and 8-bit gather bias.

```sh
clang -std=gnu11 -O2 -march=x86-64-v3 -ffunction-sections -fdata-sections \
  -Iupstream/runtime -I"$SDL3_HEADERS_DIR" \
  ps5/tools/prepare_ps5_shaders.c upstream/runtime/gfx_shader.c \
  upstream/runtime/sha256.c upstream/runtime/shader_progress.c \
  upstream/runtime/platform/linux.c upstream/runtime/platform/common.c \
  -Wl,--gc-sections -pthread -ldl -o prepare-ps5-shaders
./prepare-ps5-shaders "$SEED_DIR" "$HOST_AC_XLATE"
python3 upstream/tools/pack_shader_cache.py "$SEED_DIR"
```

For the PS5 data layout, place `shader-cache.pack`, `shader-prepared.bin`, and the matching `ac_xlate.id` under `data/shaders`. The launcher also stores the runtime's pipeline cache there. Hardware testing is needed to verify the cache keys and coverage.

When a shader is missing during a PS5 run, the runtime logs the capture ID and saves the input under `data/shaders/in/`. To translate it on the host, copy that input into `in/` under the host cache and run `./prepare-ps5-shaders "$SEED_DIR" "$HOST_AC_XLATE" CAPTURE_ID`. Pass the lowercase ID from the log without the `.in` suffix. Repack the cache and update the title's shader files before retrying.

## Host tests

The display test needs a C compiler, CMake and Vulkan headers. Add `-DSDL3_HEADERS_DIR=/path/to/SDL/include` to enable the simulated DualSense test when the upstream checkout is present. These tests need no GPU, Vulkan loader or game files.

```sh
cmake -S ps5/tests -B build-display-tests
cmake --build build-display-tests
ctest --test-dir build-display-tests --output-on-failure
```

`HANDOFF_FOR_AI.md` is the original scaffold's historical handoff. Its setup and progress statements predate the changes described here. The archive contains source only.

The native extraction service has separate host checks:

```sh
cmake -S ps5/tests/extractor -B build-preparer-tests -DCMAKE_C_COMPILER=clang
cmake --build build-preparer-tests
ctest --test-dir build-preparer-tests --output-on-failure
# Optional full-data import/extraction test, with the input/assets layout above:
build-preparer-tests/native_preparer_test /path/to/test-title-root
```

`PS5_LAUNCHER_TEST_CONTROL=ON` enables one-shot `prepare`, `play`, and `exit` commands read from `.launcher-test-command` in the title root for hardware smoke testing. The normal build defaults to OFF and does not read this file.

The optional real-input integration test compares archive-backed reads with a verified full image across four threads, including unaligned reads, signals that interrupt reads, and EOF:

```sh
build-preparer-tests/archive_read_test /path/to/test-title-root /path/to/verified/romfs.bin
```

`ps5/tests/extractor/archive_benchmark.c` is an isolated payload benchmark. It reads the installed title's original inputs and writes only to `/data/astral-preparation-benchmark`; it never replaces the installed title data or saves. Its extra random-read comparison requires an existing verified full image. This is not included in the shipping executable.
