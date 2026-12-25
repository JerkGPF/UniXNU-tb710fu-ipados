#!/usr/bin/env python3
"""Assemble canonical pid1-diagnostic CI kernel into payload + slot-A flashable images."""
import hashlib, json, os, pathlib, shutil, subprocess, sys
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
ART = pathlib.Path(os.environ.get('TB_ART', ROOT / 'work/restart/artifact-kernel75'))
PAYLOAD_DIR = pathlib.Path(os.environ.get('TB_PAYLOAD', ROOT / 'work/restart/user75_payload'))
OUT = pathlib.Path(os.environ.get('TB_OUT', ROOT / 'work/restart/user75_flashable'))
TRUSTCACHE = pathlib.Path(os.environ.get('TB_TRUSTCACHE', ROOT / 'work/restart/kernel.macho.trustcache.ios27.user75'))
GPU_ADDON = pathlib.Path(os.environ.get('TB_GPU_ADDON', ROOT / 'work/restart/gpuaddon-ios27-user75.bin'))

cands = sorted(ART.rglob('kernel.macho'))
if not cands:
    print('kernel.macho not found under', ART)
    sys.exit(2)
kernel = next((c for c in cands if c.parent.name == 'kernel'), cands[0])
print('kernel:', kernel)
print('sha256:', hashlib.sha256(kernel.read_bytes()).hexdigest())

def run(args):
    print('+', ' '.join(map(str, args)), flush=True)
    subprocess.run(list(map(str, args)), check=True)

payload_args = ['python3', ROOT / 'work/build_restart_payload.py', '--kernel', kernel, '--out-dir', PAYLOAD_DIR,
                '--trustcache', TRUSTCACHE, '--gpu-addon', GPU_ADDON]
if os.environ.get('TB_FAT_MIB'):
    payload_args += ['--fat-mib', os.environ['TB_FAT_MIB']]
run(payload_args)
payload = PAYLOAD_DIR / 'payload.img'
dst = ROOT / 'repo/UniXNU/out/tb710fu/ipados-27.0.1-24A446/tb710fu_ipados27/payload/payload.img'
shutil.copyfile(payload, dst)
run(['python3', ROOT / 'repo/UniXNU-tb710fu-ipados27-clean/tools/build-flashable.py',
     '--kernel', kernel, '--payload', payload,
     '--boot', ROOT / 'repo/UniXNU-tb710fu-iPadOS/work/out/ipados27-g5-v28/boot.img',
     '--compress', 'never', '--out', OUT])
plan = {
    'slot': 'a',
    '_comment': 'ipados-27 user83: 71GiB Data seed, audio=4 AW88461 HAL/ACF, backlight wake recovery hook, dyld 16K fixup cache, sensors standby pause, CPU/GPU governor and touch standby power tuning, CDC sensors diagnostic',
    'images': [
        {'partition': 'boot_a', 'image': str(OUT / 'boot.img')},
        {'partition': 'vendor_boot_a', 'image': str(OUT / 'vendor_boot.img')},
        {'partition': 'vbmeta_a', 'image': str(OUT / 'vbmeta.img')},
    ],
}
(OUT / 'flash-plan-min.json').write_text(json.dumps(plan, indent=2, ensure_ascii=False) + '\n')
for name in ['boot.img', 'vendor_boot.img', 'vbmeta.img']:
    p = OUT / name
    print(name, p.stat().st_size, hashlib.sha256(p.read_bytes()).hexdigest())
