# Licence basis of the NativeMetal-derived material

This note records why the patch series under `patches/nativemetal-nm/` and the `nm` job of
`.github/workflows/nm.yml` may be published here. Attribution and the MIT text: `NOTICE`.

## Why a patch series and not a vendored tree

The job fetches UniXNU/NativeMetal at its public commit `b17c4b77bed15a6de105e2e8712ad1bd095e19e8` and applies
`patches/nativemetal-nm/0001-0017` with `git am`, as this repository already does for Mesa and AdrenoMetal
(fixed public commits plus patches). This repository therefore carries only the changes (18 patches: 0001-0017 and 0016b), not the 194
upstream files, and none of the upstream files that have no licence marking. Patches 0009-0011 (gen8 descriptors and
emitter fixes, the A840 live route, the ObjC A840 path) add only files with an SPDX MIT line and change files already
in the series or carrying an SPDX MIT line / an MIT crate licence; register and packet facts in them are cited from
Mesa / Turnip (MIT), and they reuse Elden's MIT `pm4-a830` packers already carried by patch 0001.

Patches 0012-0016 change 12 files and add 1; every one of the 13 carries an SPDX MIT line, so the table of files
without an SPDX line below is unchanged:

| Patch | What | Files | Mesa / Turnip fact it follows (named in comments, no text copied) |
|---|---|---|---|
| 0012 | gen8 cleans UCHE with CACHE_CLEAN, and before a CP read | `cpp/pm4-a740/src/emitter.cpp`, `ib_writer.cpp` | the event Turnip emits for the same barrier on this chip |
| 0013 | CP_WAIT_FOR_ME before CP_MEMCPY | `cpp/pm4-a740/src/emitter.cpp` | packet ordering, measured on the device |
| 0014 | trim the shared VS + FS const file | `cpp/air-to-nir/` (5 files), `objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm` | `ir3_trim_constlen`, `key.safe_constlen` |
| 0015 | accept ir3 branchstack 64, name the refusing check | `cpp/pm4-a740/` (5 files), `cpp/pm4-a8xx/tests/a8xx_pipe_limits_test.cpp` (new) | `ir3_shader_branchstack_hw` (maximum 64, 7-bit field) |
| 0016 | the host test compares the gen8 texture descriptor at its own words (test only) | `objc/NativeAdrenoMetalV2/tests/nmv2_objc_runtime_test.mm` | `a8xx_descriptors.xml`: the VA is words 0 / 1 of `A8XX_TEX_MEMOBJ` |

Patch 0016b (r7's staging pool check follows the texture's layout) changes one file and adds none:
`objc/NativeAdrenoMetalV2/tests/nmv2_objc_runtime_test.mm` (SPDX MIT line). It is applied after 0016 and before
0017; it and 0016 change different places of that file, so either order of the two applies. It follows no Mesa /
Turnip fact: it states what our own driver does on gen8 (no UBWC, so no staging BO for a linear target).

Patch 0017 (the GPU status poll after a failed or timed-out wait, with its tests) changes four files and adds none:
`objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`, `NativeMetalV2FFI.h` and `tests/nmv2_objc_runtime_test.mm` (each
with an SPDX MIT line) and `rust/native-metal-v2-ffi/src/lib.rs` (no SPDX line; its crate declares
`license.workspace = true`, MIT). It follows no Mesa / Turnip fact: it reads the status record our own kernel
answers. The table of files without an SPDX line below is unchanged.

The number 0012 was first used on 5 Dec 2026 for a patch that built the bundle without the real-time executors. That
patch was withdrawn the same day (see ChangeWord below); the number now names the UCHE clean patch.

## UniXNU/NativeMetal at b17c4b77be

- No `LICENSE` file in the repository.
- 62 `SPDX-License-Identifier: MIT` lines (61 `MIT`, 1 `MIT.`), one per file, in the C/C++/ObjC sources and headers.
- `Cargo.toml` `[workspace.package] license = "MIT"`; every workspace crate declares `license.workspace = true`,
  except `schema/rust`, which declares `license = "MIT"` itself. The Rust sources of those crates carry no SPDX
  line; their licence comes from their crate manifest.
- Taken: files with an SPDX MIT line, and the Rust sources of the MIT crates above.
- Never taken: files with neither (README files, Python tools, JSON manifests, `linux-busybox/`, the `.ir3.bin`
  test assets), and `gpu-debug-harness` (0 paths in the pinned tree, 0 in the series).
- The build reads the following unmarked upstream files without this repository carrying them: `Cargo.toml` /
  `Cargo.lock` / the crate manifests (the licence declarations themselves) and `.cargo/config.toml` (a linker
  setting for `aarch64-unknown-linux-musl`, unused on macOS).
- Mesa's register headers under `cpp/pm4-a740/third_party/mesa-registers/generated/` are generated from Mesa's
  freedreno register database (MIT, Mesa commit `85fda3b36405`).

## UniXNU-Elden at f1609a8417

`LICENSES/SUBSYSTEM-LICENSES.md` lines 32-33:

- `gpu-metal/native-metal-a830/`: **MIT** (the A830 / gen8 delta against NativeMetal: `a8xx_*` Mesa headers,
  Mesa `85fda3b36405` patches, `air-to-nir` A830 support, `pm4-a830`).
- `gpu-metal/mesa-patches/`: **MIT**.

`drivers/adreno830/` is MIT except the files listed at line 10 as BSD-2-Clause-Patent; the series only cites A830
register facts from its MIT files (`A830Regs.h`, `Adreno830Start.cpp`) in comments.

Never taken: `gpu-metal/adreno-metal/` and `gpu-metal/adreno-metal-v2/` (their `metal2vulkan` patches are
GPL-2.0-or-later OR LGPL-3.0-or-later, line 30-31), and Elden's patch `0001-freedreno-a830-QCTDD10982019-...`.

## Files in the series without an SPDX line

| File | Basis |
|---|---|
| `cpp/pm4-a740/third_party/mesa-registers/generated/a8xx_descriptors.xml.h` | Elden native-metal-a830 (MIT); generated from Mesa (MIT) |
| `cpp/pm4-a740/third_party/mesa-registers/generated/a8xx_enums.xml.h` | same |
| `patches/0002-ir3-array-to-ssa-follow-chained-removed-phis.patch` | Elden native-metal-a830 (MIT); a patch to Mesa (MIT) |
| `patches/0003-ir3-nir-opt-preamble-promote-load-global.patch` | same |
| `patches/0004-darwin-host-freedreno-tools-build.patch` | same |
| `rust/backend-linux-msm/src/lib.rs` | crate `backend-linux-msm`, Cargo `license` MIT |
| `rust/backend-xnu-adreno/src/chip.rs`, `lib.rs`, `transport.rs` | crate `backend-xnu-adreno`, Cargo MIT (`chip.rs` started as Elden native-metal-a830, MIT) |
| `rust/metal-plan/src/layout.rs`, `lib.rs` | crate `metal-plan`, Cargo MIT |
| `rust/metal-plan/examples/emit_*.rs` (7 files, `emit_cp_packets_batch.rs` new) | crate `metal-plan`, Cargo MIT |
| `rust/native-metal-v2-ffi/src/lib.rs` | crate `native-metal-v2-ffi`, Cargo MIT |
| `schema/rust/src/resource.rs` | crate `native-metal-schema`, Cargo `license = "MIT"` |

## ChangeWord (from ios-on-switch-lmao, in NativeMetal b17c4b77be)

- NativeMetal's `ChangeWord` (`objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm`, used by `RealtimeExecutor`) says it is
  adapted from `drivers/TegraGM20BMetal/word_wait.h` of brunostjohn/ios-on-switch-lmao, commit `2f29f78ff`.
- That file's first line is `// SPDX-License-Identifier: MIT` (at `2f29f78ff` and at the default branch).
- The repository's root `LICENSE` is GPL-2.0, and its `NOTICE` says the project's own code is GPL-2.0-only and that
  other files keep the licences their file headers state.
- Basis taken (owner decision, 5 Dec 2026): the file's own SPDX MIT line, the per-file statement of its author. The
  code is built from upstream NativeMetal at the pin; this repository carries none of its text. Credit: `NOTICE` item 4.
- If the author states otherwise, the bundle is rebuilt without the executors (an off switch as in the first,
  withdrawn patch 0012) until the owner decides.

## Left out of the series (present on the source branch, not published)

| File | Why |
|---|---|
| `tools/run_objc_tests.py` | NativeMetal file with no SPDX line, not in a crate (the change was one comment). The job uses `scripts/nm-objc-tests.sh` instead. |
| `tools/verify_mesa_pin.py` | NativeMetal file with no SPDX line, not in a crate; not used by the job |
| `manifests/mesa_pin.json` | same |
| `tools/build_mesa_host.py` | Elden (MIT) but unmarked and not used by the job |
| `cpp/air-to-nir/tools/run_a830_air_tests.py` | same |
| `cpp/pm4-a830/tools/run_pm4_a830_tests.py` | same |
| `cpp/pm4-a830/README.md` | same (documentation) |
| `cpp/pm4-a740/third_party/mesa-registers/generated/a8xx_perfcntrs.xml.h` | Elden/Mesa (MIT), unmarked and included by nothing |

If upstream NativeMetal ever states a licence other than MIT, publishing stops until the owner decides.
