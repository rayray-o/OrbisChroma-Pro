# OrbisChroma Pro — source and Run #17 artifact audit

Audit baseline: repository commit `a97980b66bb79c6ab491a41001cd7a133f73d51d`, GitHub Actions run #17, artifact `OrbisChromaPro-17-1`.

## Baseline artifact inspection

The run #17 artifact was downloaded and its contained `OrbisChromaPro.prx` was inspected. The binary is a PS4 SELF/library package, not a plain ELF file. Its first four bytes match the SELF header used by the successful run, it contains the expected product and Pad-library strings, and its SHA-256 is:

`5b092c9958a448ccc998906356d27ba54ccc3601c85107c8401ed1cda383c2ea`

The size is 25,056 bytes. This establishes that the artifact is structurally consistent with the successful CI output; it does not establish that GoldHEN can load it or that the hooks work on a console.

## Confirmed source issues

### 1. `scePadRead` success handling was incorrect

The original hook processed samples only when `scePadRead` returned a positive value and then treated that value as the sample count. OpenOrbis documents zero as success and a non-zero value as failure. Therefore, the documented successful path never processed any input samples through that hook.

**Correction:** the replacement treats zero as success and processes the requested sample capacity after validating it. The return contract is isolated in a small helper and covered by host tests.

### 2. Controller state was shared across all handles

The original implementation shared native colour, smoothing output, last LED tick, and hotkey state globally. One controller could overwrite or throttle another controller's state.

**Correction:** the replacement stores those values per controller handle, adds a close hook when its prologue is safe, and uses a bounded state table. When the table is exhausted, new handles fall back to native game behaviour instead of corrupting another controller's state.

### 3. OFF mode could leave stale native colour state

The original code captured the game's requested colour before forwarding calls in OFF mode. The replacement initially needed to preserve this behaviour explicitly while changing the state model.

**Correction:** the replacement continues recording the latest native game request during OFF mode. Cycling back to an enhancement mode starts from the latest request, not a stale colour.

### 4. The pinned SDK detour engine does not relocate copied instructions

The pinned GoldHEN SDK's x64 detour copies the target prologue into a trampoline. It does not rewrite relative branches or RIP-relative memory operands after moving those instructions. Those copied instructions can refer to the wrong address.

**Correction:** the replacement decodes the instructions before patching and refuses a target prologue containing relative control-flow instructions, RIP-relative operands, invalid instructions, an oversized patch range, or a patch that crosses the executable region. An unsafe hook is skipped; the required lightbar hook must pass validation before initialization succeeds.

### 5. Unload did not track active callbacks

The original cleanup restored code and immediately unmapped trampoline storage. A callback already executing could still be using that memory.

**Correction:** the replacement counts callbacks, restores detours before releasing their storage, waits for callbacks to drain, and adds a short grace interval. If callbacks do not drain in time, it retains trampoline allocations rather than freeing them while they are visibly active.

## Additional engineering improvements

- The colour math was separated into a header that can be tested on a normal host compiler.
- Host tests cover RGB/HSV round-trips, packing, enhancement bounds, gamma monotonicity, idle colour behaviour, near-black detection, and the `scePadRead` return contract.
- CI now runs those tests with AddressSanitizer and UndefinedBehaviorSanitizer before attempting the PS4 build.
- CI performs a structural check of the generated PS4 SELF, records a SHA-256, and publishes a release bundle with the PRX, compatibility notes, and checksum.
- The compatibility notes distinguish runtime symbol compatibility from actual hardware verification.

## Remaining risks and evidence gaps

1. **No physical PS4 test has been performed for this replacement.** The new source has passed host-side tests and a host syntax-only compile against API stubs, but it has not yet been built by the pinned OpenOrbis/GoldHEN toolchain in this environment.
2. **Thread-safe installation is not fully solved.** The SDK detour engine writes the target function while other process threads may be executing it. Prologue validation avoids known relocation hazards but does not stop the other threads. Reliable stop-the-world patching needs a firmware-validated thread-suspension strategy or a different hook mechanism.
3. **Unload cannot be claimed universally race-free.** A callback could have branched to the plugin but not yet entered its callback counter when the unload path begins. The grace period reduces that window but is not a formal guarantee. Validate plugin unload on hardware, and prefer process-lifecycle teardown over live unload during game execution.
4. **Firmware compatibility remains conditional.** No fixed firmware offsets are used, but each firmware/GoldHEN combination must expose compatible Pad functions and safe prologues. The firmware list supported by GoldHEN is not automatically the plugin's verified support list.
5. **Screen/HDMI Ambilight is not implemented.** This code only adapts colours requested by games through the Pad API.

## Run #29 cross-compilation regression correction

The first replacement attempt omitted two BSD compatibility typedefs that were present in the known-good Run #17 source. The pinned OpenOrbis headers reference `u_short` and `u_int`, while this toolchain configuration does not expose those aliases through `<sys/types.h>`. The replacement `source/main.cpp` now declares `u_short` and `u_int` immediately after `<sys/types.h>` and before any `<orbis/...>` headers, matching the successful baseline's compatibility arrangement.

The host-side sanitizer test suite was rerun after this correction and passed. The PS4 cross-toolchain build has **not** yet been rerun, so this corrects the exact compiler diagnostic observed in Run #29 but does not establish that the complete PRX build now succeeds.

## Validation status of this replacement ZIP

| Check | Result |
|---|---|
| Host colour and Pad-read contract tests after Run #29 correction | Passed |
| Host syntax-only compile using API stubs | Passed |
| Run #17 baseline PRX structural inspection | Passed |
| New replacement cross-toolchain build after Run #29 correction | Not yet rerun; GitHub Actions must confirm |
| New replacement on-console load and runtime tests | Not run |

Do not replace the baseline PRX with a claim that it contains these fixes. A new PRX must be generated from this replacement source by the pinned GitHub Actions build and then tested on a PS4.
