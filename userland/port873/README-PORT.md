# PORT873 — UniXNU 873c1c89 userland suites, ported to our stack

Source: UniXNU/UniXNU commit `873c1c89a6e08e1f25ad4f048ec32c7ff0d05789`
(rpone, 2026-12-17, "userspace: add Apple ID, IDS, AirDrop, Music, 16K-hardened
CoreFP, PowerBridge and iOS auth suites", +38433, BSD-2-Clause-Patent).
Fetched 2026-12-21 via `gh api repos/UniXNU/UniXNU/commits/873c1c89...` (full
diff + per-file contents at that ref, sparse checkout `scripts/` +
`tests/{build,macos}`).

This directory is a **verbatim copy** of the commit's component sources with
only the adaptations below. Nothing here is default-on on the tablet (see
"Opt-in gates").

## Components (upstream `scripts/<x>/` -> `userland/port873/<x>/`)

| component | upstream build output | arch | target process / role |
|---|---|---|---|
| `airdrop-compat` | `lib/libunixnu_airdrop_compat.dylib` (install_name `/usr/lib/libunixnu_airdrop_compat.dylib`) | arm64e macos27 | injected into `/usr/libexec/rapportd` only (bundle-id check `com.apple.rapportd` / path suffix `/rapportd`); RPPairing same-Apple-ID fix |
| `apple-auth-compat` | `lib/libunixnu_ios_auth_compat.dylib` + `daemons/org.unixnu.anisetted.plist`; optional `bin/unixnu-anisetted` (needs external inputs, see below) | arm64e macos27 (PORT873 target) | DYLD_INTERPOSE SecItemAdd/Update keychain-class mapping + per-process hooks in `apsd`/`cdpd`/`cloudd`/auth clients; anisetted = loopback `127.0.0.1:6969` daemon |
| `ids-compat` | `lib/libunixnu_ids_compat.dylib` | arm64e macos27 | injected into `identityservicesd` (bundle `com.apple.identityservicesd` / suffix `/identityservicesd`); MessageProtection P-256/Kyber software fallback, BAA degradation |
| `music-bridge` | `lib/libunixnu_music_bridge.dylib` + disabled `agents/org.unixnu.music-sidecar.plist` stub | arm64e macos27 | in-process in Music.app: silent-PCM asset replacement + EME (Widevine) / FairPlay (via corefp-helper IPC) playback controllers |
| `power-bridge` | `bin/unixnu-power-bridge` + LaunchDaemon plist | arm64e macos27 | event-driven power-source daemon (IOKit/SystemConfiguration), logs to `/private/var/log/unixnu-power-bridge.log` |
| `corefp-helper` | `bin/unixnu-corefp-helper` + generated LaunchDaemon plist | **pure arm64** macos27 (by design: no PAC, hosts foreign AArch64 ELF) | Unix-socket daemon (`/private/var/run/unixnu-corefp-helper.sock`) loading **user-provided** Android FairPlay `.so`s (`libCoreFP.so`, `libCoreADI.so`, `libFPDIFor3P.so`, `libCoreLSKD.so`, `libstoreapi.so`); 16K-hardened ELF loader/Bionic shim |
| `stage-corefp.py` | host staging script | — | pulls/extracts the proprietary `.so`s from a user-owned Android device/APK into a gitignored dir, verifies ELF64/AArch64 + SHA-256 manifest, optional helper smoke + SSH deploy to `/private/var/db/unixnu-corefp/lib` |
| `gate0-music-fairplay-smoke.py` | host smoke script | — | `--self-test` offline; live mode needs `APPLE_MUSIC_USER_TOKEN` env + staged CoreFP libs |
| `apple-auth-compat/tools/` | `macos_apns_mint.m`, `macos_nac_relay.m` (+ build script) | host | one-shot macOS host tools: mint standalone APNs PKCS#12 (`apns_identity.p12`, written outside git), NAC relay |

Tests: upstream `tests/macos/` component tests copied to `userland/port873/tests/`
(`test_airdrop_compat`, `test_ids_compat`, `test_unixnu_power_bridge`,
`test_corefp_helper`, `test_music_bridge`, `test_music_sidecar`;
`test_macos27_system_integration` is kept for reference but asserts the upstream
UniXNU `profiles/os/macos-27.3-26C5035r` + `kits/XnuPrelink` layout, which is
not part of this port, so it is not run). The commit's `tests/build/` files
test upstream's GPU/CI system, not these components, and are not ported.
`scripts/check-fingerprint-runtime-host.py` (in the commit) checks the upstream
fingerprint add-on builder (`scripts/build-boot-runtime.py`, pre-existing
upstream, not in this commit) and is not ported.

## PORT873 adaptations (only differences from upstream)

1. `apple-auth-compat/build.py`: added a `macos27` target
   (`arm64e-apple-macos27.0`, macosx SDK). Upstream choices were `ios27`/`ios26`
   (iphoneos SDK) / `host` (plain arm64 macos). Our daemons are macOS arm64e, so
   the dylib must be arm64e macos27 like the other components.
2. `stage-corefp.py`: `ROOT` is now this directory; default staging out is
   `userland/port873/.cache/corefp` (gitignored here; upstream default was
   `UniXNU/.cache/corefp` at the UniXNU repo root); helper build path is the
   sibling `corefp-helper/build.py`; the gitignore guard checks the gpu-userland
   repo root / this directory.
3. `gate0-music-fairplay-smoke.py`: workspace-relative paths repointed to this
   directory (`corefp-helper/`, `.cache/corefp/`).
4. `tests/*.py`: `ROOT` honours a `UNIXNU_ROOT` env override (shadow layout:
   `<root>/scripts/<component>`), defaulting to upstream behaviour
   (`parents[2]`).
5. Codesign pagesize: upstream `build.py` default `UNIXNU_PAGE_SIZE=4096`
   (env-overridable) is used as-is and CI pins 4096. **Not** 16384: every
   existing add-on member is signed 4096 (`scripts/package-userland.py`,
   gpu-userland.yml turnip/absentd) and our trust verification asserts
   page size == 4096 (`gpu-ci/verify-macho-signature.py:108`). The SM8850
   kernel VM page is 16K; codesign page is a Mach-O signature parameter and
   4096 is what our trustcache/CDHash flow verifies. (CoreFP's "16K-hardened"
   refers to its ELF loader mapping foreign segments on 16K host pages.)

## Delivery into our add-on (member mapping)

CI (`.github/workflows/port873.yml`, macos-26) builds with upstream build.py
shapes and packs `port873-members.tar.gz` + `port873-manifest.json` with this
member mapping (kernel `native_gpu_addon_install`: `Library/...` -> Data
`/Library`, everything else -> `/private/var/ngpu/<path>`; `daemons/*.plist` ->
`/private/var/ngpu/daemons`, shown to launchd at boot when `gpu-addon-daemons=1`,
kern_exec.c native_owner_macos_gpu_addon):

- `lib/libunixnu_{airdrop,ids,music_bridge,ios_auth}_compat.dylib` -> `lib/...`
  (on device `/private/var/ngpu/lib/...`; loaded only via `kern.exec_inject`)
- `bin/unixnu-{corefp-helper,power-bridge}` -> `bin/...`
  (on device `/private/var/ngpu/bin/...`, matching upstream plists)
- `daemons/org.unixnu.{anisetted,power-bridge,corefp-helper}.plist` -> `daemons/...`
- music sidecar stub -> `Library/LaunchAgents/org.unixnu.music-sidecar.plist`
  (disabled stub; overwrites the legacy python sidecar on persistent Data)

## Opt-in gates (nothing default-interposed)

- **Injection**: our kernel's `kern.exec_inject` sysctl
  (`bsd/kern/kern_exec.c` `exec_inject_env`): `"LIBRARY NAME...[; LIBRARY...]" `
  — named programs get `DYLD_INSERT_LIBRARIES=LIBRARY`. launchd refuses DYLD_
  from job plists, which is why the kernel adds it. Shipped dylibs are inert
  until a boot names them (e.g. `/private/var/ngpu/lib/libunixnu_ids_compat.dylib identityservicesd`).
  Each dylib also self-gates by bundle id / executable suffix and honours
  `UNIXNU_*_DISABLE` envs (and clears `DYLD_INSERT_LIBRARIES` in non-target
  processes: airdrop/ids/music constructors).
- **anisetted**: plist `KeepAlive.PathState` on
  `/private/var/db/unixnu-auth/anisette_url.txt`, `RunAtLoad=false` — inert
  until that gate file is seeded. The auth dylib likewise fails closed when
  `/private/var/db/unixnu-auth/` state files are absent.
- **corefp-helper**: daemon starts (RunAtLoad) but stays `not_configured`
  (socket answers STATUS) until user-provided `.so`s are staged at
  `/private/var/db/unixnu-corefp/lib/` — never bundled from git.
- **AWDL**: this port contains **no AWDL driver** (owner-excluded). The
  airdrop dylib only patches rapportd's RPPairing/IDS-registration logic; with
  no AWDL interface (`awdl0`/`llw0` absent — our kernel refuses `wifip2pd` at
  exec, kern_exec.c icewifip2p) AirDrop discovery/transfer cannot work end to
  end. The dylib must no-op/degrade without it; nothing in the port creates
  an AWDL interface.

## External / proprietary inputs register

- `unixnu-anisetted` binary: built in CI from pinned fetched inputs (not
  vendored as source here; see `apple-auth-compat/THIRD-PARTY-PINS.md`):
  MIT **apple-auth** v0.1.3 (`98c862f7...`, `apple-auth-store-v1-md.patch`
  applied exactly) + **MbedTLS** v3.6.2 (`107ea89d...`, Apache-2.0 static).
  `build.py --apple-auth-dir/--mbedtls-dir` produces `bin/unixnu-anisetted`
  (arm64e macos27, codesign 4096). Status: **built** (AUTHSIGNIN, 21 Dec 2026).
- CoreFP `.so`s (`libCoreFP.so` etc.): proprietary Android Apple Music
  libraries. Obtain legally from a device/APK you own (`stage-corefp.py
  --from-adb/--from-apk`, default package `com.apple.android.music`), stage
  only into gitignored/host or on-device paths. Never commit, never bundle
  into the add-on from git.
- Music FairPlay playback: needs the same staged CoreFP libs (via
  corefp-helper socket) plus a signed-in Music catalogue session; code is
  BSD-2-Clause-Patent, runtime libs are user-provided.
- APNs identity (`apns_identity.p12` + pass file under
  `/private/var/db/unixnu-auth/`): minted on the user's own Mac with
  `tools/mint_macos_apns_identity.sh`; never in git.

## Licence

Upstream: BSD-2-Clause-Patent (per-file SPDX). Keep notices when copying.
External inputs keep their licences (apple-auth MIT, MbedTLS Apache-2.0);
proprietary FairPlay `.so`s are not redistributable and are never in this tree.
