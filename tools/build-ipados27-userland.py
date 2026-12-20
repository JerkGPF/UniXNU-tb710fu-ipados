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
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WPA_ARCHIVE_SHA256 = '08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6'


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


def build_supplicant(archive, work, ath, target, pagesize):
    """Build wpa_supplicant 2.12 for iOS arm64e with the native nw_control backend.

    Mirrors drivers/Ath12kWifi/tools/build-supplicant.py and prepare-supplicant.py but
    verifies the vendored archive directly (the reference tool also demands the Linux
    and FreeBSD kernel sparse sources). The previous addon shipped a macOS-platform
    binary, which iPadOS xpcproxy refuses to exec.
    """
    if sha(archive) != WPA_ARCHIVE_SHA256:
        raise SystemExit(f'wpa_supplicant archive hash mismatch: {archive}')
    source = work / 'wpa-src'
    source.mkdir()
    with tarfile.open(archive) as package:
        for member in package.getmembers():
            relative = Path(member.name).relative_to('wpa_supplicant-2.12')
            destination = source / relative
            if member.isdir():
                destination.mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(package.extractfile(member).read())
            else:
                raise SystemExit(f'unsupported archive entry: {relative}')

    def replace(name, old, new):
        path = source / name
        text = path.read_text()
        if text.count(old) != 1:
            raise SystemExit(f'supplicant backend context changed: {name}')
        path.write_text(text.replace(old, new))

    replace('src/drivers/drivers.mak', '##### COMMON DRIVERS\n', '''##### COMMON DRIVERS

ifdef CONFIG_DRIVER_SHENG
DRV_CFLAGS += -DCONFIG_DRIVER_SHENG
DRV_OBJS += ../src/drivers/driver_sheng.o
DRV_OBJS += ../src/drivers/nw_control_client.o
DRV_OBJS += ../src/drivers/nw_control_wire.o
DRV_OBJS += ../src/drivers/nw_supplicant_frontend.o
DRV_OBJS += ../src/drivers/nw_wireless_event.o
NEED_SME=y
endif
''')
    replace('src/drivers/drivers.c', 'const struct wpa_driver_ops *const wpa_drivers[] =',
            'extern const struct wpa_driver_ops wpa_driver_sheng_ops;\n\nconst struct wpa_driver_ops *const wpa_drivers[] =')
    replace('src/drivers/drivers.c', '#ifdef CONFIG_DRIVER_NL80211\n',
            '#ifdef CONFIG_DRIVER_SHENG\n\t&wpa_driver_sheng_ops,\n#endif\n#ifdef CONFIG_DRIVER_NL80211\n')
    replace('wpa_supplicant/wpa_supplicant.c', '\tssid->auth_failures++;',
            '#ifdef CONFIG_DRIVER_SHENG\n\tnw_supplicant_auth_failed(wpa_s, reason);\n#endif\n\n\tssid->auth_failures++;')
    replace('wpa_supplicant/wpa_supplicant.c', '#include "ctrl_iface.h"',
            '#include "ctrl_iface.h"\n#ifdef CONFIG_DRIVER_SHENG\n#include "nw_supplicant_frontend.h"\n#endif')
    for relative, origin in {
        'src/drivers/driver_sheng.c': ath / 'userspace/driver_sheng.c',
        'src/drivers/nw_control_client.c': ath / 'userspace/nw_control_client.c',
        'src/drivers/nw_control_wire.c': ath / 'src/nw_control_wire.c',
        'src/drivers/nw_supplicant_frontend.c': ath / 'userspace/nw_supplicant_frontend.c',
        'src/drivers/nw_wireless_event.c': ath / 'userspace/nw_wireless_event.c',
        'src/l2_packet/l2_packet_sheng.c': ath / 'userspace/l2_packet_sheng.c',
        'wpa_supplicant/.config': ath / 'userspace/supplicant.config',
    }.items():
        link = source / relative
        if link.exists() or link.is_symlink():
            link.unlink()
        link.symlink_to(origin.resolve())

    output = work / 'wpa-ios'
    output.mkdir()
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    link_flags = ['-target', 'arm64e-apple-ios27.0', '-isysroot', sdk]
    flags = ['-O2', '-g', '-Wall', '-MMD', '-Werror=implicit-function-declaration',
             '-I' + str(ath / 'include'), '-I' + str(ath / 'userspace'),
             '-I' + str(source / 'wpa_supplicant')] + link_flags
    compiler = shutil.which('clang')
    if not compiler:
        raise SystemExit('clang is required for wpa_supplicant')
    command = ['make', f'-j{os.cpu_count() or 4}', 'wpa_supplicant', 'V=1', f'CC={compiler}',
               f'BUILDDIR={output}', f'EXTRA_CFLAGS={shlex.join(flags)}', f'LDFLAGS={shlex.join(link_flags)}']
    with (output / 'build.log').open('w') as log:
        subprocess.run([str(p) for p in command], cwd=source / 'wpa_supplicant', stdout=log, stderr=subprocess.STDOUT, check=True)
    binary = source / 'wpa_supplicant/wpa_supplicant'
    if not binary.is_file():
        raise SystemExit('supplicant build did not produce a binary')
    return binary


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

    for required in ('bluetoothd', 'launchd.plist', 'foreground_user_endpoints.plist', 'wpa_supplicant-2.12.tar.gz'):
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
        shutil.copyfile(build_supplicant(inputs / 'wpa_supplicant-2.12.tar.gz', work,
                                         ROOT / 'drivers/Ath12kWifi', 'ios', int(args.pagesize)), supplicant)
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
        # sign_launchd_cache writes out/xpc/launchd.plist.sig beside the cache already.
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
