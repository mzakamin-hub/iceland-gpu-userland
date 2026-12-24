#!/usr/bin/env python3
"""Compile Unicorn Engine v2.1.1 (macOS arm64 strict W^X, dual aarch64+x86_64) and unixnu-sapd (pure arm64, 4 KiB pages)."""
import argparse
import os
import re
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SAPD_DIR = Path(__file__).resolve().parents[1]
UNICORN_REPO = 'https://github.com/unicorn-engine/unicorn.git'
UNICORN_TAG = '2.1.1'
UNICORN_ARCHES = 'aarch64;x86'
TARGET_TRIPLE = 'arm64-apple-macos15.0'

MACOS_CLANG_WRAPPER = f"""#!/bin/sh
set -e
out=""
skip_next=0
for arg in "$@"; do
    if [ "$skip_next" = "1" ]; then
        skip_next=0
        continue
    fi
    case "$arg" in
        -m64|-mcx16)
            continue
            ;;
        -arch)
            skip_next=1
            continue
            ;;
    esac
    escaped=$(printf "%s" "$arg" | sed "s/'/'\\\\''/g")
    out="$out '$escaped'"
done
eval "exec xcrun clang -target {TARGET_TRIPLE} -isysroot \\"$MACOS_SDK\\" $out"
"""


def cdhash_of(binary: Path) -> str:
    detail = subprocess.run(
        ['codesign', '--display', '--verbose=4', str(binary)],
        check=True, capture_output=True, text=True,
    ).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit(f'signed binary has no CDHash: {binary}')
    return match.group(1)


def replace_once(path: Path, old: str, new: str, label: str) -> None:
    text = path.read_text(encoding='utf-8')
    count = text.count(old)
    if count != 1:
        raise SystemExit(f'Unicorn patch anchor mismatch ({label}) in {path}: found {count}, expected 1')
    path.write_text(text.replace(old, new, 1), encoding='utf-8')


def patch_unicorn_wx(src_dir: Path) -> None:
    """Apply fail-closed arm64 strict W^X patches to Unicorn v2.1.1 (SM8850 has no Apple SPRR)."""
    replace_once(
        src_dir / 'qemu/include/qemu/osdep.h',
        '#if defined(__APPLE__) && defined(HAVE_PTHREAD_JIT_PROTECT) && (defined(__arm__) || defined(__aarch64__))\n'
        '#define USE_MAP_JIT\n'
        '#endif',
        '#if 0 /* iceland macOS arm64 strict W^X: no MAP_JIT or Apple SPRR */\n'
        '#define USE_MAP_JIT\n'
        '#endif',
        'osdep.h USE_MAP_JIT',
    )

    translate_all = src_dir / 'qemu/accel/tcg/translate-all.c'
    replace_once(
        translate_all,
        '#define DEFAULT_CODE_GEN_BUFFER_SIZE_1 (1 * GiB)',
        '#define DEFAULT_CODE_GEN_BUFFER_SIZE_1 (32 * MiB)',
        'translate-all.c DEFAULT_CODE_GEN_BUFFER_SIZE_1',
    )
    replace_once(
        translate_all,
        '    int prot = PROT_WRITE | PROT_READ | PROT_EXEC;\n'
        '    int flags = MAP_PRIVATE | MAP_ANONYMOUS;',
        '    int prot = PROT_WRITE | PROT_READ;\n'
        '    int flags = MAP_PRIVATE | MAP_ANONYMOUS;',
        'translate-all.c alloc_code_gen_buffer prot',
    )
    replace_once(
        translate_all,
        '#ifdef HAVE_PTHREAD_JIT_PROTECT\n'
        '    tb_exec_unlock(cpu->uc);\n'
        '#endif',
        '    tb_exec_unlock(cpu->uc);',
        'translate-all.c tb_gen_code unlock',
    )
    replace_once(
        translate_all,
        '#if defined(__APPLE__) && defined(HAVE_PTHREAD_JIT_PROTECT) && defined(HAVE_SPRR) && (defined(__arm__) || defined(__aarch64__))\n'
        'static bool tb_exec_is_locked(struct uc_struct *uc)\n'
        '{\n'
        '    return uc->current_executable;\n'
        '}\n'
        '\n'
        'static void tb_exec_change(struct uc_struct *uc, bool executable)\n'
        '{\n'
        '    assert(uc->current_executable == thread_executable());\n'
        '    if (uc->current_executable != executable) {\n'
        '        jit_write_protect(executable);\n'
        '        uc->current_executable = executable;\n'
        '        assert(\n'
        '            executable == thread_executable()\n'
        '        );\n'
        '    }\n'
        '}\n'
        '#else /* not needed on non-Darwin platforms */',
        '#if defined(__APPLE__) && (defined(__arm__) || defined(__aarch64__))\n'
        'static bool tb_exec_is_locked(struct uc_struct *uc)\n'
        '{\n'
        '    return uc->current_executable;\n'
        '}\n'
        '\n'
        'static void tb_exec_change(struct uc_struct *uc, bool executable)\n'
        '{\n'
        '    if (!uc || !uc->tcg_ctx || !uc->tcg_ctx->initial_buffer || !uc->tcg_ctx->initial_buffer_size) {\n'
        '        return;\n'
        '    }\n'
        '    if (uc->current_executable != executable) {\n'
        '        int prot = executable ? (PROT_READ | PROT_EXEC) : (PROT_READ | PROT_WRITE);\n'
        '        if (mprotect(uc->tcg_ctx->initial_buffer, uc->tcg_ctx->initial_buffer_size, prot) == 0) {\n'
        '            uc->current_executable = executable;\n'
        '        }\n'
        '    }\n'
        '}\n'
        '#else /* not needed on non-Darwin platforms */',
        'translate-all.c tb_exec_change',
    )

    replace_once(
        src_dir / 'qemu/accel/tcg/cpu-exec.c',
        '    /* See if we can patch the calling TB. */\n'
        '    if (last_tb) {\n'
        '        tb_add_jump(last_tb, tb_exit, tb);\n'
        '    }',
        '    /* See if we can patch the calling TB. */\n'
        '    if (last_tb) {\n'
        '        tb_exec_unlock(cpu->uc);\n'
        '        tb_add_jump(last_tb, tb_exit, tb);\n'
        '    }',
        'cpu-exec.c tb_find tb_add_jump unlock',
    )


def ensure_unicorn_archive(cache_dir: Path, sdk: str) -> tuple[Path, Path]:
    lib_path = cache_dir / 'libunicorn_all.a'
    inc_dir = cache_dir / 'include'
    arch_marker = cache_dir / 'unicorn-arch.txt'
    if (
        lib_path.is_file()
        and (inc_dir / 'unicorn/unicorn.h').is_file()
        and (inc_dir / 'unicorn/x86.h').is_file()
        and arch_marker.is_file()
        and arch_marker.read_text(encoding='utf-8').strip() == f'macos:{UNICORN_ARCHES}'
    ):
        print(f'Using cached Unicorn macOS arm64 ({UNICORN_ARCHES}) archive: {lib_path}')
        return lib_path, inc_dir

    cache_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='iceland-unicorn-', dir=cache_dir) as td:
        work = Path(td)
        src_dir = work / 'unicorn-src'
        build_dir = work / 'build'
        wrapper = work / 'macos-arm64-clang'
        wrapper.write_text(MACOS_CLANG_WRAPPER, encoding='utf-8')
        wrapper.chmod(wrapper.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

        subprocess.run(
            ['git', 'clone', '--depth', '1', '--branch', UNICORN_TAG, UNICORN_REPO, str(src_dir)],
            check=True,
        )
        patch_unicorn_wx(src_dir)

        env = dict(os.environ, MACOS_SDK=sdk)
        gen = ['-G', 'Ninja'] if shutil.which('ninja') else []
        subprocess.run([
            'cmake', '-S', str(src_dir), '-B', str(build_dir), *gen,
            '-DCMAKE_BUILD_TYPE=Release',
            '-DCMAKE_SYSTEM_NAME=Darwin',
            f'-DCMAKE_C_COMPILER={wrapper}',
            '-DCMAKE_OSX_ARCHITECTURES=arm64',
            '-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0',
            '-DBUILD_SHARED_LIBS=OFF',
            '-DUNICORN_BUILD_TESTS=OFF',
            '-DUNICORN_INSTALL=OFF',
            f'-DUNICORN_ARCH={UNICORN_ARCHES}',
        ], env=env, check=True)

        cfg_h = build_dir / 'config-host.h'
        cfg_text = cfg_h.read_text(encoding='utf-8')
        if 'HOST_AARCH64' not in cfg_text:
            cfg_h.write_text(cfg_text + '\n#define HOST_AARCH64 1\n', encoding='utf-8')

        jobs = str(os.cpu_count() or 4)
        subprocess.run(['cmake', '--build', str(build_dir), '--parallel', jobs], env=env, check=True)

        archives = [
            build_dir / 'libunicorn-static.a',
            build_dir / 'libunicorn-common.a',
            build_dir / 'libaarch64-softmmu.a',
            build_dir / 'libx86_64-softmmu.a',
        ]
        for a in archives:
            if not a.is_file():
                raise SystemExit(f'Missing expected Unicorn static archive: {a}')

        tmp_lib = work / 'libunicorn_all.a'
        subprocess.run(['libtool', '-static', '-o', str(tmp_lib), *[str(a) for a in archives]], check=True)
        lipo = subprocess.check_output(['lipo', '-info', str(tmp_lib)], text=True).strip()
        print(f'Built Unicorn archive ({UNICORN_ARCHES}): {lipo}')
        if 'arm64e' in lipo or 'arm64' not in lipo:
            raise SystemExit(f'Expected pure arm64 (non-PAC) Unicorn archive, got: {lipo}')

        if inc_dir.exists():
            shutil.rmtree(inc_dir)
        shutil.copytree(src_dir / 'include', inc_dir)
        shutil.move(str(tmp_lib), str(lib_path))
        arch_marker.write_text(f'macos:{UNICORN_ARCHES}\n', encoding='utf-8')

    return lib_path, inc_dir


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cache-dir', type=Path, default=ROOT / '.cache/unicorn-macos',
                        help='Cache directory for libunicorn_all.a and headers')
    parser.add_argument('--output', type=Path, required=True,
                        help='Output path for arm64 unixnu-sapd executable')
    parser.add_argument('--pagesize', type=int, default=4096, choices=(4096, 16384),
                        help='Code-signature page size in bytes (default: 4096)')
    parser.add_argument('--sign', action='store_true',
                        help='Ad-hoc codesign output with sapd/entitlements.plist')
    args = parser.parse_args()

    src = SAPD_DIR / 'unixnu_sapd.mm'
    nac_src = SAPD_DIR / 'absinthe_nac.c'
    for p in (src, nac_src):
        if not p.is_file():
            raise SystemExit(f'Missing {p}')

    sdk = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    lib_path, inc_dir = ensure_unicorn_archive(args.cache_dir.expanduser().resolve(), sdk)

    out = args.output.expanduser().resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    # Must compile as pure arm64 (NOT arm64e) so Unicorn JIT calls do not emit PAC BLRAAZ.
    with tempfile.TemporaryDirectory(prefix='unixnu-sapd-obj-') as obj_td:
        nac_obj = Path(obj_td) / 'absinthe_nac.o'
        subprocess.run([
            'xcrun', 'clang',
            '-target', TARGET_TRIPLE,
            '-isysroot', sdk,
            '-std=c11', '-O2', '-g0',
            '-Wall', '-Wextra', '-Werror',
            '-DFUXI_NAC_USE_UNICORN_HEADERS=1',
            '-isystem', str(inc_dir),
            f'-I{SAPD_DIR}', f'-I{ROOT / "anisetted"}',
            '-c', str(nac_src),
            '-o', str(nac_obj),
        ], check=True)
        subprocess.run([
            'xcrun', 'clang++',
            '-target', TARGET_TRIPLE,
            '-isysroot', sdk,
            '-std=c++17', '-O2', '-g0', '-fobjc-arc',
            '-Wall', '-Wextra',
            '-DFUXI_NAC_USE_UNICORN_HEADERS=1',
            '-isystem', str(inc_dir),
            f'-I{SAPD_DIR}', f'-I{ROOT / "anisetted"}',
            str(src),
            str(nac_obj),
            str(lib_path),
            '-framework', 'Foundation',
            '-lpthread',
            '-lz',
            '-o', str(out),
        ], check=True)
    out.chmod(0o755)
    lipo = subprocess.check_output(['lipo', '-info', str(out)], text=True).strip()
    if 'arm64e' in lipo or 'arm64' not in lipo:
        raise SystemExit(f'Expected pure arm64 unixnu-sapd executable, got: {lipo}')
    if args.sign:
        subprocess.run([
            'codesign', '--force', '--sign', '-',
            '--pagesize', str(args.pagesize),
            '--identifier', 'org.unixnu.sapd',
            '--entitlements', str(SAPD_DIR / 'entitlements.plist'),
            str(out),
        ], check=True)
        subprocess.run(['codesign', '--verify', '--strict', str(out)], check=True)
        print(f'Built & signed {out} ({out.stat().st_size} bytes, {lipo}, pagesize={args.pagesize}, CDHash={cdhash_of(out)})')
    else:
        print(f'Built {out} ({out.stat().st_size} bytes, {lipo})')


if __name__ == '__main__':
    main()
