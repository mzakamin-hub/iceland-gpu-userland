#!/usr/bin/env python3
"""Give Turnip's dylib a Mach-O UUID made from its build profile's source_id, so two builds of the same inputs carry the same LC_UUID.

UniXNU's builtin-build-profile.json names Turnip's compiler source: the Mesa revision, the patched tree, the extra sources, the compiler,
the build options and the build script (scripts/build-turnip-darwin.py), hashed into source_id. The LC_UUID is what keys the shader caches
on the tablet: ir3's disk cache takes it as its build id (UniXNU patches/mesa/ir3-darwin-build-id.patch), the plugin's gpu-build.json
"cache_build" is the runtime id plus it (scripts/build-adreno-metal-plugin.py), and Shader Cache's priming ledger ends every entry with it
(AdrenoMetal PrimeShaders.h buildId()). The link is not reproducible, though: CI runs 46334116711 (kit2-gpu3) and 46498260770
(kit2-gpu4-tex) built the same source_id d09d9a77 into dylibs with LC_UUIDs 358cd03f and 7d954fed and 5.4 M differing bytes, and the
Actions cache that would have reused the first is scoped to the branch that saved it. So every new branch rebuilt Turnip and every add-on
made the tablet prime its whole system again (gpu4tex: 14 min of a core at 3.5 GHz, 6-8 W, for a change that did not touch the compiler).
With this step the UUID follows the compiler's inputs alone; a cached or rebuilt Turnip of the same inputs gives the same caches.

Run on the linker's output, before codesign (the signature covers the load commands). A thin 64-bit Mach-O with exactly one LC_UUID only.
usage: stable-turnip-uuid.py <libvulkan_freedreno.dylib> <builtin-build-profile.json> [--check]
  --check: change nothing; exit 1 unless the dylib already carries the UUID of its profile."""
import hashlib
import json
import struct
import sys

MH_MAGIC_64, LC_UUID = 0xfeedfacf, 0x1b


def derived_uuid(source_id):
    if len(source_id) != 64 or any(c not in '0123456789abcdef' for c in source_id):
        raise SystemExit('source_id is not a sha256: %r' % source_id)
    u = bytearray(hashlib.sha256(b'iceland turnip LC_UUID v1\0' + source_id.encode()).digest()[:16])
    u[6] = (u[6] & 0x0f) | 0x50     # an RFC 4122 name-based UUID (version 5 layout, variant 1)
    u[8] = (u[8] & 0x3f) | 0x80
    return bytes(u)


def uuid_offset(data):
    if len(data) < 32:
        raise SystemExit('not a Mach-O: %d bytes' % len(data))
    magic, _cpu, _sub, _ft, ncmds, sizeofcmds = struct.unpack_from('<IiiIII', data, 0)
    if magic != MH_MAGIC_64:
        raise SystemExit('not a thin 64-bit little-endian Mach-O (magic %#x)' % magic)
    at, end, found = 32, 32 + sizeofcmds, []
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, at)
        if size < 8 or at + size > end:
            raise SystemExit('load command at %#x runs past the header' % at)
        if cmd == LC_UUID:
            if size != 24:
                raise SystemExit('LC_UUID of %d bytes' % size)
            found.append(at + 8)
        at += size
    if len(found) != 1:
        raise SystemExit('%d LC_UUID commands' % len(found))
    return found[0]


def text(u):
    h = u.hex()
    return ('%s-%s-%s-%s-%s' % (h[:8], h[8:12], h[12:16], h[16:20], h[20:])).upper()


def main():
    args = [a for a in sys.argv[1:] if a != '--check']
    check = '--check' in sys.argv[1:]
    if len(args) != 2:
        raise SystemExit(__doc__)
    dylib, profile = args
    source_id = json.load(open(profile))['source_id']
    want = derived_uuid(source_id)
    data = bytearray(open(dylib, 'rb').read())
    at = uuid_offset(data)
    have = bytes(data[at:at + 16])
    if check:
        ok = have == want
        print('%s: LC_UUID %s %s the one of source_id %s (%s)' % (dylib, text(have), 'is' if ok else 'is NOT', source_id[:16], text(want)))
        sys.exit(0 if ok else 1)
    if have == want:
        print('%s: LC_UUID already %s (source_id %s)' % (dylib, text(want), source_id[:16]))
        return
    data[at:at + 16] = want
    with open(dylib, 'r+b') as f:
        f.seek(at)
        f.write(want)
    print('%s: LC_UUID %s -> %s (source_id %s); sign it again before use' % (dylib, text(have), text(want), source_id[:16]))


main()
