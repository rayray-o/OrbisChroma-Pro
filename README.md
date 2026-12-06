# OrbisChroma Pro

OrbisChroma Pro is a GoldHEN userland PRX that enhances the DualShock 4 lightbar using the colour requested by the running game. It is built with the OpenOrbis PS4 Toolchain and GoldHEN Plugin SDK.

## What it does

- Resolves `libScePad.sprx` exports at runtime instead of relying on hard-coded firmware addresses.
- Intercepts `scePadSetLightBar` and `scePadResetLightBar` to capture the game's requested colour.
- Reads controller state through `scePadRead` and/or `scePadReadState` to detect the mode hotkey when at least one input hook passes validation. If neither input hook is safe on a particular runtime, lightbar enhancement still loads in Cinematic mode and the hotkey is unavailable.
- Provides Cinematic, Vivid Action, and OFF modes, colour saturation/brightness processing, gamma correction, temporal smoothing, and a restrained idle colour.
- Tracks the lightbar and hotkey state per controller handle rather than sharing one colour/timer for every controller.
- Checks the target function prologues before using the pinned GoldHEN detour engine. If the copied instructions contain relative branches or RIP-relative operands, the hook is refused rather than installing a known-unsafe trampoline.
- Writes status messages to the GoldHEN debug log through the SDK's `klog` macro.

## Important feature boundary

This build is **not HDMI/framebuffer Ambilight**. It enhances the game's requested controller-lightbar colour; it does not sample the TV image. A genuine screen-sampling implementation needs a separately verified capture interface and GPU/CPU synchronisation for each supported firmware/runtime.

## Controls

Press **L1 + R1 + touchpad click** to cycle:

1. **Cinematic** — restrained colour enhancement and slower smoothing.
2. **Vivid Action** — stronger saturation and faster response.
3. **OFF** — native game lightbar calls pass through.

The hotkey only works in processes where GoldHEN has loaded this PRX. Loading it into games does not imply it is also loaded into the XMB process.

## Firmware compatibility

The plugin deliberately uses runtime symbol resolution and checks the hook prologues. That improves portability, but cannot guarantee every firmware. GoldHEN itself must support the exact firmware, and all runtime Pad exports/prologues must pass the checks. See [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md) for the compatibility policy and hardware test requirements. [`docs/AUDIT_REPORT.md`](docs/AUDIT_REPORT.md) documents the source defects found and the remaining validation gaps.

## Build and tests

Run host-side colour tests without an Orbis SDK:

```sh
make test
```

For a PS4 build, provide an OpenOrbis toolchain environment and the pinned GoldHEN Plugin SDK. CI fetches pinned revisions and runs:

1. Host-side colour-engine tests with address/undefined-behaviour sanitizers.
2. `create-fself` build.
3. GoldHEN SDK build.
4. PRX compile, link, and SELF generation.
5. SELF header and embedded-marker validation, SHA-256 generation, and release packaging.

Manual build (Linux, from the repository root):

```sh
mkdir -p deps .ci-tools

git clone https://github.com/GoldHEN/GoldHEN_Plugins_SDK.git deps/GoldHEN_Plugins_SDK
git -C deps/GoldHEN_Plugins_SDK checkout --detach bcea3c7ef01dac6d7f9f49ebf9e90fe66d86f5f7

git clone https://github.com/OpenOrbis/create-fself.git deps/create-fself
git -C deps/create-fself checkout --detach f2da6229684ce320f673c06fceac9c218f621788

(cd deps/create-fself/cmd/create-fself && go build -trimpath -modfile=go-linux.mod -ldflags="-s -w" -o "$PWD/../../../../.ci-tools/create-fself" .)
: "${OO_PS4_TOOLCHAIN:=/lib/OpenOrbisSDK}"
export OO_PS4_TOOLCHAIN
install -D -m 0755 .ci-tools/create-fself "$OO_PS4_TOOLCHAIN/bin/linux/create-fself"
export GOLDHEN_SDK="$PWD/deps/GoldHEN_Plugins_SDK"
make clean
make test
make
```

The pinned GoldHEN SDK Makefile expects `llvm-ar --format=bsd`. If the OpenOrbis container has GNU `ar` but not `llvm-ar`, CI creates a small compatibility wrapper.

## Install

1. Use a GoldHEN build that supports the console's exact firmware and has plugin loading enabled.
2. Copy `OrbisChromaPro.prx` to `/data/GoldHEN/plugins/OrbisChromaPro.prx`.
3. Add the PRX path to the relevant section of `/data/GoldHEN/plugins.ini`. Per-game sections are preferable while validating:

```ini
[CUSA00000]
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

Replace `CUSA00000` with the actual title ID. Use `[default]` only when deliberately testing across all title processes.
4. Restart the relevant process or reload plugins using the method supported by that GoldHEN build.

## Runtime cautions

- CI proves compile/link/package integrity, not on-console operation.
- Prologue validation rejects known-relocation hazards, but does not stop every other thread while the detour engine writes a target function. Install at process startup and do not treat live hook removal as universally race-free.
- The plugin uses a short callback-drain/grace period during unload. A plugin unload while game threads are actively executing intercepted Pad calls still requires hardware validation on the target GoldHEN runtime.
- Function exports, module paths, calling conventions, controller behaviour, and detour coexistence can vary by firmware/title.
- This is community homebrew software, not Sony-certified software.
