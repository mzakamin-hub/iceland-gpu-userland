from pathlib import Path

p = Path("nm/tools/run_objc_tests.py")
s = p.read_text()

old_diag = (
    '        for chip in ("a740", "a840"):\n'
    '            print(f"== mock device {chip}", flush=True)\n'
    '            if subprocess.run([str(bin_path)], env={**os.environ, "NM_V2_MOCK_DEVICE": chip}).returncode != 0:\n'
    '                failed.append(chip)'
)
new_diag = (
    '        import glob, signal\n'
    '        for chip in ("a740", "a840"):\n'
    '            print(f"== mock device {chip}", flush=True)\n'
    '            r = subprocess.run([str(bin_path)], env={**os.environ, "NM_V2_MOCK_DEVICE": chip})\n'
    '            if r.returncode != 0:\n'
    '                sig = f" ({signal.Signals(-r.returncode).name})" if r.returncode < 0 else ""\n'
    '                print(f"DIAG {chip} rc={r.returncode}{sig}", flush=True)\n'
    '                subprocess.run(\n'
    '                    ["lldb", "--batch", "-o", "run", "-o", "bt 30", "-o", "thread backtrace all", "-o", "quit", "--", str(bin_path)],\n'
    '                    env={**os.environ, "NM_V2_MOCK_DEVICE": chip},\n'
    '                    timeout=120,\n'
    '                )\n'
    '                ips = sorted(glob.glob(os.path.expanduser("~/Library/Logs/DiagnosticReports/*nmv2_objc_runtime_test*.ips")))\n'
    '                if ips:\n'
    '                    print(f"DIAG ips={ips[-1]}", flush=True)\n'
    '                    print(Path(ips[-1]).read_text(errors="replace")[:6000], flush=True)\n'
    '                failed.append(chip)'
)
assert s.count(old_diag) == 1, f"expected 1 diag match, got {s.count(old_diag)}"
s = s.replace(old_diag, new_diag, 1)

old_flags = '"-DNM_V2_HOST_TEST=1",'
assert s.count(old_flags) == 1, f"expected 1 flags match, got {s.count(old_flags)}"
s = s.replace(old_flags, '"-g", "-DNM_V2_HOST_TEST=1",', 1)

old_cargo = '                "host-mock",\n            ],'
new_cargo = '                "host-mock",\n                "--release",\n            ],'
assert s.count(old_cargo) == 1, f"expected 1 cargo match, got {s.count(old_cargo)}"
s = s.replace(old_cargo, new_cargo, 1)

old_lib = 'cargo_target / "debug/libnative_metal_v2_ffi.a"'
new_lib = 'cargo_target / "release/libnative_metal_v2_ffi.a"'
assert s.count(old_lib) == 1, f"expected 1 lib match, got {s.count(old_lib)}"
s = s.replace(old_lib, new_lib, 1)

p.write_text(s)
print("Patched run_objc_tests.py: --release FFI + -g + lldb + top-of-ips diagnostics (no test source edits)")
