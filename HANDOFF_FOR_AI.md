# Engineering Handoff Guide (for Coding AI / Build Agent)

This repository is the complete PS5 platform layer, first-boot on-console preparer, title metadata, and build/packaging scaffold for porting `captainj-sparrow/astral-chain-pc-recomp` to PlayStation 5 as a native homebrew title (`PPSA99430`).

Because this scaffold was authored offline without the upstream repo checked out, **your job is to clone upstream, inspect its exact C symbols/headers, wire up the glue calls marked `TODO(upstream)`, compile with the PS5 toolchain, and resolve any link/runtime issues.**

---

## 1. Required Host Toolchain & Dependencies

Set up the following on a Linux host (Ubuntu/Arch/CachyOS or PS5 Linux build VM):

1. **`ps5-payload-dev/sdk`** (or `mihawk-99/PS5_PayloadSDK` fork used by `PS5_Vulkan`)
   - Export `PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk`
2. **`mihawk-99/PS5_Vulkan`** (Mesa RADV 1.4+ static archive for PS5)
   - Export `PS5_VULKAN_DIR=~/projects/ps5-deps/PS5_Vulkan`
   - **Critical:** Compile the RADV driver archive with **Clang 22** (`LLVM_CONFIG=/usr/bin/llvm-config-22`). Clang 18 leaves Mesa's weak entry points with default visibility, causing the PS5 title link to fail on unresolved imports.
   - Link the final title using `$PS5_VULKAN_DIR/tools/radv-link.sh` (PS5 refuses `dlopen` for graphics libraries).
3. **Upstream Recomp Repo:**
   ```bash
   git clone https://github.com/captainj-sparrow/astral-chain-pc-recomp.git upstream
   ```

---

## 2. Step-by-Step Integration Checklist

### Step A: Audit Upstream Entry Points & Build Script
Inspect `upstream/tools/build_game.py` (or `upstream/CMakeLists.txt` / `upstream/Makefile`) and `upstream/runtime/`:
- Identify the exact `main()` entry point of `astralchain` and rename/guard it under `#ifdef __PROSPERO__` to `int ac_runtime_main(int argc, char **argv);` so `ps5/src/ps5_main.c` owns startup, FP mode setup, and the first-boot preparer before handing off.
- Check CPU flags: PS5 is Zen 2 (`-march=znver2`), which natively supports SSE4.2, AVX2, and FMA. Ensure upstream's fast x86-64-v3 path is enabled and software `fma.c` fallback is disabled.

### Step B: Wire Vulkan / RADV (`ps5/src/ps5_vk_radv.c`)
Inspect upstream's Vulkan initialization (`upstream/runtime/vk_init.c`, `vk_mem.c`, `vk_exec*.c`, `vk_astc.c`):
1. **Static Driver Entry:** Replace `dlopen("libvulkan.so.1")` / Volk loader with direct static calls to RADV's `vkGetInstanceProcAddr` (exposed by `PS5_Vulkan`).
2. **Surface & Swapchain:** Replace SDL3 Vulkan surface creation with `ps5_vk_create_display_surface()` in `ps5/src/ps5_vk_radv.c` (uses `VK_KHR_display` on VideoOut: enumerate display -> pick mode -> create plane surface -> FIFO swapchain).
3. **Extensions Audit:**
   - Remove desktop-only upscalers (NVIDIA DLSS, Intel XeSS, NVIDIA Reflex). Keep native resolution + AMD FSR 3.
   - Check whether the installed `PS5_Vulkan` RADV build supports `VK_EXT_external_memory_host` and `VK_KHR_buffer_device_address`. If either is missing or rejected by `vkCreateDevice`, route NVN memory pools through the staging/mirror buffer helpers in `ps5/src/ps5_vk_radv.c`.
   - Keep ASTC compute decode (`vk_astc.c`) forced on—PS5 RDNA2 has no hardware ASTC decoder.
4. **Pipeline Cache:** Point RADV / upstream pipeline cache to `/data/homebrew/PPSA99430/data/shader_cache/` so subsequent boots skip shader compile stalls.

### Step C: Wire Memory & Write-Watch (`ps5/src/ps5_memory.c`)
- **Direct Memory (Critical):** PS5 titles only get **~448 MB of flexible (anonymous `mmap`) memory**, but **~12 GB of direct memory** via `sceKernelAllocateDirectMemory` + `sceKernelMapDirectMemory`.
- Route upstream's large guest RAM reservation (Switch 4 GB address space + GPU mirrors) to `ps5_alloc_direct_memory()`.
- If any JIT/trampoline/dynamic stub needs `PROT_EXEC`, remember: direct memory refuses `PROT_EXEC` at map time—map `PROT_READ | PROT_WRITE` first, then call `sceKernelMprotect(..., PROT_READ | PROT_WRITE | PROT_EXEC)`.
- Wire upstream's `userfaultfd` (Linux) / `VirtualProtect` (Windows) write-watch calls to `ps5_writewatch_init()`, `ps5_writewatch_protect()`, and `ps5_writewatch_consume_dirty()`.

### Step D: Wire Scheduler & Preemption (`ps5/src/ps5_preempt.c`)
- In `upstream/runtime/kernel.c`, start with **cooperative preemption** enabled for initial bring-up (`AC_ASYNC_PREEMPT=2` or equivalent).
- Once the title boots to gameplay, wire `SIGUSR1` + `ucontext_t->uc_mcontext.mc_rip` redirection from `ps5/src/ps5_preempt.c` into `kern_ap_stub` for full asynchronous preemption parity.

### Step E: Wire Input & Audio (`ps5/src/ps5_input.c`, `ps5/src/ps5_audio.c`)
- Replace SDL3 gamepad polling with `ps5_input_poll()` (`scePadReadState`) for DualSense sticks, analog triggers, rumble, and 6-axis gyro (critical for Astral Chain Legion/aiming controls).
- Default button prompts to **PlayStation** (upstream already includes PlayStation prompts).
- Bind the in-game settings menu (`F1` on PC) to **Touchpad click** (or **L3 + R3**), and performance overlay (`F10`) to **Share + R3**.
- Replace SDL3 audio stream callbacks with `ps5_audio_submit_pcm()` (`sceAudioOutOutput`, 48 kHz).

### Step F: Complete On-Console Preparer (`ps5/src/ps5_preparer.c`)
- `ps5/src/ps5_preparer.c` already implements `/data/homebrew/PPSA99430/dump/` scanning, `prod.keys` parsing, PFS0 header parsing, directory creation with `0777`/`0666` permissions (required so FTP users can read/manage files created by the title's sandbox user), and progress logging.
- Link upstream's existing Switch NCA/XCI/RomFS decryption + update-merge logic (or `hactool`/`mbedtls` AES-XTS + AES-CTR) into `ps5_preparer_extract_and_merge()`, and invoke upstream's AOT shader translator (`ac_xlate`) to populate `/data/homebrew/PPSA99430/data/shaders/`.
- Note on static recompilation: `eboot.bin` itself contains the compiled C output of `upstream/recomp/gen.py` (lifted on PC during `build_ps5_title.sh`). The on-console preparer handles all ~14 GB of RomFS assets, `1.0.1` update merging, and shader cache generation directly on the PS5 SSD.

---

## 3. Known PS5 Platform Pitfalls (Already Handled in Scaffold)

- **FTZ / DAZ floating-point mode:** PS5 titles launch with MXCSR Flush-To-Zero and Denormals-Are-Zero enabled. `ps5_fp_ieee()` in `ps5_main.c` clears both bits at startup so lifted ARM64 FP math matches IEEE-754.
- **`access()` syscall quirk:** On some firmwares (e.g., 12.09), `access()` returns `EPERM`. Always use `stat()` or `open()` instead of `access()`.
- **File permissions:** Titles run under their own UID; always call `chmod(..., 0666)` on files and `0777` on directories created under `/data/homebrew/PPSA99430/` so FTP (`ftpsrv` on port 2121) can read logs and caches.
- **Logging:** Mirror stdout/stderr to `/data/homebrew/PPSA99430/astralchain_ps5.log` and `klogsrv` (port 3232) for remote debugging.
