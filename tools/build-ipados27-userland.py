#!/usr/bin/env python3
"""Build the signed iPadOS 27 Wi-Fi/Bluetooth userland overlay on macOS.

Outputs the layout the kernel mounts over sealed system paths (XNU patch 0037):
  xpc/launchd.plist[.sig]           merged launchd cache (stock jobs + supplicant + BlueTool overrides)
  xpc/foreground_user_endpoints.plist
  wifi-bin/unixnu-wpa_supplicant    signed WPA supplicant for /usr/libexec
  wifi-bin/backboardd               signed 24A446 backboardd with the BacklightMode hook
  bluetooth-lib/UniXNUBacklightMode.dylib  backboardd hook selecting physical BLControl (not VMBLControl)
  bluetooth-lib/QcaBTType0.dylib    native capability adapter for the 24A446 bluetoothd
  bluetooth-bin/{BlueTool,bluetoothd,QcaBluetooth.runtime}
  manifest.json                     cdhashes for the trust cache and sha256 identities

QcaBluetooth provides the patched bluetoothd/BlueTool/QcaBTType0 builder. The
original 24A446 binaries and launchd cache are vendored inputs (assets/ipados27).
backboardd is patched the same way UniXNU's appsync runtime does it: the
Foundation dependency is renamed to the re-exporting hook dylib, then re-signed
with the original identifier/entitlements preserved.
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
import struct
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WPA_ARCHIVE_SHA256 = '08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6'
BACKBOARDD_SHA256 = 'fbba7fd2925990dd859b24629ecab5cdbf6f2fac8c1c357ec0f9e412ded75559'
BACKLIGHT_MODE_SHA256 = '3e2dfe6046c5572f98e60d4a53eefcfd68d62449c87da75b564d45e4b3ba944c'
AUTOLOCK_PREFS_SHA256 = '5341003e17ffb49b85fff258d3e9652027116bcc0a1706d84e209422569af5df'
MEDIA_SERVER_SHA256 = '0ab85128c0e3b67cf75dd1cfb7dfe0b43a7ade3b610abce617b53f5428a6bce0'
BACKLIGHT_DYLIB = '/usr/lib/UniXNUBacklightMode.dylib'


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


def add_dylib(data, name, expected_sha256):
    """Point the Foundation dependency at a dylib that re-exports Foundation (UniXNU appsync/macho.py)."""
    if hashlib.sha256(data).hexdigest() != expected_sha256:
        raise SystemExit('OS executable does not match the 24A446 source pin')
    if len(data) < 32:
        raise SystemExit('truncated Mach-O header')
    magic, cpu, subtype, kind, count, size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0x80000002, 2):
        raise SystemExit('expected an arm64e MH_EXECUTE image')
    end = 32 + size
    if end > len(data):
        raise SystemExit('truncated load commands')
    at, replacements = 32, []
    foundation = b'/System/Library/Frameworks/Foundation.framework/Foundation'
    for _ in range(count):
        if at + 8 > end:
            raise SystemExit('truncated load command')
        command, length = struct.unpack_from('<II', data, at)
        if length < 8 or length % 8 or at + length > end:
            raise SystemExit('invalid load command size')
        if command in (0xc, 0x80000018, 0x8000001f, 0x80000023):
            if length < 24:
                raise SystemExit('truncated dependency')
            offset = struct.unpack_from('<I', data, at + 8)[0]
            if not 24 <= offset < length:
                raise SystemExit('invalid dependency name offset')
            if data[at + offset:at + length].split(b'\0', 1)[0] == name.encode():
                raise SystemExit('dependency already present')
            if data[at + offset:at + length].split(b'\0', 1)[0] == foundation:
                if command != 0xc:
                    raise SystemExit('Foundation is not a required dependency')
                replacements.append((at + offset, length - offset))
        at += length
    if at != end:
        raise SystemExit('load command count differs from size')
    raw = name.encode() + b'\0'
    if len(replacements) != 1:
        raise SystemExit('expected exactly one Foundation dependency')
    start, length = replacements[0]
    if len(raw) > length:
        raise SystemExit('adapter path does not fit the dependency command')
    result = bytearray(data)
    result[start:start + length] = raw.ljust(length, b'\0')
    return bytes(result)


def codesign_detail(path):
    result = subprocess.run(['codesign', '-d', '--verbose=4', str(path)],
                            check=True, capture_output=True, text=True).stderr
    return {name: re.search(r'^' + key + r'=(.+)$', result, re.M)[1]
            for name, key in (('cdhash', 'CDHash'), ('identifier', 'Identifier'))}


def codesign_entitlements(path):
    result = subprocess.run(['codesign', '-d', '--entitlements', ':-', str(path)],
                            check=True, capture_output=True, text=True).stdout
    return plistlib.loads(result.encode()) if result.strip() else {}


def build_backlight_mode(inputs, work, out, pagesize):
    """Build the backboardd BacklightMode hook and patch the 24A446 backboardd.

    ADT vmm-present makes MobileGestalt answer IsVirtualDevice, so iPadOS 27 CoreBrightness
    selects VMBLControl, which drops every brightness request. The hook changes only
    backboardd's initBLControl: to call the physical mode (1 instead of 3).
    """
    if sha(inputs / 'backboardd') != BACKBOARDD_SHA256:
        raise SystemExit('vendored backboardd hash mismatch')
    if sha(inputs / 'BacklightMode.m') != BACKLIGHT_MODE_SHA256:
        raise SystemExit('vendored BacklightMode.m hash mismatch')
    if sha(inputs / 'AutoLockPrefs.m') != AUTOLOCK_PREFS_SHA256:
        raise SystemExit('vendored AutoLockPrefs.m hash mismatch')
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    dylib = out / 'bluetooth-lib/UniXNUBacklightMode.dylib'
    flags = ['-target', 'arm64e-apple-ios27.0', '-isysroot', sdk, '-fobjc-arc', '-O2',
             '-Wall', '-Wextra', '-Werror', '-framework', 'Foundation', '-framework', 'CoreFoundation',
             '-framework', 'IOKit']
    run(['xcrun', 'clang', *flags, '-dynamiclib', inputs / 'BacklightMode.m',
         '-install_name', BACKLIGHT_DYLIB, '-Wl,-reexport_framework,Foundation',
         '-Wl,-compatibility_version,3000', '-Wl,-current_version,5027.0.69', '-o', dylib])
    run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
         '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.backlightmode', dylib])
    run(['codesign', '--verify', '--strict', dylib])

    before = codesign_detail(inputs / 'backboardd')
    before_entitlements = codesign_entitlements(inputs / 'backboardd')
    target = out / 'wifi-bin/backboardd'
    target.write_bytes(add_dylib((inputs / 'backboardd').read_bytes(), BACKLIGHT_DYLIB, BACKBOARDD_SHA256))
    target.chmod(0o755)
    run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
         '--digest-algorithm', 'sha256', '--preserve-metadata=identifier,entitlements,flags', target])
    run(['codesign', '--verify', '--strict', target])
    after = codesign_detail(target)
    if after['identifier'] != before['identifier']:
        raise SystemExit('backboardd identifier changed')
    if codesign_entitlements(target) != before_entitlements:
        raise SystemExit('backboardd entitlements changed')
    # Early auto-lock preference writer, started as a LaunchDaemon (mobile user) in the
    # boot daemon batch so SBAutoLockTime is on disk before SpringBoard reads it.
    tool = out / 'wifi-bin/unixnu-autolock'
    tool_flags = ['-target', 'arm64e-apple-ios27.0', '-isysroot', sdk, '-fobjc-arc', '-O2',
                  '-Wall', '-Wextra', '-Werror', '-framework', 'Foundation', '-framework',
                  'CoreFoundation']
    run(['xcrun', 'clang', *tool_flags, inputs / 'AutoLockPrefs.m', '-o', tool])
    tool.chmod(0o755)
    run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
         '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.autolock', tool])
    run(['codesign', '--verify', '--strict', tool])
    print(f'patched backboardd: {target} ({target.stat().st_size} B), hook {dylib}, autolock {tool}')

    # Loopback-only media test server for Safari (Files app crashes on this port): serves
    # /private/var/ngpu/media at http://127.0.0.1:8765/ so video/audio decode can be verified offline.
    if sha(inputs / 'MediaServer.c') != MEDIA_SERVER_SHA256:
        raise SystemExit('vendored MediaServer.c hash mismatch')
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    server = out / 'wifi-bin/unixnu-mediaserve'
    run(['xcrun', 'clang', '-target', 'arm64e-apple-ios27.0', '-isysroot', sdk, '-O2',
         '-Wall', '-Wextra', '-Werror', inputs / 'MediaServer.c', '-o', server])
    server.chmod(0o755)
    run(['codesign', '--force', '--sign', '-', '--pagesize', str(pagesize),
         '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.mediaserve', server])
    run(['codesign', '--verify', '--strict', server])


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

    for required in ('bluetoothd', 'backboardd', 'BacklightMode.m', 'AutoLockPrefs.m', 'MediaServer.c', 'launchd.plist',
                     'foreground_user_endpoints.plist', 'wpa_supplicant-2.12.tar.gz',
                     'aw88461_tb710fu.bin', 'vpu33_4v.mbn'):
        if not (inputs / required).is_file():
            raise SystemExit(f'missing vendored input: {inputs / required}')
    if not (inputs / 'media/index.html').is_file():
        raise SystemExit(f'missing offline media page: {inputs / "media/index.html"}')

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
        build_backlight_mode(inputs, work, out, int(args.pagesize))

        # Apple ID / iCloud / APNs compatibility runtime (software anisette + DYLD_INTERPOSE auth hooks).
        # The kernel injects libunixnu_ios_auth_compat.dylib into the allowlisted platform daemons and
        # the early anisetted daemon serves the Apple auth endpoints without Apple SEP hardware.
        auth_build = work / 'apple-auth'
        run([sys.executable, ROOT / 'tools/apple-auth-compat/build.py', auth_build, 'ios27',
             '--pagesize', args.pagesize])
        auth_report = json.loads((auth_build / 'report.json').read_text())
        auth_dylib = out / 'bluetooth-lib/libunixnu_ios_auth_compat.dylib'
        shutil.copyfile(auth_build / 'lib/libunixnu_ios_auth_compat.dylib', auth_dylib)
        auth_dylib.chmod(0o755)
        auth_bin = out / 'wifi-bin/unixnu-anisetted'
        shutil.copyfile(auth_build / 'bin/unixnu-anisetted', auth_bin)
        auth_bin.chmod(0o755)

        # CoreAudio speaker/microphone HAL plug-in (iOS driver bundle, flat layout)
        # and the Awinic AW88461 ACF profile the kernel audio service replays.
        audio_hal = work / 'audio-hal'
        run([sys.executable, ROOT / 'scripts/build-tb710fu-audio-hal.py',
             audio_hal, 'arm64e-apple-ios27.0'])
        audio_bundle = audio_hal / 'Tb710fuAudio.driver'
        shutil.copytree(audio_bundle, out / 'audio/Tb710fuAudio.driver')
        shutil.copytree(inputs / 'media', out / 'media')
        (out / 'firmware').mkdir()
        shutil.copyfile(inputs / 'aw88461_tb710fu.bin', out / 'firmware/aw88461_tb710fu.bin')
        if sha(inputs / 'vpu33_4v.mbn') != '55a609c982d0c9da2066ad38e8bf858ea48ee80d3c3f4a63bdb776883f2d9f7f':
            raise SystemExit('vpu33_4v.mbn firmware hash mismatch')
        shutil.copyfile(inputs / 'vpu33_4v.mbn', out / 'firmware/vpu33_4v.mbn')

        daemons = work / 'daemons'
        daemons.mkdir()
        shutil.copyfile(auth_build / 'daemons/org.unixnu.anisetted.plist',
                        daemons / 'org.unixnu.anisetted.plist')
        job = {
            'Label': 'org.unixnu.wifi.supplicant',
            'ProgramArguments': [
                '/usr/libexec/unixnu-wpa_supplicant', '-Dsheng', '-ien0',
                '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-d',
                '-f/private/var/ngpu/wpa.log',
            ],
            'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 3,
            'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive',
            # -f uses wpa_supplicant's line-buffered debug file (CONFIG_DEBUG_FILE);
            # read with the CDC shell `cat /private/var/ngpu/wpa.log`.
            'StandardErrorPath': '/private/var/ngpu/wpa.err',
        }
        (daemons / 'org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))
        autolock_job = {
            'Label': 'org.unixnu.autolock',
            'ProgramArguments': ['/usr/libexec/unixnu-autolock'],
            'RunAtLoad': True, 'UserName': 'mobile', 'ProcessType': 'Standard',
            'ThrottleInterval': 1,
        }
        (daemons / 'org.unixnu.autolock.plist').write_bytes(plistlib.dumps(autolock_job))
        media_job = {
            'Label': 'org.unixnu.mediaserve',
            'ProgramArguments': ['/usr/libexec/unixnu-mediaserve'],
            'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 2,
            'UserName': 'root', 'ProcessType': 'Interactive',
            'StandardOutPath': '/private/var/log/unixnu-media.log',
            'StandardErrorPath': '/private/var/log/unixnu-media.log',
        }
        (daemons / 'org.unixnu.mediaserve.plist').write_bytes(plistlib.dumps(media_job))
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
            'bluetooth-lib/UniXNUBacklightMode.dylib': cdhash(out / 'bluetooth-lib/UniXNUBacklightMode.dylib'),
            'bluetooth-lib/libunixnu_ios_auth_compat.dylib': cdhash(out / 'bluetooth-lib/libunixnu_ios_auth_compat.dylib'),
            'wifi-bin/backboardd': cdhash(out / 'wifi-bin/backboardd'),
            'wifi-bin/unixnu-autolock': cdhash(out / 'wifi-bin/unixnu-autolock'),
            'wifi-bin/unixnu-mediaserve': cdhash(out / 'wifi-bin/unixnu-mediaserve'),
            'wifi-bin/unixnu-anisetted': cdhash(out / 'wifi-bin/unixnu-anisetted'),
            'wifi-bin/unixnu-wpa_supplicant': cdhash(out / 'wifi-bin/unixnu-wpa_supplicant'),
            'audio/Tb710fuAudio.driver/Tb710fuAudio': cdhash(out / 'audio/Tb710fuAudio.driver/Tb710fuAudio'),
            'xpc/launchd.plist': signature['cdhash'],
        }
        files = {}
        for relative in sorted(p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_file()):
            files[relative] = {'sha256': sha(out / relative), 'bytes': (out / relative).stat().st_size}
        manifest = {
            'target': 'arm64e-apple-ios27.0',
            'pagesize': int(args.pagesize),
            'bluetoothd_input_sha256': sha(inputs / 'bluetoothd'),
            'backboardd_input_sha256': BACKBOARDD_SHA256,
            'backlight_mode_input_sha256': BACKLIGHT_MODE_SHA256,
            'autolock_prefs_input_sha256': AUTOLOCK_PREFS_SHA256,
            'aw88461_acf_input_sha256': sha(inputs / 'aw88461_tb710fu.bin'),
            'launchd_merge': {key: merge[key] for key in ('original_jobs', 'added_jobs', 'job_overrides')},
            'apple_auth_compat': {
                'target': auth_report.get('target'),
                'deps': auth_report.get('deps'),
                'cdhash': auth_report.get('cdhash'),
                'anisetted_cdhash': auth_report.get('anisetted_cdhash'),
            },
            'cdhashes': hashes,
            'files': files,
        }
        (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        print(json.dumps(manifest, indent=2))
        print('cdhashes: ' + ' '.join(hashes.values()))


if __name__ == '__main__':
    main()
