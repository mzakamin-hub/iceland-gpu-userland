#!/usr/bin/env python3
"""Native macOS (macos-26 arm64 runner) builder for yzddmr6/TurnipMetal v1.2.0 targeting Adreno 840 (0x44050a31)."""
from concurrent.futures import ThreadPoolExecutor
import hashlib, json, os, re, shlex, shutil, subprocess, sys, tarfile, tomllib, urllib.request
from pathlib import Path

REPO, OUT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
CACHE = Path(os.environ.get('TM_CACHE', str(OUT / 'cache'))).resolve()
JOBS = str(os.environ.get('JOBS', os.cpu_count() or 4))
PIN_MESA = tomllib.loads((REPO / 'pins/mesa.lock.toml').read_text())['source']
PIN_LLVM = tomllib.loads((REPO / 'pins/metal-compiler.lock.toml').read_text())['llvm']

def xc(tool):
    return subprocess.check_output(['xcrun', '--sdk', 'macosx', '--find', tool], text=True).strip()

SDK = Path(os.environ['SDK_PATH']).resolve()
CLANG, CLANGXX, AR, RANLIB, NM, LD = xc('clang'), xc('clang++'), xc('ar'), xc('ranlib'), xc('nm'), xc('ld')
SDK_VER = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-version'], text=True).strip()
DEPLOY = '26.0'
TARGET = f'arm64e-apple-macos{DEPLOY}'
CROSS_FLAGS = ['-target', TARGET, '-isysroot', str(SDK), '-fstack-protector-strong']
OPTIONS = (
    'gallium-drivers= vulkan-drivers=freedreno platforms= glx=disabled egl=disabled gbm=disabled opengl=false '
    'gles1=disabled gles2=disabled llvm=disabled shared-glapi=disabled xmlconfig=disabled shader-cache=disabled '
    'tools= build-tests=false video-codecs= vulkan-layers= libunwind=disabled lmsensors=disabled valgrind=disabled '
    'expat=disabled zstd=disabled display-info=disabled xlib-lease=disabled default_library=static'
).split()
LIBRARY = 'src/freedreno/vulkan/libvulkan_freedreno.a'
TABLES = ('tu_entrypoints.cc', 'vk_common_entrypoints.c', 'vk_cmd_enqueue_entrypoints.c', 'wsi_common_entrypoints.c')
GENERATION = '<A8XX>'
LLVM_LIBS = ('BitReader', 'ScalarOpts', 'TransformUtils', 'Analysis', 'ProfileData', 'Core',
             'Remarks', 'BitstreamReader', 'BinaryFormat', 'TargetParser', 'Support', 'Demangle')
IOGPU_TBD = (
    "--- !tapi-tbd\ntbd-version:     4\ntargets:         [ arm64e-macos ]\n"
    "install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'\n"
    "exports:\n  - targets:         [ arm64e-macos ]\n    objc-classes:    [ IOGPUMetalDevice ]\n...\n"
)

def run(*args, **kw):
    cmd = [str(a) for a in args]
    print('+', ' '.join(shlex.quote(c) for c in cmd[:10]) + (' ...' if len(cmd) > 10 else ''), flush=True)
    return subprocess.run(cmd, check=True, **kw)

def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()

class Symbols:
    def __init__(self, names):
        self.by_function = {}
        for name in names:
            mangled = re.match(r'_Z(\d+)(.*)', name)
            function = mangled[2][:int(mangled[1])] if mangled else name
            self.by_function.setdefault(function, set()).add(name)
    def has(self, function, variant):
        start = f'_Z{len(function)}{function}'
        instance = f'{start}IL4chip{variant[2]}E' if variant else None
        return any(name.startswith(instance) if instance else name == function or not name.startswith(start + 'I')
                   for name in self.by_function.get(function, ()))

class MesaBuild:
    def __init__(self, tree: Path, directory: Path, options, cross_file=None, native_file=None):
        self.tree, self.directory = tree, directory
        if directory.exists():
            shutil.rmtree(directory)
        run('meson', 'setup', '--wrap-mode=nodownload', directory, tree,
            *(['--native-file', native_file] if native_file else []),
            *(['--cross-file', cross_file] if cross_file else []), *('-D' + o for o in [*OPTIONS, *options]))
        run('ninja', '-C', directory, '-j' + JOBS, LIBRARY)
        self.commands = {}
        for entry in json.loads((directory / 'compile_commands.json').read_text()):
            self.commands.setdefault(Path(entry['file']).name, entry)

    def symbols(self, *files):
        out, files = set(), [str(f) for f in files]
        for i in range(0, len(files), 128):
            txt = subprocess.check_output([NM, '--defined-only', '--format=posix', *files[i:i+128]],
                                          cwd=self.directory, text=True, stderr=subprocess.DEVNULL)
            for line in txt.splitlines():
                if line and not line.endswith(':'):
                    out.add(line.split()[0].removeprefix('_'))
        return out

    def compile(self, source: Path, like: str, output: Path, *extra):
        cmd = shlex.split(self.commands[like]['command'])
        for opt, val in (('-o', str(output)), ('-MF', str(output.with_suffix('.d'))), ('-MQ', str(output)), ('-c', str(source))):
            if opt in cmd:
                cmd[cmd.index(opt) + 1] = val
        run(*cmd, *extra, cwd=self.directory)
        return output

    def flags(self):
        cmd = shlex.split(self.commands['tu_shader.cc']['command'])
        return ''.join(f'-isystem{(self.directory / a[2:]).resolve()}\n' if a.startswith('-I') else f'{a}\n'
                       for a in cmd if a.startswith(('-I', '-D')))

    def archive(self, target: Path, vulkan: bool):
        if target.parent.exists():
            shutil.rmtree(target.parent)
        gen = target.parent / 'generated'
        gen.mkdir(parents=True)
        q = subprocess.check_output(['ninja', '-C', str(self.directory), '-t', 'query', LIBRARY], text=True)
        objects = [Path(line.strip()) for line in q.splitlines() if line.strip().endswith('.o')]
        tables = [o for o in objects if o.name.removesuffix('.o').endswith(TABLES)]
        rest = [self.directory / o for o in objects if o not in tables]
        defined = Symbols(self.symbols(*rest))
        made = []
        for tbl in TABLES:
            text = (self.directory / self.commands[tbl]['file']).read_text()
            text = re.sub(r'\.(\w+) = (\w+)(<A\dXX>)?,',
                          lambda m: m[0] if defined.has(m[2], m[3]) else f'.{m[1]} = NULL,', text)
            (gen / tbl).write_text(text)
            made.append(self.compile(gen / tbl, tbl, gen / (tbl + '.o')))
        if vulkan:
            sys.path.insert(0, str(self.tree / 'src/vulkan/util'))
            from vk_entrypoints import get_entrypoints_from_xml
            lines = ['#include "tu_common.h"', '#include "vk_common_entrypoints.h"', 'extern "C" {']
            for e in get_entrypoints_from_xml([str(self.tree / 'src/vulkan/registry/vk.xml')], False):
                if e.alias or e.guard or not (e.is_device_entrypoint() or e.is_physical_device_entrypoint()):
                    continue
                for fn, var in [(f'{p}_{n}', v) for p, v in (('tu', GENERATION), ('tu', ''), ('vk_common', '')) for n in (e.name, *(a.name for a in e.aliases))]:
                    if defined.has(fn, var):
                        lines.append(f'VKAPI_ATTR {e.return_type} VKAPI_CALL vk{e.name}({e.decl_params()}) {{ return {fn}{var}({e.call_params()}); }}')
                        break
            assert len(lines) > 100, f'Expected >100 vk wrappers, got {len(lines)}'
            print(f'Generated vulkan.cc with {len(lines) - 3} vk* wrappers', flush=True)
            src = gen / 'vulkan.cc'
            src.write_text('\n'.join([*lines, '}', '']))
            made.append(self.compile(src, 'tu_device.cc', src.with_suffix('.o')))
        objs = [str(o) for o in (*rest, *made)]
        for i in range(0, len(objs), 200):
            run(AR, 'rcs', target, *objs[i:i+200])
        return target

def prepare_mesa(tree: Path):
    store = CACHE / 'mesa.git'
    store.parent.mkdir(parents=True, exist_ok=True)
    if not store.is_dir():
        run('git', 'init', '-q', store)
    if subprocess.run(['git', '-C', str(store), 'cat-file', '-e', PIN_MESA['commit'] + '^{commit}'], stderr=subprocess.DEVNULL).returncode != 0:
        run('git', 'init', '-q', store)
        run('git', '-C', str(store), 'fetch', '-q', '--depth=1', PIN_MESA['url'], PIN_MESA['commit'])
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir(parents=True)
    with subprocess.Popen(['git', '-C', str(store), 'archive', PIN_MESA['commit']], stdout=subprocess.PIPE) as arc:
        run('tar', '-x', '-C', tree, stdin=arc.stdout)
    assert arc.returncode == 0
    series = REPO / 'mesa/series'
    patches = [series.parent / l.strip() for l in series.read_text().splitlines() if l.strip() and not l.strip().startswith('#')]
    print(f'Applying {len(patches)} Mesa patches on {PIN_MESA["commit"][:10]}...', flush=True)
    for p in patches:
        run('patch', '--batch', '--forward', '--fuzz=0', '-s', '-p1', '-d', tree, '-i', p)
    dst = tree / 'src/freedreno/vulkan/darwin'
    (dst / 'backend').mkdir(parents=True, exist_ok=True)
    for name in ('shader_abi.h', 'nir_commands.h'):
        shutil.copy2(REPO / name, dst / name)
    shutil.copy2(REPO / 'gpu_abi.h', dst / 'backend/gpu_abi.h')
    for f in (REPO / 'backend').iterdir():
        if f.is_file():
            shutil.copy2(f, dst / 'backend' / f.name)

def main():
    assert 'constexpr uint32_t chipID = 0x44050a31;' in (REPO / 'shader_abi.h').read_text()
    print('=== PRECHECK: check_shaders.py (412 shaders w/ SDK sysroot) ===', flush=True)
    OUT.mkdir(parents=True, exist_ok=True)
    cw = OUT / 'clangxx-sysroot.sh'
    cw.write_text(f'#!/bin/sh\nexec {shlex.quote(CLANGXX)} -isysroot {shlex.quote(str(SDK))} -stdlib=libc++ "$@"\n')
    cw.chmod(0o755)
    run(sys.executable, REPO / 'tests/conformance/host/check_shaders.py', cw)
    print('=== STAGE 1: Mesa backend (A840 0x44050a31) ===', flush=True)
    broot, tree = OUT / 'backend', OUT / 'backend/mesa'
    prepare_mesa(tree)
    rel, nok = ['buildtype=release', 'b_ndebug=true'], 'freedreno-kmds=wsl'
    native = broot / 'host-native.ini'
    native.write_text("[binaries]\npkg-config = '/usr/bin/false'\ncmake = '/usr/bin/false'\n")
    host = MesaBuild(tree, broot / 'build-host-compiler', [nok, 'buildtype=debugoptimized'], native_file=native)
    host_lib = host.archive(broot / 'host-compiler/libturnip.a', False)
    bs_obj, bs_bin, bs_hdr = broot / 'builtin-shaders.o', broot / 'builtin-shaders', broot / 'builtin_shaders.h'
    host.compile(tree / 'src/freedreno/vulkan/darwin/backend/builtin_shaders.cc', 'tu_shader.cc', bs_obj, '-std=c++20')
    run(CLANGXX, '-isysroot', str(SDK), bs_obj, host_lib, '-lz', '-lm', '-lpthread', '-o', bs_bin)
    bs_hdr.write_text(subprocess.check_output([str(bs_bin)], text=True))
    cross = broot / 'darwin-arm64e.cross'
    cross.write_text(
        f"[binaries]\nc = ['{CLANG}']\ncpp = ['{CLANGXX}']\nobjc = ['{CLANG}']\nar = '{AR}'\npkg-config = '/usr/bin/false'\ncmake = '/usr/bin/false'\n"
        "[host_machine]\nsystem = 'darwin'\ncpu_family = 'aarch64'\ncpu = 'arm64'\nendian = 'little'\n"
        "[properties]\nneeds_exe_wrapper = true\n[built-in options]\n"
        f"c_args = {CROSS_FLAGS!r}\ncpp_args = {CROSS_FLAGS!r}\nobjc_args = {CROSS_FLAGS!r}\n"
        f"c_link_args = {CROSS_FLAGS!r}\ncpp_link_args = {CROSS_FLAGS!r}\nobjc_link_args = {CROSS_FLAGS!r}\n"
    )
    comp = MesaBuild(tree, broot / 'build-compiler', [nok, *rel], cross)
    comp.archive(broot / 'compiler/libturnip.a', False)
    (broot / 'compiler/flags').write_text(comp.flags())
    drv = MesaBuild(tree, broot / 'build-driver', ['freedreno-kmds=darwin', f'turnip-builtin-shaders={bs_hdr}', *rel], cross)
    drv.archive(broot / 'driver/libadreno.a', True)

    print('=== STAGE 2: LLVM 21.1.8 + libMetalCompiler.dylib ===', flush=True)
    croot, ver = OUT / 'compiler', PIN_LLVM['version']
    ldir, dl = croot / 'llvm', CACHE / 'llvm'
    ldir.mkdir(parents=True, exist_ok=True); dl.mkdir(parents=True, exist_ok=True)
    for name, want in PIN_LLVM['sha256'].items():
        tp = dl / f'{name}-{ver}.src.tar.xz'
        if not tp.is_file() or sha256_file(tp) != want:
            urllib.request.urlretrieve(PIN_LLVM['url'].format(name=name), tp)
            assert sha256_file(tp) == want, tp.name
        dest = ldir / name
        if not dest.is_dir():
            with tarfile.open(tp, 'r:xz') as tf: tf.extractall(ldir)
            (ldir / f'{name}-{ver}.src').rename(dest)
    tblgen = next((Path(p) for p in ('/opt/homebrew/opt/llvm@21/bin/llvm-tblgen', '/usr/local/opt/llvm@21/bin/llvm-tblgen') if Path(p).is_file()), None)
    if not tblgen:
        hb = croot / 'llvm-host-tblgen'; hb.mkdir(exist_ok=True)
        run('cmake', '-G', 'Ninja', '-S', ldir / 'llvm', '-B', hb, '-DCMAKE_BUILD_TYPE=Release',
            '-DLLVM_TARGETS_TO_BUILD=', '-DLLVM_INCLUDE_TESTS=OFF', '-DLLVM_INCLUDE_UTILS=OFF',
            '-DLLVM_ENABLE_ZLIB=OFF', '-DLLVM_ENABLE_ZSTD=OFF', '-DLLVM_ENABLE_LIBXML2=OFF')
        run('ninja', '-C', hb, '-j' + JOBS, 'llvm-tblgen')
        tblgen = hb / 'bin/llvm-tblgen'
    lb = croot / 'llvm-build'; lb.mkdir(exist_ok=True)
    run('cmake', '-G', 'Ninja', '-S', ldir / 'llvm', '-B', lb, '-DCMAKE_BUILD_TYPE=MinSizeRel',
        f'-DCMAKE_OSX_SYSROOT={SDK}', '-DCMAKE_OSX_ARCHITECTURES=arm64e', f'-DCMAKE_OSX_DEPLOYMENT_TARGET={DEPLOY}',
        f'-DCMAKE_C_COMPILER={CLANG}', f'-DCMAKE_CXX_COMPILER={CLANGXX}',
        f'-DCMAKE_AR={AR}', f'-DCMAKE_RANLIB={RANLIB}', f'-DCMAKE_C_FLAGS={shlex.join(CROSS_FLAGS)}',
        f'-DCMAKE_CXX_FLAGS={shlex.join(CROSS_FLAGS)}', '-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY',
        f'-DLLVM_TABLEGEN={tblgen}', '-DLLVM_HOST_TRIPLE=arm64e-apple-darwin25', '-DLLVM_TARGETS_TO_BUILD=',
        '-DLLVM_BUILD_TOOLS=OFF', '-DLLVM_INCLUDE_TESTS=OFF', '-DLLVM_INCLUDE_UTILS=OFF',
        '-DLLVM_INCLUDE_EXAMPLES=OFF', '-DLLVM_INCLUDE_BENCHMARKS=OFF', '-DLLVM_INCLUDE_DOCS=OFF',
        '-DLLVM_ENABLE_ZLIB=OFF', '-DLLVM_ENABLE_ZSTD=OFF', '-DLLVM_ENABLE_LIBXML2=OFF',
        '-DLLVM_ENABLE_LIBEDIT=OFF', '-DLLVM_ENABLE_LIBPFM=OFF', '-DLLVM_ENABLE_ASSERTIONS=OFF',
        '-DLLVM_ENABLE_CRASH_OVERRIDES=OFF', '-DLLVM_ENABLE_BACKTRACES=OFF')
    run('ninja', '-C', lb, '-j' + JOBS, *('LLVM' + n for n in LLVM_LIBS))
    cobj = croot / 'objects'; cobj.mkdir(exist_ok=True)
    cflags = [*CROSS_FLAGS, '-std=c++20', '-O2', '-fno-rtti', '-fvisibility=hidden', '-Wall', '-Werror',
              *[l for l in (broot / 'compiler/flags').read_text().splitlines() if l],
              f'-isystem{ldir / "llvm/include"}', f'-isystem{lb / "include"}']
    cs = sorted((REPO / 'compiler').glob('*.cpp'))
    with ThreadPoolExecutor(int(JOBS)) as pool:
        list(pool.map(lambda s: run(CLANGXX, *cflags, '-c', s, '-o', cobj / (s.stem + '.o')), cs))
    cdylib = croot / 'libMetalCompiler.dylib'
    run(LD, '-dylib', '-arch', 'arm64e', '-platform_version', 'macos', DEPLOY, SDK_VER, '-syslibroot', SDK,
        '-dead_strip', '-S', '-x', '-install_name', '@rpath/libMetalCompiler.dylib', '-exported_symbol', '_MTLCompiler*',
        '-o', cdylib, *[cobj / (s.stem + '.o') for s in cs], broot / 'compiler/libturnip.a',
        *[lb / f'lib/libLLVM{n}.a' for n in LLVM_LIBS], '-lc++', '-lz', '-lSystem')

    print('=== STAGE 3: TurnipMetal.bundle (4 KiB ad-hoc signed) ===', flush=True)
    droot, dobj = OUT / 'driver', OUT / 'driver/objects'
    dobj.mkdir(parents=True, exist_ok=True)
    dflags = [*CROSS_FLAGS, '-std=c++20', '-O2', '-fobjc-arc', '-fno-exceptions', '-fvisibility=hidden',
              '-Wall', '-Werror', '-I', str(tree / 'include')]
    units = sorted((REPO / 'driver').rglob('*.mm'))
    with ThreadPoolExecutor(int(JOBS)) as pool:
        list(pool.map(lambda u: run(CLANGXX, *dflags, '-c', u, '-o', dobj / (u.stem + '.o')), units))
    fw = droot / 'frameworks'; (fw / 'IOGPU.framework').mkdir(parents=True, exist_ok=True)
    (fw / 'IOGPU.framework/IOGPU.tbd').write_text(IOGPU_TBD)
    exe = droot / 'TurnipMetal'
    run(LD, '-arch', 'arm64e', '-platform_version', 'macos', DEPLOY, SDK_VER, '-syslibroot', SDK,
        '-bundle', '-dead_strip', '-exported_symbol', '_OBJC_CLASS_$_TurnipMetalDevice', '-F', fw, '-o', exe,
        *[dobj / (u.stem + '.o') for u in units], broot / 'driver/libadreno.a',
        *[a for n in ('Foundation', 'CoreFoundation', 'Metal', 'IOSurface', 'IOKit', 'IOGPU') for a in ('-framework', n)],
        '-lobjc', '-lc++', '-lz', '-lSystem')
    bundle = OUT / 'TurnipMetal.bundle'
    if bundle.exists(): shutil.rmtree(bundle)
    (bundle / 'Contents/MacOS').mkdir(parents=True); (bundle / 'Contents/Resources').mkdir(parents=True)
    shutil.copyfile(REPO / 'driver/Info.plist', bundle / 'Contents/Info.plist')
    shutil.copyfile(exe, bundle / 'Contents/MacOS/TurnipMetal'); (bundle / 'Contents/MacOS/TurnipMetal').chmod(0o755)
    plugin = bundle / 'Contents/Resources/libAdrenoCompiler.dylib'
    shutil.copyfile(cdylib, plugin); plugin.chmod(0o755)
    (bundle / 'Contents/Resources/compiler.identity').write_bytes(hashlib.sha256(plugin.read_bytes() + (REPO / 'shader_abi.h').read_bytes()).digest())
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096', plugin)
    run('codesign', '--force', '--sign', '-', '--pagesize', '4096', bundle)

    print('=== STAGE 4: metal-conformance, metal-bench, metal-rays ===', flush=True)
    pout = OUT / 'programs'; pout.mkdir(parents=True, exist_ok=True)
    conf, bench = REPO / 'tests/conformance', REPO / 'bench'
    progs = {
        'metal-conformance': sorted(f for d in (conf, conf / 'cases') for f in d.iterdir() if f.suffix in ('.mm', '.cpp')),
        'metal-bench': [bench / 'Benchmark.mm'],
        'metal-rays': [bench / 'Rays.mm'],
    }
    def comp_p(src):
        o = pout / (src.stem + '.o')
        run(CLANGXX, '-target', TARGET, '-isysroot', str(SDK), '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror',
            *(['-fobjc-arc'] if src.suffix == '.mm' else []), '-c', src, '-o', o)
        return o
    all_s = [s for l in progs.values() for s in l]
    with ThreadPoolExecutor(int(JOBS)) as pool:
        pobjs = dict(zip(all_s, pool.map(comp_p, all_s)))
    fws = ('CoreGraphics', 'CoreVideo', 'Foundation', 'ImageIO', 'IOKit', 'IOSurface', 'Metal', 'QuartzCore')
    for name, lst in progs.items():
        bp = pout / name
        run(LD, '-arch', 'arm64e', '-platform_version', 'macos', DEPLOY, SDK_VER, '-syslibroot', SDK, '-o', bp,
            *[pobjs[s] for s in lst], *[a for f in fws for a in ('-framework', f)], '-lobjc', '-lc++', '-lSystem')
        run('codesign', '--force', '--sign', '-', '--pagesize', '4096', bp)

    files = {p.relative_to(bundle).as_posix(): sha256_file(p) for p in sorted(bundle.rglob('*')) if p.is_file()}
    for name in progs: files[f'programs/{name}'] = sha256_file(pout / name)
    manifest = {
        'turnipmetal': subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip(),
        'mesa': PIN_MESA['commit'], 'llvm': ver, 'chip_id': '0x44050a31', 'sdk_version': SDK_VER, 'files': files,
    }
    (OUT / 'TurnipMetal.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2), flush=True)
    print('TURNIPMETAL_W760_BUILD_SUCCESS', flush=True)

if __name__ == '__main__':
    main()
