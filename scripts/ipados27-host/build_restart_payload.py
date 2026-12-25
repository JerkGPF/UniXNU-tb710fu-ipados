#!/usr/bin/env python3
"""Build the raw-kernel FAT16 payload and UNXNFAT1 image for the new-repo restart."""
import argparse
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
WORK = ROOT / 'work'
TREESCRIPTS = ROOT / 'repo/UniXNU/scripts'
TCBIN = WORK / 'tcbin'
CHECK_FAT = WORK / 'restartwt/tools/check_payload_fat.py'


def sha(path):
    h = hashlib.sha256()
    with pathlib.Path(path).open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, **kw):
    print('+', ' '.join(map(str, cmd)))
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def mtype(fat, path):
    return subprocess.run(['mtype', '-i', str(fat), '::/' + path],
                          check=True, capture_output=True).stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--board', type=pathlib.Path, default=WORK / 'restartwt/board.toml')
    ap.add_argument('--kernel', type=pathlib.Path, required=True)
    ap.add_argument('--adt', type=pathlib.Path, default=WORK / 'restart/kernel.macho.adt')
    ap.add_argument('--trustcache', type=pathlib.Path, default=WORK / 'restart/kernel.macho.trustcache')
    ap.add_argument('--vroot', type=pathlib.Path, default=WORK / 'restart/kernel.macho.vroot')
    ap.add_argument('--data-seed', type=pathlib.Path, default=WORK / 'restart/scratch-data.img')
    ap.add_argument('--gpu-addon', type=pathlib.Path,
                    default=WORK / 'restartwt/assets/verified/v55-nativemetal-touch-wifi-bt.gpuaddon')
    ap.add_argument('--out-dir', type=pathlib.Path, default=WORK / 'restart/out')
    ap.add_argument('--fat-mib', type=int, default=144)
    ap.add_argument('--data-reset', action='store_true',
                    help='append data-reset=1 for a one-time Data store initialization')
    args = ap.parse_args()

    sys.path.insert(0, str(WORK / 'restartwt/tools'))
    from tb710fu_bootargs import load_boot_args
    boot_args = load_boot_args(args.board, data_reset=args.data_reset)
    assert len(boot_args.encode()) < 1016, len(boot_args.encode())
    assert all(32 <= ord(c) <= 126 for c in boot_args)

    kernel = args.kernel.resolve()
    for name, path in (('kernel', kernel), ('adt', args.adt), ('trustcache', args.trustcache),
                       ('vroot', args.vroot), ('data-seed', args.data_seed),
                       ('gpu-addon', args.gpu_addon)):
        if not path.is_file():
            raise SystemExit(f'{name} not found: {path}')
    if args.gpu_addon.read_bytes()[:8] != b'NGPUADD2':
        raise SystemExit(f'gpu addon is not NGPUADD2: {args.gpu_addon}')
    if b'GpuAddon' not in args.adt.read_bytes():
        raise SystemExit('ADT /chosen/memory-map is missing GpuAddon')

    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    fat = out / 'payload.fat'
    payload = out / 'payload.img'
    toml_path = out / 'unixnu.toml'

    toml_path.write_text(f'''version = 1
[boot]
timeout = 3
default = "xnu"
[kits]
autoload = false
[[entry]]
id = "xnu"
title = "TB710FU iPadOS 27 (24A446)"
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{boot_args}"
[[entry]]
id = "install"
title = "Install and boot (reset Data)"
confirm = "ERASE all iPadOS user data and install again?"
confirm_titles = ["Erase Data and boot"]
confirm_args = ["data-reset=1"]
type = "xnu"
path = "Payloads/kernel.macho"
initrd = "Payloads/scratch-data.img"
args = "{boot_args}"
[[entry]]
id = "reset"
title = "Restart"
type = "action"
action = "reset"
[[entry]]
id = "shutdown"
title = "Power off"
type = "action"
action = "shutdown"
''', encoding='utf-8')

    fat_kib = args.fat_mib * 1024
    if fat.exists():
        fat.unlink()
    run(['dd', 'if=/dev/zero', f'of={fat}', 'bs=1024', f'count={fat_kib}', 'status=none'])
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1', TZ='UTC')
    run(['mkfs.fat', '-F16', '-s', '8', '-n', 'UNIXNU', str(fat)], env=env)
    for d in ('::/EFI', '::/EFI/UniXNU', '::/EFI/UniXNU/Payloads'):
        subprocess.run(['mmd', '-i', str(fat), d], env=env, capture_output=True)
    entries = [
        ('EFI/UniXNU/Payloads/kernel.macho.adt', args.adt),
        ('EFI/UniXNU/unixnu.toml', toml_path),
        ('EFI/UniXNU/Payloads/kernel.macho.vroot', args.vroot),
        ('EFI/UniXNU/Payloads/kernel.macho.trustcache', args.trustcache),
        ('EFI/UniXNU/Payloads/kernel.macho.gpuaddon', args.gpu_addon),
        ('EFI/UniXNU/Payloads/scratch-data.img', args.data_seed),
        ('EFI/UniXNU/Payloads/kernel.macho', kernel),
    ]
    for rel, src in entries:
        run(['mcopy', '-D', 'o', '-i', str(fat), str(src), '::/' + rel], env=env)
    for rel, src in entries:
        got = mtype(fat, rel)
        want = pathlib.Path(src).read_bytes()
        if got != want:
            raise SystemExit(f'readback mismatch: {rel} ({len(got)} vs {len(want)})')
        print(f'OK {rel}: {len(got)} B sha={hashlib.sha256(got).hexdigest()[:16]}')
    run([sys.executable, str(CHECK_FAT), str(fat)])

    # UNXNFAT1 encode with the real TianoCompress (not the broken ~/.local shim).
    if not (TCBIN / 'TianoCompress').is_file():
        raise SystemExit(f'missing real TianoCompress: {TCBIN / "TianoCompress"}')
    old_path = os.environ.get('PATH', '')
    os.environ['PATH'] = str(TCBIN) + os.pathsep + old_path
    sys.path.insert(0, str(TREESCRIPTS))
    from unixnu import ramdisk
    if payload.exists():
        payload.unlink()
    ramdisk.encode(fat, payload, TCBIN)
    with tempfile.TemporaryDirectory(prefix='verify-decode-', dir=out) as td:
        decoded = pathlib.Path(td) / 'decoded.fat'
        ramdisk.decode(payload, decoded, TCBIN)
        if sha(decoded) != sha(fat):
            raise SystemExit('UNXNFAT1 decode roundtrip differs from source FAT')
    report = {
        'kernel_sha256': sha(kernel), 'kernel_bytes': kernel.stat().st_size,
        'adt_sha256': sha(args.adt), 'adt_bytes': args.adt.stat().st_size,
        'trustcache_sha256': sha(args.trustcache), 'trustcache_bytes': args.trustcache.stat().st_size,
        'vroot_sha256': sha(args.vroot), 'vroot_bytes': args.vroot.stat().st_size,
        'data_seed_sha256': sha(args.data_seed), 'data_seed_bytes': args.data_seed.stat().st_size,
        'gpu_addon_sha256': sha(args.gpu_addon), 'gpu_addon_bytes': args.gpu_addon.stat().st_size,
        'boot_args_bytes': len(boot_args.encode()), 'boot_args': boot_args,
        'fat_bytes': fat.stat().st_size, 'fat_sha256': sha(fat),
        'payload_bytes': payload.stat().st_size, 'payload_sha256': sha(payload),
    }
    import json
    (out / 'payload-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
