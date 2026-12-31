# Wave 7.46a NativeMetal Patch Series (on `GuangYiDing/NativeMetal` `342da753`)

- **Carried cleanly from `nm-w739`:** `01-pr149-metal-plan-hoist-clean`, `02-idle-power-lazy-pvtmem`, `03-pr143-bo-pool-env`, `05-pr146-private-linear-copy`.
- **Already merged in `342da753`:** `04-pr153-ubo-spec-clone`, `08-clone-compiled-function-missing-ivars` (except `_binningVariant` / `_binningVariantAttempted`, restored by `08-clone-binning-variant-ivars.patch`), `09-buffer-binding-encoder-indirect-gate`, `10-pool-reinit-zero-full-bo`.
- **Dropped / superseded:** `06-pr152-air-mem-cache` (superseded by upstream `2ff51c48` `air-v3 + pso-v1` persistent disk caches), `07-pr141-drop-ubwc4-memset` (kept safe full-BO zeroing with `pool_reinit`).
- **Mesa patches (`nm-w746-mesa/0018..0024`):** TurnipMetal v1.1.0 ir3/nir patches renumbered `+1` to avoid colliding with `342da753`'s built-in `patches/0017-ir3-no-salu-unfusing-loop-fmad.patch`.
- **Added for Wave 7.46a:** `09-airr-void-return-type.patch` — restores Apple Metal private `MTLDataTypeVoid` (`61u`) for explicit `0x1001` or omitted AIRR signature return type in `cpp/air-to-nir/src/airr_reflection.hpp` (matches upstream `2ff51c48` behavior for CoreImage `CIKernel` and void-returning `[[stitchable]]` functions).
