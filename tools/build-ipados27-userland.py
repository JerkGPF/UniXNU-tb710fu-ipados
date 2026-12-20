#!/usr/bin/env python3
"""Build the signed iPadOS 27 Wi-Fi/Bluetooth userland overlay on macOS.

Outputs the layout the kernel mounts over sealed system paths (XNU patch 0037):
  xpc/launchd.plist[.sig]           merged launchd cache (stock jobs + supplicant + BlueTool overrides)
  xpc/foreground_user_endpoints.plist
  wifi-bin/unixnu-wpa_supplicant    signed WPA supplicant for /usr/libexec
  bluetooth-lib/QcaBTType0.dylib    native capability adapter for the 24A446 bluetoothd
  bluetooth-bin/{BlueTool,bluetoothd,QcaBluetooth.runtime}
  manifest.json                     cdhashes for the trust cache and sha256 identities

QcaBluetooth provides the patched bluetoothd/BlueTool/QcaBTType0 builder. The
original 24A446 binaries and launchd cache are vendored inputs (assets/ipados27).
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, cwd=None):
    subprocess.run([str(part) for part in command], check=True, cwd=cwd)


def load_runtime_builder(unixnu):
    path = Path(unixnu) / 'scripts/build-boot-runtime.py'
    if not path.is_file():
        raise SystemExit(f'build-boot-runtime.py missing: {path}')
    spec = importlib.util.spec_from_file_location('build_boot_runtime', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def cdhash(path, detached=None):
    options = ['--detached', str(detached)] if detached else []
    run(['codesign', '--verify', '--strict', *options, str(path)])
    detail = subprocess.run(['codesign', '--display', '--verbose=4', *options, str(path)],
                            check=True, capture_output=True, text=True).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit('no CDHash for ' + str(path))
    return match[1]


def sign_supplicant(binary, work):
    entitlements = work / 'supplicant.entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({'com.apple.private.security.no-container': True}))
    run(['codesign', '--force', '--sign', '-', '--pagesize', '4096',
         '--identifier', 'org.unixnu.wifi.supplicant',
         '--entitlements', str(entitlements), str(binary)])
    run(['codesign', '--verify', '--strict', str(binary)])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qca-bluetooth', type=Path, required=True)
    parser.add_argument('--unixnu', type=Path, required=True)
    parser.add_argument('--inputs', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--pagesize', choices=('4096', '16384'), default='4096')
    args = parser.parse_args()

    qca = args.qca_bluetooth.resolve()
    inputs = args.inputs.resolve()
    out = args.out.resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    runtime = load_runtime_builder(args.unixnu)

    for required in ('bluetoothd', 'launchd.plist', 'foreground_user_endpoints.plist', 'unixnu-wpa_supplicant'):
        if not (inputs / required).is_file():
            raise SystemExit(f'missing vendored input: {inputs / required}')

    with tempfile.TemporaryDirectory(prefix='ipados27-userland-') as td:
        work = Path(td)
        bt_build = work / 'bt'
        run([sys.executable, qca / 'tools/build-userland.py', bt_build,
             '--bluetoothd', inputs / 'bluetoothd', '--os', 'ios27', '--pagesize', args.pagesize])
        bt_report = json.loads((bt_build / 'report.json').read_text())
        if bt_report['native_input_sha256'] != sha(inputs / 'bluetoothd'):
            raise SystemExit('QcaBluetooth built against a different bluetoothd')

        (out / 'bluetooth-bin').mkdir()
        (out / 'bluetooth-lib').mkdir()
        (out / 'wifi-bin').mkdir()
        (out / 'xpc').mkdir()

        for source, dest in (('bin/BlueTool', 'bluetooth-bin/BlueTool'),
                             ('bin/bluetoothd', 'bluetooth-bin/bluetoothd'),
                             ('lib/QcaBTType0.dylib', 'bluetooth-lib/QcaBTType0.dylib')):
            target = out / dest
            shutil.copyfile(bt_build / source, target)
            target.chmod(0o755)
        marker = {
            'native_input_sha256': bt_report['native_input_sha256'],
            'files': {name: item['sha256'] for name, item in bt_report['files'].items()},
        }
        (out / 'bluetooth-bin/QcaBluetooth.runtime').write_text(json.dumps(marker, sort_keys=True) + '\n')

        supplicant = out / 'wifi-bin/unixnu-wpa_supplicant'
        shutil.copyfile(inputs / 'unixnu-wpa_supplicant', supplicant)
        supplicant.chmod(0o755)
        sign_supplicant(supplicant, work)

        daemons = work / 'daemons'
        daemons.mkdir()
        job = {
            'Label': 'org.unixnu.wifi.supplicant',
            'ProgramArguments': [
                '/usr/libexec/unixnu-wpa_supplicant', '-Dsheng', '-ien0',
                '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s',
            ],
            'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 3,
            'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive',
        }
        (daemons / 'org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))
        cache = out / 'xpc/launchd.plist'
        merge = runtime.merge_launchd_cache(inputs / 'launchd.plist', daemons, cache,
                                            job_overrides=bt_report['launchd_job_overrides'])
        # Pinned UniXNU 0c1bac3d hardcodes the 4096-byte page (the TB710FU page size).
        signature = runtime.sign_launchd_cache(cache)
        shutil.copyfile(cache.with_suffix('.plist.sig'), out / 'xpc/launchd.plist.sig')
        shutil.copyfile(inputs / 'foreground_user_endpoints.plist', out / 'xpc/foreground_user_endpoints.plist')

        hashes = {
            'bluetooth-bin/BlueTool': cdhash(out / 'bluetooth-bin/BlueTool'),
            'bluetooth-bin/bluetoothd': cdhash(out / 'bluetooth-bin/bluetoothd'),
            'bluetooth-lib/QcaBTType0.dylib': cdhash(out / 'bluetooth-lib/QcaBTType0.dylib'),
            'wifi-bin/unixnu-wpa_supplicant': cdhash(out / 'wifi-bin/unixnu-wpa_supplicant'),
            'xpc/launchd.plist': signature['cdhash'],
        }
        files = {}
        for relative in sorted(p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_file()):
            files[relative] = {'sha256': sha(out / relative), 'bytes': (out / relative).stat().st_size}
        manifest = {
            'target': 'arm64e-apple-ios27.0',
            'pagesize': int(args.pagesize),
            'bluetoothd_input_sha256': sha(inputs / 'bluetoothd'),
            'launchd_merge': {key: merge[key] for key in ('original_jobs', 'added_jobs', 'job_overrides')},
            'cdhashes': hashes,
            'files': files,
        }
        (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        print(json.dumps(manifest, indent=2))
        print('cdhashes: ' + ' '.join(hashes.values()))


if __name__ == '__main__':
    main()
