# OrbisChroma Pro — hotkey and notification audit

## Scope

This update audits the current source design and adds diagnostics around the controller shortcut. It does not claim a verified PS4 runtime fix: the exact failure on a console cannot be proven from source alone without its runtime hook log and a hardware test.

## Confirmed findings and changes

### 1. The plugin could report success with no input hook

Previously, `InstallPadHooks()` returned success even if both `scePadRead` and `scePadReadState` detours failed. `plugin_load()` then logged a generic loaded message. In that state the lightbar setter could be active while the mode shortcut was impossible.

**Change:** the startup notification now reports whether `scePadRead`, `scePadReadState`, both, or neither input hook installed. The lightbar feature remains available if the optional input detours are rejected, but the status no longer describes the hotkey as ready.

### 2. There was no on-screen feedback

Previously, mode changes were only written to the GoldHEN debug log. The PRX did not send PS4 notifications, so the user had no on-screen confirmation that it loaded or that a mode changed.

**Change:** use `sceKernelSendNotificationRequest` with a project-local request structure matching the documented OpenOrbis ABI. The pinned build image does not expose the `OrbisNotificationRequest` type or enum even though the notification function import is present. The local structure uses fixed-width fields, is zero-initialized, bounds the message, and has compile-time checks for the `0xC30` size and `0x2D` message offset. The function is called through a stable `void*` ABI signature so the source does not depend on the optional SDK typedef.

Notifications cover startup state, first successful input polling, and mode changes. The input-poll notification is sent once per plugin load to avoid spamming the notification queue.

### 3. Failed hook installation had insufficient diagnostics

Previously, hook failures were reduced to generic messages. It was not possible to distinguish a missing symbol, inaccessible target memory, rejected prologue, SDK allocation failure, trampoline mismatch, or protection-restore failure.

**Change:** each hook installation reports the symbol and the specific failure reason in the GoldHEN debug log. The conservative relocation checks remain in place.

### 4. Shortcut mask needed to be locked down by tests

OpenOrbis defines L1 as `0x0400`, R1 as `0x0800`, and touchpad click as `0x100000`.

**Change:** the original L1 + R1 + touchpad combo is retained and extracted into a small contract helper. Host tests verify the exact mask and the missing-button cases. The shortcut has not been changed.

### 5. Pad-read success contract

OpenOrbis documents `scePadRead` and `scePadReadState` as returning zero on success and non-zero on failure. The Pad-read helper keeps that documented contract and rejects invalid requested counts outside the API's defined 64-entry maximum.

### 6. Pinned-toolchain compile regression from Actions runs #45 and #46

Both runs passed host tests, dependency setup, and the `create-fself` build. Both reached the PS4-target compile and failed because this source referenced SDK declarations that are not exposed by the pinned OpenOrbis image:

- `ORBIS_PAD_MAX_DATA_NUM` was not declared in that image. The project now uses the documented 64-entry (`0x40`) `scePadRead` capacity locally and checks the SDK macro against it when the macro is available.
- `OrbisNotificationRequest` and the unqualified `NotificationRequest` enum value were not declared. The project now carries a fixed-width local request structure matching the OpenOrbis ABI and calls the imported notification function through a stable function-pointer signature. Compile-time and host tests assert the required `0xC30` structure size and `0x2D` message offset.

The workflow itself was not the failing component; the failure occurred while compiling `source/main.cpp` in the PRX build step.

## Existing safety design retained

- Runtime symbol resolution is used instead of firmware-specific offsets.
- The pinned GoldHEN SDK detour does not relocate relative branches or RIP-relative memory operands; the prologue validator continues to reject those cases.
- Lightbar and hotkey state is tracked per controller handle.
- Callback draining is attempted before trampoline allocations are released during unload.

## Validation performed for this replacement

| Check | Result |
|---|---|
| Host sanitizer tests | Passed |
| Host syntax-only compile of `source/main.cpp` against legacy-API stubs | Passed (`make test`) |
| Shortcut mask contract tests | Covered by `make test` |
| Notification ABI layout assertions | Compile-time and runtime host checks in `notification_abi.h` and `make test` |
| Pinned OpenOrbis / GoldHEN cross-toolchain build | Must be confirmed by GitHub Actions; not claimed as passed here |
| PS4 12.50 + GoldHEN runtime test | Not run; requires the user's console |

## Remaining risks and evidence gaps

1. The exact reason the input detour did not activate on the user's PS4 remains unproven until the new startup status and per-hook debug messages are observed.
2. A detour can be correctly installed but not invoked if the game calls a different polling path or binds a different import. The one-time input-poll notification separates installation from callback execution.
3. A callback can run but never see all three bits in `OrbisPadData.buttons`; in that case the next diagnostic step is a safe button-state trace, not changing the shortcut speculatively.
4. The SDK writes target code while other process threads may be executing. Prologue validation does not make installation fully stop-the-world safe.
5. Unload has a callback-drain/grace mechanism but is not proven race-free for every firmware/runtime.
6. A successful CI build proves package integrity, not console compatibility.
7. This plug-in is not HDMI/framebuffer Ambilight; it only adapts game-requested controller lightbar colours.
