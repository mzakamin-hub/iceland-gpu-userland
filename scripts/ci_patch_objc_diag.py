from pathlib import Path
p = Path("nm/tools/run_objc_tests.py")
s = p.read_text()
old = (
    '        for chip in ("a740", "a840"):\n'
    '            print(f"== mock device {chip}", flush=True)\n'
    '            if subprocess.run([str(bin_path)], env={**os.environ, "NM_V2_MOCK_DEVICE": chip}).returncode != 0:\n'
    '                failed.append(chip)'
)
new = (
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
assert s.count(old) == 1, f"expected 1 match in run_objc_tests.py, got {s.count(old)}"
s = s.replace('"-DNM_V2_HOST_TEST=1",', '"-g", "-DNM_V2_HOST_TEST=1",', 1)
p.write_text(s.replace(old, new, 1))
print("Patched run_objc_tests.py with -g and lldb crash diagnostics")
