#!/usr/bin/env python3
"""Finalize user110 = CI kernel + userland for GPU YCbCr->RGB conversion (NativeMetal compute shader, VtHost mode 0).

Base GPU addon = new plugin16 bundle merged over user98 addon (keeps sensors.pack/wallpapers).
"""
import hashlib, json, os, pathlib, subprocess, sys
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
RESTART = ROOT / 'work/restart'
KERNEL_ART = RESTART / 'artifact-kernel110'
USERLAND = RESTART / 'artifact-userland110'
BASE_ADDON = RESTART / 'gpuaddon-ios27-plugin16.bin'
BASE_TRUST = RESTART / 'kernel.macho.trustcache.ios27.plugin16'

assert (KERNEL_ART / 'kernel/kernel.macho').is_file(), KERNEL_ART
if not (USERLAND / 'manifest.json').is_file():
    USERLAND = KERNEL_ART / 'userland'
assert (USERLAND / 'manifest.json').is_file(), USERLAND
assert BASE_ADDON.is_file() and BASE_TRUST.is_file()

manifest = json.loads((USERLAND / 'manifest.json').read_text())
print('userland cdhashes:', manifest['cdhashes'])
print('backlight_mode_input_sha256:', manifest.get('backlight_mode_input_sha256'))
print('autolock_prefs_input_sha256:', manifest.get('autolock_prefs_input_sha256'))

subprocess.run([sys.executable, str(RESTART / 'merge_ios27_userland.py'),
    '--userland', str(USERLAND),
    '--addon', str(BASE_ADDON),
    '--trust', str(BASE_TRUST),
    '--out-addon', str(RESTART / 'gpuaddon-ios27-user110.bin'),
    '--out-trust', str(RESTART / 'kernel.macho.trustcache.ios27.user110')], check=True)

addon = RESTART / 'gpuaddon-ios27-user110.bin'
trust = RESTART / 'kernel.macho.trustcache.ios27.user110'
env = dict(os.environ)
env.update({'TB_ART': str(KERNEL_ART),
            'TB_PAYLOAD': str(RESTART / 'user110_payload'),
            'TB_OUT': str(RESTART / 'user110_flashable'),
            'TB_TRUSTCACHE': str(trust),
            'TB_GPU_ADDON': str(addon),
            'TB_FAT_MIB': '150'})
subprocess.run([sys.executable, str(RESTART / 'make_pid1diag_flashable.py')], check=True, env=env)
boot = RESTART / 'user110_flashable/boot.img'
sha = hashlib.sha256(boot.read_bytes()).hexdigest()
seed = hashlib.sha256((RESTART / 'scratch-data.img').read_bytes()).hexdigest()
assert seed.startswith('4d34212c'), seed
report = json.loads((RESTART / 'user110_payload/payload-report.json').read_text())
args = report.get('boot_args', '')
assert report.get('boot_args_bytes', 0) < 1016, report.get('boot_args_bytes')
assert 'offline-key-events=1' in args
assert 'vsync=120' in args and 'appsync=1' in args
assert 'data-persist=2' in args and 'ca-triple-buffer=1' in args
assert 'exec-env=iconservicesagent:CI_ENABLE_MPS=0' in args
print('final boot.img sha256', sha)
print('99GiB data seed sha256', seed)
print('payload boot_args_bytes', report.get('boot_args_bytes'))
