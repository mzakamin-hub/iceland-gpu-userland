#!/usr/bin/env python3
"""Compile and ad-hoc sign libunixnu_apple_auth_store.dylib for macOS 27.3 (arm64e, 4 KiB pages)."""
import argparse
import hashlib
import json
import re
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def cdhash_of(binary: Path) -> str:
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'signed binary has no CDHash: {binary}')
    return match.group(1)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True, help='Output staging directory')
    parser.add_argument('--target', default='arm64e-apple-macos27.0',
                        help='Clang target triple (default: arm64e-apple-macos27.0)')
    parser.add_argument('--pagesize', type=int, default=4096, choices=(4096, 16384),
                        help='Code-signature page size in bytes (default: 4096)')
    parser.add_argument('--identifier', default='org.unixnu.apple-auth-store',
                        help='Ad-hoc codesign identifier')
    parser.add_argument('--install-name', default='/private/var/ngpu/auth/libunixnu_apple_auth_store.dylib',
                        help='Mach-O LC_ID_DYLIB install_name')
    args = parser.parse_args()

    out = args.output.expanduser().resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    src = ROOT / 'compat/AppleAuthStoreCompat.mm'
    if not src.is_file():
        raise SystemExit(f'Missing {src}')

    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    extra_tbds = []

    sdk_tbd_text = ''
    for rel in ('usr/lib/libSystem.B.tbd', 'usr/lib/system/libxpc.tbd'):
        cand = Path(sdk) / rel
        if cand.is_file():
            sdk_tbd_text += cand.read_text(encoding='utf-8', errors='ignore')
    xpc_spi_syms = [
        sym for sym in ('_bootstrap_look_up', '_bootstrap_look_up2', '_xpc_connection_create_mach_service')
        if sym not in sdk_tbd_text
    ]
    if xpc_spi_syms:
        xpc_tbd = out / 'libxpc_spi.tbd'
        xpc_tbd.write_text(
            '--- !tapi-tbd\n'
            'tbd-version:     4\n'
            'targets:         [ arm64-macos, arm64e-macos ]\n'
            "install-name:    '/usr/lib/system/libxpc.dylib'\n"
            'exports:\n'
            '  - targets:         [ arm64-macos, arm64e-macos ]\n'
            f'    symbols:         [ {", ".join(xpc_spi_syms)} ]\n'
            '...\n',
            encoding='utf-8',
        )
        extra_tbds.append(xpc_tbd)

    auth_dir = out / 'auth'
    auth_dir.mkdir(parents=True, exist_ok=True)
    dylib = auth_dir / 'libunixnu_apple_auth_store.dylib'

    subprocess.run([
        'xcrun', 'clang++',
        '-target', args.target,
        '-isysroot', sdk,
        '-std=c++17', '-dynamiclib', '-O2', '-g0',
        '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-variable',
        '-Wno-unused-parameter', '-Wno-deprecated-declarations',
        '-fobjc-arc',
        '-Wl,-not_for_dyld_shared_cache',
        '-install_name', args.install_name,
        f'-I{ROOT / "anisetted"}',
        str(src), *(str(p) for p in extra_tbds),
        '-framework', 'Foundation',
        '-framework', 'Security',
        '-o', str(dylib),
    ], check=True)
    dylib.chmod(0o755)
    for p in extra_tbds:
        p.unlink(missing_ok=True)

    subprocess.run([
        'codesign', '--force', '--sign', '-',
        '--pagesize', str(args.pagesize),
        '--identifier', args.identifier,
        str(dylib),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(dylib)], check=True)
    dylib_cdhash = cdhash_of(dylib)

    report = {
        'built': True,
        'target': args.target,
        'pagesize': args.pagesize,
        'install_name': args.install_name,
        'cdhashes': {'libunixnu_apple_auth_store.dylib': dylib_cdhash},
        'files': {
            'auth/libunixnu_apple_auth_store.dylib': hashlib.sha256(dylib.read_bytes()).hexdigest(),
        },
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'Built {dylib} (pagesize={args.pagesize}, CDHash={dylib_cdhash})')


if __name__ == '__main__':
    main()
