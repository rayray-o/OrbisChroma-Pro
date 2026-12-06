# Firmware and runtime compatibility

## Compatibility target

OrbisChroma Pro is built for the PS4 x86-64 userland ABI used by the OpenOrbis PS4 toolchain. It does not use hard-coded firmware offsets for the Pad exports. At plugin load it resolves the `scePad*` exports from `libScePad.sprx` and checks the memory permissions and instruction prologues before installing each hook.

That design can travel across firmware revisions more readily than fixed-address hooks, but it is **not a promise of universal firmware support**. Firmware revisions can change exported symbols, function prologues, system module paths, memory mappings, and runtime behaviour. GoldHEN must also support the exact firmware and load plugins in the target process.

## Fail-closed hook policy

The pinned GoldHEN SDK detour engine copies instructions into a trampoline without relocating RIP-relative operands or relative branches. OrbisChroma therefore pre-decodes the bytes that would be copied and refuses that hook when it sees:

- a relative call, jump, or conditional branch;
- a RIP-relative memory operand;
- an invalid instruction or a prologue that crosses the executable memory region;
- a patch range that does not match the SDK's decoded range.

A refused hook is safer than installing a trampoline that may execute incorrectly. The lightbar hook is required. The input hooks are optional: if neither is safe, the lightbar enhancement still runs in Cinematic mode, but the mode hotkey is unavailable.

## Firmware matrix

| Firmware / environment | Status |
|---|---|
| Any PS4 firmware with a compatible GoldHEN plugin loader, the required `libScePad.sprx` exports, and safe prologues | Candidate compatibility; needs hardware validation |
| Firmware with missing exports, changed ABI, or rejected prologues | Unsupported by this build; hooks are not installed |
| Firmware not supported by the installed GoldHEN build/exploit | Unsupported, regardless of this PRX |
| Firmware not tested on a physical console | Not verified |

The official GoldHEN v2.4b18 GitHub release lists support for 5.05, 6.71/6.72, 9.00, 9.60, 10.00/10.01, 10.50, 10.70/10.71, and 11.00. Other GoldHEN builds or community releases may cover additional versions; confirm the exact GoldHEN build before treating a firmware as supported.

## What CI proves

CI runs the host-side colour-engine tests, builds the plugin against pinned SDK inputs, checks that the resulting file has the expected PS4 SELF header, checks key embedded strings, and records a SHA-256 digest.

CI does **not** prove that a particular firmware's runtime exports and prologues are accepted, that the PRX can safely detour code while other game threads are executing, or that the lightbar works with every title/controller. Those require a physical PS4 validation matrix.

## Required hardware validation before broad release

For every firmware/GoldHEN combination claimed as supported, record:

1. Firmware version and exact GoldHEN build.
2. PS4 model and whether the target is a game process or system shell process.
3. Plugin load result and resolved Pad exports.
4. Which hooks were installed or safely rejected.
5. L1 + R1 + touchpad mode cycling.
6. Game-driven colour updates, reset behaviour, OFF passthrough, and multiple controller handling.
7. Game close, plugin unload, rest-mode transition, and recovery after a failed/unsupported hook.

Do not add a firmware to the verified list until those tests pass on hardware.
