# OrbisChroma Pro

OrbisChroma Pro is a GoldHEN userland PRX that enhances the DualShock 4 lightbar using the colour requested by the running game. It is built with the OpenOrbis PS4 Toolchain and GoldHEN Plugin SDK.

## What it does

- Resolves `libScePad.sprx` exports through `sceKernelDlsym`; it does not use hard-coded firmware offsets.
- Hooks `scePadRead` and `scePadReadState` when available to read the mode hotkey.
- Intercepts `scePadSetLightBar` and `scePadResetLightBar` to capture the game's requested colour and pass it through the selected enhancement mode.
- Provides Cinematic, Vivid Action, and OFF modes, colour saturation/brightness processing, gamma lookup, temporal smoothing, and a restrained idle colour when the game has not supplied a usable colour.
- Writes status messages to the GoldHEN debug log through the SDK's `klog` macro. These are not on-screen PlayStation notifications.

## Important feature boundary

This build is **not HDMI/framebuffer Ambilight**. It enhances the game's requested controller-lightbar colour; it does not sample the TV image. The plugin deliberately does not dereference GPU display buffers. A display flip's buffer index alone does not prove that memory is CPU-readable, synchronised, or still owned by the same buffer. A genuine screen-sampling implementation needs a separately verified capture interface and lifecycle for each supported firmware/runtime.

## Controls

Press **L1 + R1 + touchpad click** to cycle:

1. **Cinematic** — restrained colour enhancement and slower smoothing.
2. **Vivid Action** — stronger saturation and faster response.
3. **OFF** — native game lightbar calls pass through.

The hotkey only works in processes where GoldHEN has loaded this PRX. Loading the plugin into games does not imply that it is also loaded into the XMB process.

## Build with GitHub Actions

Push to `main`, push a `v*` tag, or manually run **Build OrbisChroma Pro** from the Actions tab. The workflow:

1. Checks out pinned revisions of the GoldHEN Plugin SDK and OpenOrbis `create-fself` source.
2. Builds `create-fself` with Go on the GitHub runner. The OpenOrbis Docker image contains the toolchain/sysroot and linker script but does not ship this separate helper executable.
3. Installs the generated helper into `$OO_PS4_TOOLCHAIN/bin/linux/create-fself` inside the container.
4. Builds the GoldHEN static hook library, compiles and links the PRX, converts it to a PS4 library SELF, and verifies all output files are non-empty.
5. Uploads `build/OrbisChromaPro.prx` as a workflow artifact and attaches it to a prerelease for push events.

The external dependencies and container image are pinned in `.github/workflows/build.yml` so a moving upstream branch or image tag does not silently change the build inputs.

## Manual build (Linux)

Use the OpenOrbis Docker image/environment with `OO_PS4_TOOLCHAIN` set to the installed SDK root (the official image uses `/lib/OpenOrbisSDK`). From the repository root:

```sh
mkdir -p deps .ci-tools
git clone https://github.com/GoldHEN/GoldHEN_Plugins_SDK.git deps/GoldHEN_Plugins_SDK
git -C deps/GoldHEN_Plugins_SDK checkout --detach bcea3c7ef01dac6d7f9f49ebf9e90fe66d86f5f7
git clone https://github.com/OpenOrbis/create-fself.git deps/create-fself
git -C deps/create-fself checkout --detach f2da6229684ce320f673c06fceac9c218f621788
(cd deps/create-fself/cmd/create-fself && go build -trimpath -modfile=go-linux.mod -ldflags="-s -w" -o "$PWD/../../../../.ci-tools/create-fself" .)
install -D -m 0755 .ci-tools/create-fself "$OO_PS4_TOOLCHAIN/bin/linux/create-fself"
export GOLDHEN_SDK="$PWD/deps/GoldHEN_Plugins_SDK"
make clean
make
```

The pinned GoldHEN SDK Makefile expects `llvm-ar --format=bsd`. The CI workflow supplies a small compatibility shim when the pinned OpenOrbis image has GNU `ar` but no `llvm-ar`; a manual build environment must provide `llvm-ar` or an equivalent wrapper.

The required build outputs are:

- `build/OrbisChromaPro.elf` — linked ELF before SELF conversion.
- `build/OrbisChromaPro.oelf` — OpenOrbis intermediate library ELF.
- `build/OrbisChromaPro.prx` — final PRX library.

## Install

1. Enable GoldHEN plugin loading on a compatible PS4/GoldHEN setup.
2. Copy `OrbisChromaPro.prx` to `/data/GoldHEN/plugins/OrbisChromaPro.prx`.
3. Add that path to the appropriate section of `/data/GoldHEN/plugins.ini`, for example:

```ini
[default]
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

4. Restart the relevant process or reload plugins using the method supported by your GoldHEN version.

## Compatibility and runtime cautions

- A successful CI build only proves that the source compiled and linked against the selected SDK/toolchain. It does not prove the plugin is safe or compatible with every PS4 firmware, title, controller, or hook combination.
- Module paths, symbol availability, calling conventions, target function prologues, detour coexistence, and lifecycle behaviour need testing on each supported runtime.
- No firmware-wide, future-firmware, or zero-crash guarantee is claimed.
- This is community homebrew software, not Sony-certified software.

## Current project scope

This repository is currently a compact proof-of-concept implementation, not a large multi-subsystem release. The runtime implementation is concentrated in `source/main.cpp`; the other tracked files are build automation and documentation. A larger file count would not itself make the plugin more capable. A future engineering stage should split the implementation into independently testable colour processing, controller hooks, lifecycle/platform, configuration, and logging modules, with host-side tests and firmware-specific test records.

The current runtime feature is **game-requested DS4 lightbar colour enhancement**, not screen/HDMI Ambilight. It does not capture or analyse the console framebuffer. That feature requires a separately validated capture source, safe GPU/CPU synchronisation, and firmware-specific support; it must not be claimed as implemented until those pieces exist and are tested on hardware.
