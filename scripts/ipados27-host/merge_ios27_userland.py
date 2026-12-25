#!/usr/bin/env python3
"""Merge the CI-built iPadOS 27 userland artifact into the local GPU addon and trust cache."""
import argparse
import os
import hashlib
import json
import pathlib
import struct
import subprocess
import sys
import zlib

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
TRUST_TOOL = ROOT / 'repo/UniXNU/scripts/trust-append-module.py'
PREFIXES = ('xpc/', 'wifi-bin/', 'bluetooth-bin/', 'bluetooth-lib/', 'audio/', 'firmware/', 'media/')
ADDON_RENAMES = {
    'firmware/aw88461_tb710fu.bin': 'EFI/UniXNU/firmware/Adsp/aw88461_tb710fu.bin',
    'firmware/vpu33_4v.mbn': 'EFI/UniXNU/firmware/Video/vpu33_4v.mbn',
}
EXECUTABLES = {
    'wifi-bin/unixnu-wpa_supplicant',
    'wifi-bin/backboardd',
    'wifi-bin/unixnu-autolock',
    'wifi-bin/unixnu-mediaserve',
    'wifi-bin/unixnu-anisetted',
    'bluetooth-lib/UniXNUBacklightMode.dylib',
    'bluetooth-lib/libunixnu_ios_auth_compat.dylib',
    'bluetooth-bin/BlueTool',
    'bluetooth-bin/bluetoothd',
    'bluetooth-lib/QcaBTType0.dylib',
    'audio/Tb710fuAudio.driver/Tb710fuAudio',
}
EXPECTED_CDHASHES = {
    'bluetooth-bin/BlueTool',
    'bluetooth-bin/bluetoothd',
    'bluetooth-lib/QcaBTType0.dylib',
    'bluetooth-lib/UniXNUBacklightMode.dylib',
    'bluetooth-lib/libunixnu_ios_auth_compat.dylib',
    'wifi-bin/backboardd',
    'wifi-bin/unixnu-autolock',
    'wifi-bin/unixnu-mediaserve',
    'wifi-bin/unixnu-anisetted',
    'wifi-bin/unixnu-wpa_supplicant',
    'audio/Tb710fuAudio.driver/Tb710fuAudio',
    'xpc/launchd.plist',
}


def pad(b):
    return b + bytes(-len(b) % 8)


def read_addon(path):
    data = pathlib.Path(path).read_bytes()
    assert data[:8] == b'NGPUADD2'
    count = struct.unpack_from('<I', data, 8)[0]
    assert struct.unpack_from('<Q', data, 16)[0] == len(data)
    at, files = 24, []
    for _ in range(count):
        plen, mode, size, packed = struct.unpack_from('<IIQQ', data, at)
        at += 24
        name = data[at:at + plen - 1].decode()
        at += (plen + 7) & ~7
        body = zlib.decompress(data[at:at + packed])
        assert len(body) == size
        at += (packed + 7) & ~7
        files.append((name, mode, body))
    assert at == len(data)
    return files


def write_addon(path, files):
    out = b''
    for name, mode, body in files:
        raw = name.encode() + b'\0'
        assert len(raw) <= 160, name
        packed = zlib.compress(body, 9)
        out += struct.pack('<IIQQ', len(raw), mode, len(body), len(packed)) + pad(raw) + pad(packed)
    pathlib.Path(path).write_bytes(b'NGPUADD2' + struct.pack('<IIQ', len(files), 0, 24 + len(out)) + out)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--userland', type=pathlib.Path, required=True)
    ap.add_argument('--addon', type=pathlib.Path, default=ROOT / 'work/restart/gpuaddon-ios27.bin')
    ap.add_argument('--trust', type=pathlib.Path, default=ROOT / 'work/restart/kernel.macho.trustcache.ios27')
    ap.add_argument('--out-addon', type=pathlib.Path, required=True)
    ap.add_argument('--out-trust', type=pathlib.Path, required=True)
    args = ap.parse_args()

    userland = args.userland.resolve()
    manifest = json.loads((userland / 'manifest.json').read_text())
    assert set(manifest['cdhashes']) == EXPECTED_CDHASHES, sorted(manifest['cdhashes'])
    hashes = list(manifest['cdhashes'].values())
    assert len(hashes) == 12 and all(len(h) == 40 for h in hashes), hashes

    old = read_addon(args.addon)
    replaced = set(ADDON_RENAMES.values())
    kept = [(n, m, b) for n, m, b in old if not n.startswith(PREFIXES) and n not in replaced]
    removed = [n for n, _, _ in old if n.startswith(PREFIXES) or n in replaced]
    files = list(kept)
    for relative in sorted(p.relative_to(userland).as_posix() for p in userland.rglob('*') if p.is_file()):
        if relative == 'manifest.json':
            continue
        body = (userland / relative).read_bytes()
        expected = manifest['files'].get(relative)
        assert expected and expected['sha256'] == hashlib.sha256(body).hexdigest(), relative
        name = ADDON_RENAMES.get(relative, relative)
        files.append((name, 0o755 if relative in EXECUTABLES else 0o644, body))
    write_addon(args.out_addon, files)
    check = read_addon(args.out_addon)
    assert [x[0] for x in check] == [x[0] for x in files]
    print(f'addon {args.out_addon}: {len(files)} entries (removed {len(removed)} old runtime entries) '
          f'sha256 {hashlib.sha256(args.out_addon.read_bytes()).hexdigest()}')

    subprocess.run([sys.executable, str(TRUST_TOOL), str(args.trust), str(args.out_trust), *hashes], check=True)
    print(f'trust {args.out_trust}: {args.out_trust.stat().st_size} bytes')


if __name__ == '__main__':
    main()
