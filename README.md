# OrbisChroma Pro

A C++ GoldHEN userland plugin project for the OpenOrbis PS4 Toolchain.

## Build

The GitHub Actions workflow clones the GoldHEN Plugin SDK, builds its static hook library, and compiles `build/OrbisChromaPro.prx` in the official OpenOrbis toolchain container.

For a local Linux build:

```sh
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis-PS4-Toolchain
export GOLDHEN_SDK="$PWD/deps/GoldHEN_Plugins_SDK"
make
```

The default build is `FB_READ=0`. The optional framebuffer reader is enabled with:

```sh
make clean
make FB_READ=1
```

`FB_READ=1` is experimental only. It is not the recommended runtime configuration.

## Controls

Press **L1 + R1 + Touchpad button** (the physical touchpad click) to cycle:

1. Cinematic Smart Ambilight
2. Vivid Action Mode
3. OFF (pass through native lightbar requests and restore the latest observed game color)

A GoldHEN/Orbis notification is requested after each mode change.

## Runtime behavior and limitations

- The plugin exports the GoldHEN `plugin_load` and `plugin_unload` entry points and uses the GoldHEN SDK x64 detour implementation.
- It resolves `libScePad.sprx` functions at runtime and fails closed if the module or required exports cannot be found.
- The default build does **not** dereference GPU-owned display buffers. Until a trusted frame source exists, the lightbar uses a dim midnight-blue breathing pulse. This means the default build does not yet provide live screen-synchronized Ambilight.
- `sceVideoOutSubmitFlip` receives a buffer index; it does not hand the plugin a guaranteed CPU-readable framebuffer pointer. The optional adapter separately tracks buffers passed to `sceVideoOutRegisterBuffers`, then checks format, linear tiling, pitch, range, and CPU read protection before sampling.
- Those checks cannot prove that the GPU is not writing to a buffer or that another thread will not unregister/free it while it is sampled. Consequently the experimental reader can still fault or interfere with a title. It is disabled by default and must not be described as crash-proof.
- The current OpenOrbis headers identify `ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB`; they do not define every format named in the original feature brief. Unknown formats are rejected.
- The plugin runs only in the process where GoldHEN loads it. Loading it for games does not, by itself, guarantee that it also runs in the XMB process.
- GoldHEN's detour library changes executable function prologues. Symbol availability, function signatures, prologue layout, process permissions, and module paths must be tested on each firmware and title. Dynamic symbol lookup does not make the ABI universal.

No Sony certification, firmware-wide compatibility, zero-crash guarantee, or future-firmware guarantee is claimed. Test on a development console and keep a recovery method available before enabling experimental hooks.

## Installation

After the PRX is built, place it at:

```text
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

Add it to the appropriate GoldHEN plugin configuration, for example:

```ini
[default]
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

Enable plugin loading in GoldHEN. The plugin configuration and loader behavior are controlled by the installed GoldHEN version.
