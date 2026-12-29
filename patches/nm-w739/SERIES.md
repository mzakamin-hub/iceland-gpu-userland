# Wave 7.39 NativeMetal A840 Patch Series (`nm-w739`)

Base: `GuangYiDing/NativeMetal` `opd2515` @ `5b5e2af214cdce7d382ed4331344dbbbca9658a6` (Mesa `1b7dfc3d56f45fedf0c2c76cf12c6804b3c45e49` + `patches/0003..0016`).

## Included Mesa `ir3`/`nir` Patches (`patches/nm-w739-mesa/`, from `yzddmr6/TurnipMetal` v1.1.0 `c84ebbe501`)
- `0017-nir-search-Keep-the-known-low-zero-bits-when-an-inst.patch` (`45a9f31ad4`) — avoid repeated loop-address lookups
- `0018-ir3-spill-Set-the-flags-of-values-within-a-live-in.patch` (`af1d4647f2`) — preserve flags inside spiller live-ins
- `0019-ir3-legalize-Keep-one-state-for-each-block.patch` (`7588e360fb`) — single block state in `ir3_legalize` (lower RAM + faster compile)
- `0020-ir3-postsched-Free-the-graph-of-a-block-with-the-blo.patch` (`9987c190b0`) — free postsched DAG per block (lower peak compiler RAM)
- `0021-ir3-legalize-Go-on-when-opt_jump-removed-a-block.patch` (`b5cd711358`) — avoid restarting `ir3_legalize` after `opt_jump`
- `0022-nir-copy_prop_vars-Skip-unrelated-arrays-at-barriers.patch` (`43e672916f`) — keep unrelated private copies across device fences

## Included NativeMetal Patches (`patches/nm-w739/`)
- `01-pr149-metal-plan-hoist-clean.patch` (`UniXNU/NativeMetal` PR #149 `fbb7a7d2ca`) — O(1) pass hoist first-slot table + narrow Clean-state cache maintenance
- `02-idle-power-lazy-pvtmem.patch` (`UniXNU/NativeMetal` `ec10d1b610`) — lazy-allocate compute `PVT_MEM` BO on first dispatch
- `03-pr143-bo-pool-env.patch` (`UniXNU/NativeMetal` PR #143 `8fd45e394b`) — opt-in env overrides for owned BO pool limits
- `04-pr153-ubo-spec-clone.patch` (`UniXNU/NativeMetal` PR #153 `044b9cec85`) — preserve UBO specialization metadata when cloning cached functions
- `05-pr146-private-linear-copy.patch` (`UniXNU/NativeMetal` PR #146 `cab15121ee`) — unaligned private linear sub-rect copy via existing `_stagedTiledCopyFromTexture`
- `06-pr152-air-mem-cache.patch` (`UniXNU/NativeMetal` PR #152 `a8456beef2` + `3c6ed94163`) — bounded 512-entry / 16 MiB in-memory `NMV2AirMemCache` IR3 LRU for sandboxed processes
- `07-pr141-drop-ubwc4-memset.patch` (`UniXNU/NativeMetal` PR #141 `d23c507a01`) — drop redundant full-BO `memset` before `reset_ubwc_flag_plane_mip` (verified backend writes flags + zeroes pixels)

## Verified Already Present in `5b5e2af2`
- `UniXNU/NativeMetal` PR #121 (`33e3513683`, `simdgroup_matrix` element arithmetic)
- `UniXNU/NativeMetal` `be48ddb5d1` (schemeless `metallib` URL handling in `newLibraryWithURL:`)
- `has_early_preamble` on Adreno 840 (`a8xx_gen2`)
- Hardware bicubic sampler support

## Audited & Skipped (Hardware / Architecture / Coupling)
- `GuangYiDing/NativeMetal` PR #1 (Hexagon NPU MatMul offload): requires matching Hexagon CDSP FastRPC kernel driver + NPU daemon
- `yzddmr6/TurnipMetal` `5a74bacf` (10-bit scanout): requires paired kernel DPU `SRC_FORMAT` bit 14 change
- `yzddmr6/TurnipMetal` `0061` (`nir_range_analysis`) & `0063` (`ir3_spill` free): context diverged on Mesa `1b7dfc3d` + `0009`
- `UniXNU/NativeMetal` PR #155 (`ec29141aa4`): A740 (`pm4-a740`) only; not `pm4-a8xx`
- `UniXNU/NativeMetal` PR #141 `cpmem-no-uche-dirty` / `event-signal-no-wfi`: `pm4-a8xx` uses explicit gen8 dirty model (`cache_clean_only` already present)
- `UniXNU/NativeMetal` PR #141 `1e166ec1b4`: 16 GB UMA pool cap (kept 12 GB-safe pool caps for Pad 4 `11.03 GiB` usable)
- `UniXNU/NativeMetal` `#148` (A732), `#147`/`#142` (A740), `#134` (A740/750 `ir3_nosalu`), `#139` (iOS WebKit)
