# iceland GPU userland (macOS 27, arm64e)

Stage S11 of the OnePlus Pad 4 (`iceland`, SM8850) macOS port, route B (owner decision, 12 Nov): build UniXNU's macOS
GPU userland on GitHub's disposable Mac, because that is the only legal way for us to use Apple's macOS SDK.

This repository holds **build definitions and small sources of ours only**: the workflows, the pins, the
preparation/capture scripts, and our own code that those workflows compile (`userland/`, `shaders/`, `tools/`). It does not
hold, and must never hold:

- Apple-derived material of any kind: no IPSW parts, kernelcache, kexts, prelinked collection, corecrypto, Apple SDK
  files, trust caches, Data seeds or root policies;
- firmware blobs (the GPU firmware is fetched from its own public repository by UniXNU's scripts, pinned by SHA-256);
- keys, the owner key, identity headers or personal data.

Every source is fetched at build time from its public repository, at an exact commit (`pins/inputs.json`), and verified
with `git rev-parse HEAD` before anything is built (`scripts/verify-pins.py`).

Our own patches are few, each hash-pinned in `pins/inputs.json`, re-checked on every run, and either ours or a change to an
MIT upstream file under that file's licence. Each file's header says why it exists and where the finding came from.

| Patch | Applies to | Why |
|---|---|---|
| `adrenoprobed-macos-gate.patch` | AdrenoMetal | the probe daemon matched only iPadOS' `IOAcceleratorES`; on macOS it matches `AGXAccelerator` |
| `adrenometal-turnip-smoke-macos-service.patch` | AdrenoMetal | the daemon's Turnip phase defaulted `TU_DARWIN_SERVICE` to `IOAcceleratorES`; macOS: `AGXAccelerator` |
| `adrenometal-mac-gpu-profile.patch` | AdrenoMetal | ours (facts from macos-uke and SnapMetal), with boot-arg `agx-mac-profile=1` only: a Mac GPU of no Apple family (Common1-3, Mac2; featureProfile 10001), no function pointers, dynamic libraries, SIMD-group, tile, image-block or memoryless features, linear rows of 64 bytes or more, IOSurface and read-only linear alignment 16; framebuffer fetch stays the runtime's answer (yes on Turnip: without it Core Animation drew round shapes as diamonds and materials dark), and boot-arg `agx-mac-fetch=0` answers NO again with Core Animation's `CA_DISABLE_GENERIC_SHADERS` |
| `adrenometal-half-each-operation.patch` | AdrenoMetal | ours (fact from upstream ce37cbc and ce8986f, MIT), macOS only: with boot-arg `agx-half-each=1` the translator states every `half` operation in `float` with its conversion (`HalfChainPolicy::EachOperation`) instead of leaving it to the GPU's 16-bit registers; a comparison switch, off by default |
| `adrenometal-source-compile-frameworks.patch` | AdrenoMetal | ours: a runtime MSL compile (`newLibraryWithSource:`) gets `-F/System/Library/Frameworks`, Core Image's headers directory and the caller's own `additionalCompilerArguments`/`compilerArguments` where its options carry them (Photo Booth's Core Image kernels `#include` `CIKernelMetalLib.h`), and the source-compile failure line logs the whole diagnostic (2000 characters, was 300) |
| `adrenometal-cikl-args-reflection.patch` | AdrenoMetal | UniXNU-piano frontend 0009 + 0010 (MIT, Leo Zhang) ported, with piano's `AirSignature.h`: Core Image's `additionalCompilerArguments` taken as one tokenized NSString (appended unquoted; the NSArray case stays) and `NBFunction` `returnType` / `arguments` answered from the function's own AIR, so Photo Booth's CIKL kernels build; boot-arg `agx-cikl=<bits>` (1 arguments, 2 reflection, default 3, `0` = as before). Also boot-arg `agx-surface64=1` (off by default): `iosurfaceTextureAlignmentBytes` 64 instead of 16 |
| `adrenometal-gpu3-bundle.patch` | AdrenoMetal | the GPU add-on bundle (iceland GPUADD + GPU2 + PBV + CHG agx-cbwait + GPU3), ten boot-arg words, each off by default (absent = the frontend as before): GPUADD's `agx-scan-deadline=<ms>` (after andyli386/AdrenoMetal 38ca095b, MIT), `agx-present-sync=1` (ours, after the facts of GIT-LINCC nx789j trial-121) and `agx-bindcache=1` (coreycusick/ios-guacamole 84d74250, MIT); `m2v-surface-use-cmdbuf=1` the render server counts an IOSurface in use per in-flight command buffer that owns one of its textures, not per texture lifetime (UniXNU/AdrenoMetal 397283c0, MIT; `agx-usecount=cb` is the same switch now); `agx-cbsched=1` a failed command buffer runs its scheduled handlers before its completed ones, and a handler added after its kind was delivered runs at once (UniXNU/AdrenoMetal e14b5d02, MIT); PBV's `agx-cishaderwrite=1` a texture made with MTLTextureUsageUnknown answers `usage` with the usages its image was made with (read, render target and pixel-format view, and shader write for the single-sample colour formats the device stores directly) instead of 0, as breezeczz/UniXNU-caihong 9977d5de NativeAdrenoMetalV2.mm does (BSD-2-Clause-Patent): Core Image's CIRenderDestination refuses a destination texture without MTLTextureUsageShaderWrite; CHG's `agx-cbwait=1` a command buffer's waits (waitUntilScheduled / waitUntilCompleted, agx-present-sync's) wait for its own submission on the encoding thread, not for every batch queued (breezeczz/UniXNU-caihong 9977d5de opd2404-command-buffer-wait.patch, BSD-2-Clause-Patent; CHG's other two switches are not taken); GPU3's `agx-set=1` turns on `agx-usecount=cb`, `agx-present-sync=1`, `agx-bindcache=1`, `agx-cbsched=1` and `agx-cbwait=1` in one word unless a word of their own is on the line (any value: `agx-cbwait=0` turns that one off) or in the environment; `agx-cishaderwrite` is not in the set; GPU3: a command buffer's scheduling, completion, handler lists, user dictionary and agx-cbwait's submission group take a private lock, never the object's monitor, so a client holding `@synchronized(commandBuffer)` across its wait no longer deadlocks the runtime's scheduled / completed callbacks (UniXNU/AdrenoMetal #79, Allenwdk 545f65bf, MIT; no switch: lock-only); `m2v-discard-uncommitted=1` a command buffer enqueued and released without a commit gives its runtime queue place back (UniXNU/AdrenoMetal #80, MIT, with `adrenometal-m2v-discard-uncommitted.patch`) |
| `adrenometal-m2v-discard-uncommitted.patch` | AdrenoMetal | iceland GPU3: the bridge's `nmb_command_buffer_discard_uncommitted` (NativeMetalObjects.rs / .h) and UniXNU/AdrenoMetal #80's runtime patch `bridge/patches/0090-discard-uncommitted-queue-reservations.patch` (Allenwdk, MIT; byte for byte): the runtime FIFO gives an enqueued, uncommitted command buffer's place back when its last frontend handle goes; committed work and handlers are left alone. Called only with `m2v-discard-uncommitted=1` |
| `unixnu-bridge-runtime-0090.patch` | UniXNU | iceland GPU3: `scripts/build-adreno-metal-bridge.py` applies 0090 to the pinned metal2vulkan before the bridge build (the list is empty at the pin; the M5.0 variant's `unixnu-bridge-runtime-patches-332.patch` is the same mechanism). The translator tree changes, so the runtime id that keys the shader cache changes once |
| `adrenometal-texture-transfer-block-rows.patch` | AdrenoMetal | Thxsry/unixnu-elden dd5b19bf (MIT) ported: a CPU `replaceRegion` / `getBytes` of a block-compressed texture hands the bridge a length in rows of blocks, ending at the region's last byte as the runtime's copy check counts it (it was bytesPerRow x the texel rows: past the caller's buffer for BC / ETC2 / EAC / ASTC, and 0 for one block row with bytesPerRow 0); formats without blocks as before. With elden's `TextureTransferLayout.h` and unit test (byte for byte), its runner (BSD-2-Clause-Patent) and our A840 block-format cases; one os_log line per process at the first block-compressed transfer |
| `adrenometal-shader-cache-settle.patch` | AdrenoMetal | iceland SC3, Shader Cache on macOS: the worker keeps its refusals (`prime-refused2`, as iPadOS already did; every macOS pass retried all of them, 2-3 min of a core per boot, and never ended complete) and records as not primable (`prime-na2`, `na=` in `prime.log`, `unprimable` in the state) what the primer cannot answer: a tile function on a device without an Apple GPU family, ray tracing on a device without it, a function that needs its client's function constants, a call to a linked function its library does not define. A pass that ran to its end is `settled` for the cache build and `kern.osversion` (the add-on's boot job then leaves it alone). Compute `[[stage_in]]` kernels get canonical stage inputs, and colour attachments past 0 that a fragment writes get attachment 0's format. The worker runs at background QoS from its start and waits while the HID idle time is under `NATIVE_METAL_PRIME_IDLE_MS` (3000; 0 = off) |
| `adrenometal-fail-signal.patch` | AdrenoMetal | iceland NM1, boot-arg `agx-failsignal=1` (`NATIVE_METAL_FAILSIGNAL=1`; off when absent, not in `agx-set`): a command buffer the frontend refuses (an encode refusal, a refused native presentation, a failed commit) still signals the events it encoded with `encodeSignalEvent:value:`. Its own runtime command buffer is discarded uncommitted, so those signals never came: a later `encodeWaitForEvent:` of that value held its queue, and `waitUntilSignaledValue:` / `notifyListener:` elsewhere waited out their timeouts. The signals go in a fresh runtime command buffer on the same queue, committed in the refused one's `-submit` (its place in the queue's order; the runtime never lowers an event value); nothing the refused one encoded runs and it still completes with its error. As Metal does for a failed command buffer, after UniXNU/NativeMetal 0db20450 (PR #8, MIT by SPDX header), re-cut for this frontend with no code of it. Off: one os_log line at the 1st, 64th and every 1024th refused command buffer that encoded signals; on: the same counts for the signals sent |
| `adrenometal-xp-shared-event.patch` | AdrenoMetal | iceland NM2, boot-arg `agx-xpevent=1` (`NATIVE_METAL_XPEVENT=1`; off when absent, not in `agx-set`): a shared event crosses processes. `newSharedEventHandle` answered nil and the device had no `newSharedEventWithHandle:` / `newSharedEventWithMachPort:` (Core Animation sends both, and `eventPort`). With the word a shared event gets a mirror, an `IOSurfaceSharedEvent` (the kernel event MiniIOSurface already serves), made at its first handle, and an imported handle or port is a new runtime shared event with that kernel event as its mirror; the mirror follows the runtime event both ways as values only (out: host sets at once, encoded signals when the runtime reaches them; in: values this process waits for, through one `IOSurfaceSharedEventListener` per process). The import methods and two encode hooks are installed only with the word. After UniXNU/NativeMetal 87877edc `NMV2SharedEvent` and its device's import methods, and PR #27 93e1dec9 (listener reuse); MIT by SPDX header, see `NOTICE`. One os_log line per process at the install and at the first handle / import / refusal, then every 1024th |
| `adrenometal-compositor-worker-qos.patch` | AdrenoMetal | iceland KIT3 G-1, no switch (upstream merged it ungated; the hook is installed in the render server only): UniXNU/AdrenoMetal #84 (Allenwdk, merge bfb49d4e, MIT by SPDX header and LICENSE). The render server opens its device with `nmb_device_open_with_worker_start` (the bridge's NativeMetalObjects.rs / .h and NativeMetalBridge.rs as #84), so each of the runtime's four device workers (submit, completion, pool allocation, retirement) sets user-interactive QoS before it reports ready, and once the encoding thread has adopted its reference's policy the workers get that policy too (#84's `RenderWorkerScheduling.h` byte for byte: at most four thread rights, a failed application retried). The encoding thread also takes a real-time reference's Mach time-constraint policy (UniXNU/AdrenoMetal 5f806366, M4.7 Switch S1), which `adrenometal-render-server-thread-policy.patch`'s pthread path left as it was; G-1's lines sit clear of that patch's hunks. Other processes open the device as before. Carries #84's runtime patch `bridge/patches/0096-consumer-worker-start.patch` re-cut for metal2vulkan 87a869f7 + 0090 (`DeviceOptions.worker_start`; #84's rustfmt-only hunk dropped, its test module at the file's end) and its host test `bridge/render_worker_scheduling_host.cpp`. The translator tree changes, so the runtime id that keys the shader cache changes once |
| `unixnu-bridge-runtime-0096.patch` | UniXNU | iceland KIT3 G-1, as UniXNU #346 (Allenwdk, merge 204b543f, BSD-2-Clause-Patent) lists it: `scripts/build-adreno-metal-bridge.py` applies 0096 after 0090, added as `PATCHES += [...]` after the list so that `unixnu-bridge-runtime-0090.patch` still reverse-applies alone (verify-pins). `build-shader-tools.sh` reads only the bracketed list, so the shader check's translator stays pin + 0090 (0096 only adds the runtime's worker-start hook) |
| `mesa-iceland-2-ir3-round-default.patch` | Mesa, after UniXNU's record | `cov` rounds to nearest even when no rounding mode is declared (it truncated) |
| `mesa-iceland-4-macos-service.patch` | Mesa, after UniXNU's record | Turnip's own default service on macOS is `AGXAccelerator` |
| `mesa-iceland-5-dsb-submit.patch` | Mesa, after UniXNU's record | `dsb sy` before every Submit and at the end of `vkEndCommandBuffer` |
| `mesa-iceland-7-turnip-skip-invisible-tiles-and-clip-render-area.patch` | Mesa, after UniXNU's record | UniXNU #306's patch byte for byte (MIT): a GMEM tile with no visible view is skipped; a single-subpass LOAD+STORE pass's render area is clipped to its draw scissors (GMEM-aligned) |
| `mesa-iceland-8-tileskip-switch.patch` | Mesa, after mesa-iceland-7 | one switch for both halves of mesa-iceland-7: `ICE_TU_TILESKIP=0` in a client's environment, else boot-arg `icetileskip=0` for every process; default on |
| `mesa-iceland-13-fence-watcher-qos.patch` | Mesa, after mesa-iceland-8 | iceland KIT3 G-1: UniXNU #346's `patches/mesa/turnip-darwin-fence-watcher-qos.patch` byte for byte (UniXNU 9051705b, BSD-2-Clause-Patent; the file it changes, `tu_knl_darwin.cc`, is MIT by SPDX header): the Darwin fence watcher thread starts at its requesting thread's QoS class and relative priority instead of the default; no switch, as upstream. Turnip's source id changes, so its LC_UUID and the shader caches it keys change once |

Six patches are retired at AdrenoMetal main `8c7f950` (R2507, 17 Nov 2026) because upstream now carries them, and their
files are gone from `patches/`: `function-lookup-errors` (6d4a3f3), `universal-library-entries` (99da261 + 0e018dc),
`ci-mps` (19d6bcf, verbatim), `recovered-object-restart` (adddc7b) and `gpu-prime-switch` (c890147, whose `gpu-prime=0`
has nothing to switch off on macOS any more: R2507 puts the primer under `#if !TARGET_OS_OSX`), plus
`mesa-iceland-1-bo-finish-order`, whose fix is UniXNU's own record patch `turnip-darwin-bo-finish-clears-under-lock.patch`
now (it zeroes the freed BO's slot inside the retire lock too).

The Mesa patches are appended to UniXNU's own record (`scripts/data/adreno-compiler-inputs.json`) in the checkout, so
UniXNU's build guard (`scripts/mesa_patch_identity.py`) checks them with the rest. Not carried, on purpose:
`mesa-iceland-3` (no CPU wait on an already-fenced sync): UniXNU's `darwin_queue_submit` already waits only for syncs that
no submission has resolved yet. No `gpu_id` special case for the A840: Mesa `85fda3b`'s table matches chip `0x44050a31` by
its `0xffff44050A31` entry ("Adreno (TM) 840", fuse-id wildcard) whatever `gpu_id` the back end decodes.

The compile fix this repository carried for AdrenoMetal `c1351337` (`adrenometal-pinned-source-build.patch`) is gone:
`73d582f` has both defects fixed upstream, and so does `8c7f950`.

## What it builds

Pinned sources: UniXNU `429d337` (main, 17 Nov 2026) with `AdrenoMetal` `8c7f950` (R2507), `Adreno740` `1c9029b`,
`GopFramebuffer`, `AdrenoPM4` and `AdrenoFirmware`; the Mesa mirror at `85fda3b` plus UniXNU's 24 recorded patches and our
three; the metal2vulkan bridge at `46e7cc96` plus the bridge patch `build-adreno-metal-bridge.py` applies at that pin
(`0063-main-optimizations-on-development-46e7cc96.patch`).

1. `python3 scripts/build-turnip-darwin.py --target macos27` — Mesa's freedreno Vulkan driver (Turnip) with UniXNU's
   Darwin kernel backend, `arm64e-apple-macos27.0`.
2. `python3 scripts/build-adreno-metal-plugin.py --target macos27 --no-replay` — the Metal plugin bundle
   (`NativeAdrenoMetal.bundle`, macOS `Contents/` layout) and the `adrenoprobed` probe daemon, both ad-hoc signed with
   4 KiB pages by Apple's own `codesign`. At `8c7f950` the same script also builds `Shader Cache.app` (its worker and
   its LaunchServices registration helper) into that output directory and writes `shader-cache-trust.json`; it is **not**
   packed into our boot add-on yet: the app's entries go to `Applications/`, which the kernel's addon mount writes below
   `/private/var/ngpu` until the XNU hunk `macos-addon-applications.patch` (UniXNU, 17 Nov: `bsd/kern/kern_exec.c`
   maps `Applications/` to the Data volume's `/Applications` and keeps GPU bundle protection on `GPUBundles/` alone) is in
   our kernel, and its three CDHashes must first join the owner trust module.


Both scripts are UniXNU's, run unmodified. `--no-replay` only skips `gen-turnip-replay.py`, which captures a host
simulation's first submission; the plugin's `TurnipReplay.h` is optional (`NativeAdrenoUserTest.h` includes it under
`__has_include`), so the bundle builds unchanged.

Turnip's Mach-O UUID (iceland SC3): between the two, c1 gives the dylib an LC_UUID made from `builtin-build-profile.json`'s `source_id` (`scripts/stable-turnip-uuid.py`), before anything signs it, and c2 checks the bundled copy. The UUID keys ir3's disk cache (UniXNU's `ir3-darwin-build-id.patch`), `gpu-build.json`'s `cache_build` and Shader Cache's priming; the Turnip link is not reproducible (runs 46334116711 and 46498260770: one `source_id`, two UUIDs) and the Actions cache is per branch, so without it every new branch's add-on made the tablet prime its whole system again.

The owner trust module (`scripts/make-owner-trust-bundle.py`) is **never** built here: it needs Apple's static trust
caches. It is built locally, later, from the CDHashes this workflow reports.

## Running it

`workflow_dispatch` only, one run at a time, standard `macos-26` runners, `permissions: contents: read`, no secrets.

| Stage | What | Timeout |
|---|---|---|
| `c0` | environment check: Xcode list and selection, macOS SDK, `arm64e-apple-macos27.0` compile and `-framework IOGPU` link, rust 1.98.0 + `rust-src`, python, disk, brew formula availability. No build. | 8 min |
| `c12` | job `turnip`: Turnip → `libvulkan_freedreno.dylib`; job `plugin` (needs it): plugin + daemon, the dylib passed inside the run | 40 min each |
| `absentd` | the S5 stand-in for a daemon on the kernel's deny-exec list (`absent-service/absentd.c`, copied from UniXNU with its provenance line and hash-pinned): built `arm64e-apple-macos27.0` with `-Os -Wall -Wextra -Werror -fblocks -framework CoreFoundation`, ad-hoc signed with `--pagesize 4096 --identifier org.unixnu.absentd`, no entitlements | 10 min |
| `shim` | the q33e owner boot shim: `scripts/macos-boot-shims/apfs_boot_util.c` built `arm64e-apple-macos27.0` and ad-hoc signed with `--pagesize 4096 --identifier org.unixnu.apfs_boot_util`, as `build-boot-runtime.py` does. No entitlements. | 10 min |

Artifacts are retained for one day and deleted as soon as they have been downloaded to the project machine.

## Our own userland (`userland.yml`)

Code of ours that needs Apple's macOS SDK to compile, built on the same disposable Mac and for the same reason. Sources
are ours and use public SDK headers only; nothing is fetched, so there is nothing to cache.

| Component | Folder | Product | Lands at (boot add-on path) |
|---|---|---|---|
| `audio-hal` | `userland/audio-hal` | `IcelandAudio.driver`, a CoreAudio AudioServerPlugIn (HAL plug-in); a skeleton with no device yet | `Library/Audio/Plug-Ins/HAL/` |
| `camera-cmio` | `userland/camera-cmio` | `IcelandCameraHost.app`, which asks the system to activate the CoreMediaIO camera extension it carries (`org.iceland.camera.extension`: one device, "Front Camera", 816 x 612 BGRA at 30 fps, from the in-kernel `IcelandCamera` service or a test pattern), and `iceland-camera-probe` (the service, the CoreMediaIO device list, pictures as a client gets them) | `Library/Iceland/` and `bin/` |
| `tools` | `userland/tools` | `unixnu-absentd` (the pinned source of the `absentd` stage) and `iceland-audio-probe` (lists the audio devices coreaudiod publishes) and `iceland-audio-rec` (records from an input device through an AudioQueue into a WAV; entitled for the microphone) | `bin/` |

Each folder has a `build.sh` (compiles every source file of the folder for `arm64e-apple-macos27.0` into `$BUILD_DIR`)
and an `install.json` (the products, their signing identifiers and where the add-on puts them). To add code, drop
source files into the folder; to add a product or a tool, add it to `build.sh` and `install.json`.
`scripts/package-userland.py` signs every Mach-O ad hoc with 4 KiB pages (no identity, no key, no certificate: the
signature `adrenoprobed` carries), verifies it, and writes `userland-manifest.json` with each file's install path,
mode, SHA-256 and CDHash. The owner key is never on GitHub, not even as a secret; the owner trust entry and the boot
add-on are made on the project machine from that manifest.

`workflow_dispatch` only (`component`: `all`, `audio-hal`, `camera-cmio` or `tools`), one macOS job capped at 10
minutes, `permissions: contents: read`, no secrets, artifact `userland` kept one day.

## Shader check (`shader-check.yml`)

Our own Metal test shaders (`shaders/*.metal`: a rounded-rectangle distance field, a separable blur, a backdrop blend
through framebuffer fetch, and length/distance/normalize/rsqrt) through the two compilers of the tablet's Metal path,
on a Linux runner, with no GPU and no QEMU boot:

1. the pinned metal2vulkan with the patches the plugin's bridge applies (AIR to SPIR-V; it runs `spirv-val` on every
   module it writes);
2. Turnip's ir3 compiler: `tools/pipeline-check` creates each pipeline on Turnip, built for Linux from the same patched
   Mesa tree, over Mesa's no-op drm-shim as the Adreno 840 (`patches/mesa-shim-a840.patch`, for this job only).

A case fails when either compiler refuses it, when its SPIR-V lacks what `shaders/cases.json` names for it, or when a
module differs from its hash in `shaders/golden/<case>.json` (a case with no golden file is reported `unpinned`).

No Apple file is read or stored. The shaders are ours; the only Apple tool is the Metal compiler, on a short macOS job
that turns them into AIR objects (LLVM bitcode, not a metallib). That job runs only when the shaders changed: the
objects are cached by the shaders' hash, and are never committed. The Linux job refuses a metallib in its input.

`workflow_dispatch` only. With both caches warm the run is Linux only, about two minutes; a changed shader adds about
one macOS minute; a changed pin or patch rebuilds Mesa and the translator on Linux, about twenty minutes.

## Cost

This repository is public, so its runs on GitHub's standard runners (macOS and Linux) are not billed. Every workflow is
still `workflow_dispatch` only, one run at a time per workflow, with a cap on every job.

The account's free plan includes $12 of Actions usage a month for *private* repositories (macOS at $0.062 a minute,
Linux at $0.006). The account-wide preflight and the ledger, which live with the project and not here, concern those
repositories; they would apply to this one again only if it were made private.
