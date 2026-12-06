# Firmware and runtime compatibility

## Compatibility target

OrbisChroma Pro targets the PS4 x86-64 userland ABI used by the OpenOrbis PS4 toolchain. It resolves Pad exports from `libScePad.sprx` at runtime and does not rely on fixed firmware offsets.

That makes the source more adaptable to firmware revisions than fixed-address hooks, but it is **not a guarantee of universal firmware support**. Firmware can change exports, function prologues, memory mappings, module paths, and runtime behaviour. GoldHEN must also support the exact firmware and load plugins in the target process.

## Hook policy

The pinned GoldHEN SDK detour copies instructions into a trampoline without relocating relative branches or RIP-relative operands. OrbisChroma refuses those prologues rather than installing a trampoline that may execute incorrectly.

The lightbar setter hook is required. Input hooks are optional so that lightbar enhancement can remain active even when a particular runtime's input prologue is unsafe. In that case the startup notification explicitly says `HOTKEY UNAVAILABLE`; no claim is made that the shortcut is working.

## Shortcut contract

The established mode shortcut remains **L1 + R1 + touchpad click**. The OpenOrbis button masks are L1 `0x0400`, R1 `0x0800`, and touchpad `0x100000`. Host tests verify that all three bits must be set and that omitting any one of them does not trigger the mode switch.

## Firmware matrix

| Firmware / environment | Status |
|---|---|
| Firmware with compatible GoldHEN, Pad exports, and safe hook prologues | Candidate compatibility; requires hardware validation |
| Missing Pad export or rejected prologue | Unsupported by the relevant hook on that runtime |
| Firmware not supported by the installed GoldHEN build | Unsupported, regardless of this PRX |
| Firmware not tested on physical hardware | Not verified |

Do not add a firmware to a verified-support list until the plugin has been tested on that firmware and exact GoldHEN build.

## Notification ABI compatibility

Some older OpenOrbis toolchain snapshots used by the pinned build image do not expose the notification request type and enum in their public headers. The project therefore carries a fixed-width local request structure with compile-time checks for the documented request size (`0xC30`) and message offset (`0x2D`). It invokes the imported `sceKernelSendNotificationRequest` function through a stable pointer signature rather than depending on that SDK typedef.

## What CI proves

CI runs host-side tests, builds against pinned SDK inputs, checks the generated SELF header and embedded markers, and records a SHA-256 digest.

CI does **not** prove that a particular firmware's exports and prologues are accepted, that the detours work in a specific game, or that controller input reaches the hooked API. Those require a physical PS4.

## Hardware validation checklist

For each firmware / GoldHEN / game combination, record:

1. Firmware version and exact GoldHEN build.
2. Game title ID and process where the plugin was loaded.
3. Startup notification: input hook ready or unavailable.
4. Whether the one-time controller-input notification appeared.
5. Whether L1 + R1 + touchpad click cycles through all three modes and shows mode notifications.
6. Game-driven lightbar colour, OFF passthrough, reset behaviour, controller close/reopen, and multiple-controller behaviour.
7. Process exit and plugin unload behaviour.
