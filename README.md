# OrbisChroma Pro

A C++ GoldHEN PRX for DualShock 4 lightbar enhancement, built with the OpenOrbis PS4 Toolchain and GoldHEN Plugin SDK.

## What this build actually does

- Resolves `libScePad.sprx` exports at runtime through `sceKernelDlsym`; it does not use firmware-specific kernel offsets.
- Hooks both `scePadRead` and `scePadReadState` when those exports are available, so the mode hotkey is not tied to only one controller polling API.
- Intercepts `scePadSetLightBar` and `scePadResetLightBar` to retain the game's requested colour, preserve native passthrough in OFF mode, and restore the most recently requested colour when switching OFF or unloading.
- Uses a precomputed LED response lookup table, HSV saturation handling, per-mode brightness, temporal smoothing, fast response to large colour changes, and a dim midnight-blue idle pulse when no meaningful native colour is available.
- Preallocates all hook state and lookup-table storage. The controller hooks do not allocate memory or use dynamic containers.
- Uses the GoldHEN SDK detour library and attempts to restore original page protection and release both detour mappings on unload.

## Important limitation

This release is **native-lightbar enhancement**, not true screen-capture Ambilight. The default PRX does not hook `sceVideoOutSubmitFlip` or dereference GPU display buffers. A flip submission provides a buffer index, not a promise that the corresponding memory is safe for CPU reads. Memory protection queries cannot guarantee GPU synchronization or prevent another thread from unregistering/reusing a buffer. Enabling speculative framebuffer reads would not make this production-safe.

The current OpenOrbis public headers expose `ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB`; the project does not assume other formats or tiled layouts are interchangeable. A real screen-synchronized implementation needs a verified capture path with explicit ownership and synchronization on each supported runtime.

## Modes

Press **L1 + R1 + touchpad click** to cycle:

1. **Cinematic** — game-requested colour with restrained saturation and slower smoothing.
2. **Vivid Action** — stronger saturation and faster response.
3. **OFF** — pass through native game calls and restore the last observed game colour.

The hotkey is observed only in a process where GoldHEN has loaded this plugin. Loading a plugin for games does not automatically prove that it is also loaded in the XMB process.

## Build

GitHub Actions downloads the OpenOrbis toolchain container, clones `GoldHEN/GoldHEN_Plugins_SDK`, builds its static hook library, and produces `build/OrbisChromaPro.prx`.

For an existing OpenOrbis environment:

```sh
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis-PS4-Toolchain
export GOLDHEN_SDK="$PWD/deps/GoldHEN_Plugins_SDK"
git clone --depth 1 https://github.com/GoldHEN/GoldHEN_Plugins_SDK.git "$GOLDHEN_SDK"
make clean
make
```

The build requires the SDK's `clang`, `clang++`, `ld.lld`, and `llvm-ar` tools. The root Makefile deliberately does not pass an `AR` override into the SDK Makefile; the previous workflow accidentally passed an empty `AR`, which caused `/bin/sh: rcs: not found`.

## Install

1. Enable GoldHEN plugin loading on a compatible PS4/GoldHEN setup.
2. Copy `OrbisChromaPro.prx` to `/data/GoldHEN/plugins/OrbisChromaPro.prx`.
3. Add the path to the applicable section in `/data/GoldHEN/plugins.ini`, for example:

```ini
[default]
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

4. Restart the relevant process or reload plugins using the method supported by your GoldHEN version.

## Compatibility and safety notes

- No firmware-wide, future-firmware, or zero-crash guarantee is claimed.
- Symbol presence, module paths, function prologues, calling conventions, and detour coexistence must be tested on each firmware and title.
- The plugin's hooks execute in the process where GoldHEN loads the PRX.
- Do not enable speculative framebuffer dereferencing on a retail console and treat it as safe merely because an address passes a memory-protection query.
- This is community homebrew software, not Sony-certified software.
