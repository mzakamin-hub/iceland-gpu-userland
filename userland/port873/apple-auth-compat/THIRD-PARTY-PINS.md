# Third-party pins — unixnu-anisetted inputs (AUTHSIGNIN, 21 Dec 2026)

`unixnu-anisetted` (arm64e macos27) is built in `.github/workflows/port873.yml`
from two pinned external inputs fetched at CI time. Neither is vendored as
source in this tree (fetch-at-pinned-sha preferred: provenance stays exact,
this tree carries only our BSD-2-Clause-Patent port). UniXNU upstream
(`scripts/apple-auth-compat/build.py` at 873c89) expects exactly this shape:
`--apple-auth-dir` with `include/apple_auth/{core,store_core}.hpp` and
`build/libapple_auth.a`, `--mbedtls-dir` with `include/` + `lib/libmbedcrypto.a`.

## apple-auth — MIT

- Repo: https://github.com/apple-auth/apple-auth
- Pin: **v0.1.3 = `98c862f7bebc8283a9b87f1578e703f0765dc81d`**
- Licence: MIT (repo `LICENSE`, Copyright (c) 2026 yummy1gay; `licenseInfo`
  key `mit` via GitHub API). Full text is in the fetched tree at build time;
  CI does not redistribute it beyond the static archive linked into
  `unixnu-anisetted` (MIT permits this with notice; this file is the notice
  record, and the fetched `LICENSE`/`THIRD_PARTY_NOTICES.md` travel with the
  CI workspace).
- Patch: `anisetted/apple-auth-store-v1-md.patch` (from UniXNU 873c89, also
  present byte-identical in GIT-LINCC/nx789j-hakios-ios26 `patches/`) applied
  with plain `git apply` (no fuzz). It applies cleanly at v0.1.0-v0.1.4 and
  does **not** apply at v0.1.5 (upstream refactored `ProvisioningSession` in
  `src/adi/core.cpp`) — hence the v0.1.3 pin. v0.1.3 is also the exact pin
  the nx789j guide (`docs/fairplay_appstore_guide.md`) prescribes for
  building `redwood_anisetted` from apple-auth + MbedTLS.
- Build: CMake static core lib (`BUILD_SHARED_LIBS=OFF`,
  `APPLE_AUTH_WITH_CLIENT=OFF`, `APPLE_AUTH_WITH_CURL=OFF`,
  examples/testflight OFF), `CMAKE_OSX_ARCHITECTURES=arm64e`.
  `src/store/core.cpp` (`apple_auth::generate_kbsync`, used by anisetted's
  `/kbsync` endpoint) is added to the core lib upstream only under
  `APPLE_AUTH_WITH_TESTFLIGHT`, which drags in the client/download stack
  (libzip/LZFSE); CI instead compiles that single self-contained TU and
  archives it into `libapple_auth.a` directly. The CMake-generated
  `include/apple_auth/export.h` is copied into the fetched source include dir
  because upstream `build.py` includes only the source `include/`.

## MbedTLS — Apache-2.0 (static only)

- Repo: https://github.com/Mbed-TLS/mbedtls
- Pin: **v3.6.2 = `107ea89daaefb9867ea9121002fbbdf926780e98`** (annotated tag
  object `34e66e1b...` dereferences to this commit; same pin as the nx789j
  guide).
- Licence: dual Apache-2.0 **OR** GPL-2.0-or-later. **We take the Apache-2.0
  path only**: static libraries (`libmbedcrypto.a`, `libmbedx509.a` merged
  into `libmbedcrypto.a` with `libtool -static`, because upstream `build.py`
  links `-lmbedcrypto` alone) linked into our BSD-2-Clause-Patent
  `unixnu-anisetted`. No GPL obligations are triggered by the Apache-2.0
  election; the Apache-2.0 text and MbedTLS `LICENSE` are in the fetched tree
  at build time. apple-auth's own `cmake/FindMbedTLS.cmake` explicitly
  supports MbedTLS 3.6 ("use Mbed TLS 2.28 or 3.6") and forbids 4.x.
- Build: CMake `Release`, tests/programs OFF, `CMAKE_OSX_ARCHITECTURES=arm64e`.

## What is NOT pinned/fetched here

- CoreFP Android `.so`s — proprietary, user-staged only (`stage-corefp.py`),
  never fetched or bundled (unchanged from PORT873).
- APNs identity p12 — minted by the user on their own Mac
  (`tools/mint_macos_apns_identity.sh`); never in git.
