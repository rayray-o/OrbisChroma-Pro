# OrbisChroma Pro

OrbisChroma Pro is a GoldHEN userland PRX that enhances DualShock 4 lightbar colours requested by the running game. It uses the OpenOrbis PS4 Toolchain and the GoldHEN Plugin SDK.

## What it does

- Resolves `libScePad.sprx` exports at runtime instead of using firmware-specific offsets.
- Intercepts `scePadSetLightBar` and optional reset/close/input functions.
- Offers Cinematic, Vivid Action, and OFF modes.
- Preserves the established **L1 + R1 + touchpad click** shortcut.
- Tracks colour and input state per controller handle.
- Checks the target prologue before using the pinned GoldHEN detour SDK. It refuses relative-branch and RIP-relative prologues that the SDK trampoline does not relocate.
- Sends PS4 notifications for startup status, first successful input polling, and mode changes.
- Writes detailed hook-install diagnostics to the GoldHEN debug log.

## Important feature boundary

This is **not HDMI/framebuffer Ambilight**. It does not sample the TV image. It enhances the game's requested controller-lightbar colour.

## Controls

Press **L1 + R1 + touchpad click** to cycle:

1. **Cinematic** — restrained colour enhancement and slower smoothing.
2. **Vivid Action** — stronger saturation and faster response.
3. **OFF** — native game lightbar calls pass through.

The hotkey only works in processes where GoldHEN has loaded this PRX. Loading it into a game does not mean it is also loaded in the XMB process.

## Notifications and diagnosis

When the PRX loads, a notification reports whether at least one input hook was installed. A later one-time notification confirms that the installed input hook has actually received a successful controller poll. Pressing the shortcut should then show the selected mode.

- `hotkey READY (scePadRead)` means the `scePadRead` detour installed.
- `hotkey READY (ReadState)` means the `scePadReadState` detour installed.
- `HOTKEY UNAVAILABLE` means neither input detour could be installed. The lightbar hook may still work, but the shortcut cannot.
- If startup says READY but the controller-input notification never appears, the detour was installed but the game has not called the hooked input path successfully.
- If the controller-input notification appears but the mode notification does not appear after pressing the combo, the input callback is running and the next investigation should focus on the returned button state / edge detection, not GoldHEN plugin loading.

Detailed per-symbol reasons for rejected hooks are written to the GoldHEN debug log. The code deliberately does not force an unsafe detour merely to make the shortcut appear available.

## Firmware compatibility

Runtime symbol lookup is more portable than fixed firmware offsets, but it does not guarantee universal firmware support. Each firmware / GoldHEN / game combination needs hardware validation. See [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md).

## Build and tests

Run host-side colour, Pad-read contract, shortcut-mask, notification-ABI, and source syntax checks without a PS4 SDK:

```sh
make test
```

For a PS4 PRX build, provide an OpenOrbis toolchain environment and the pinned GoldHEN Plugin SDK. GitHub Actions fetches pinned dependencies, runs tests, builds the PRX, checks the generated SELF, records a SHA-256, and uploads a release bundle.

## Install

1. Use a GoldHEN build that supports the console's firmware and has plugin loading enabled.
2. Copy `OrbisChromaPro.prx` to `/data/GoldHEN/plugins/OrbisChromaPro.prx`.
3. Add it to the appropriate title section in `/data/GoldHEN/plugins.ini`, for example:

```ini
[CUSA00000]
/data/GoldHEN/plugins/OrbisChromaPro.prx
```

Replace `CUSA00000` with the actual game title ID. Per-game sections are preferable while validating.
4. Restart the game process or reload plugins using the method supported by the installed GoldHEN build.

## Runtime cautions

- A successful GitHub Actions build proves compilation, linking, and package checks; it does not prove the plugin works on a specific PS4.
- Prologue validation rejects known trampoline-relocation hazards. It does not stop every other thread while the SDK writes a target function.
- Live plugin unload still requires hardware validation; install at process startup while testing.
- Function exports, prologues, process imports, and controller polling patterns can differ across firmware and titles.
