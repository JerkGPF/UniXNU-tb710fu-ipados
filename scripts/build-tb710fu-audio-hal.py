#!/usr/bin/env python3
"""Build the TB710FU CoreAudio HAL plug-in (hal/Tb710fuAudioPlugIn.c) as an iOS driver bundle.

  build-tb710fu-audio-hal.py OUTDIR [TARGET]

TARGET defaults to arm64e-apple-ios27.0 (iPadOS 27's coreaudiod). The iOS SDK has no
AudioServerPlugIn headers; the macOS SDK's CoreAudio headers declare the same interface
and are used for the build only. A macOS target makes a macOS bundle
(Contents/Info.plist, Contents/MacOS/Tb710fuAudio).

Writes OUTDIR/Tb710fuAudio.driver and OUTDIR/trust.json (the executable's CDHash).
"""
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package/Tb710fuAudio'
if len(sys.argv) not in (2, 3):
    sys.exit(__doc__)
out = Path(sys.argv[1]).resolve()
target = sys.argv[2] if len(sys.argv) == 3 else 'arm64e-apple-ios27.0'
macos = '-apple-macos' in target
ios = None if macos else subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
mac = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
bundle = out / 'Tb710fuAudio.driver'
shutil.rmtree(bundle, ignore_errors=True)
contents = bundle / 'Contents' if macos else bundle
(contents / 'MacOS' if macos else bundle).mkdir(parents=True)
with tempfile.TemporaryDirectory() as tmp:
    headers = Path(tmp) / 'CoreAudio'
    headers.mkdir()
    for name in ('AudioServerPlugIn.h', 'AudioHardwareBase.h', 'AudioHardware.h'):
        (headers / name).symlink_to(Path(mac) / 'System/Library/Frameworks/CoreAudio.framework/Headers' / name)
    executable = contents / 'MacOS/Tb710fuAudio' if macos else bundle / 'Tb710fuAudio'
    subprocess.run(['xcrun', 'clang', '-target', target, '-isysroot', mac if macos else ios,
                    '-I', tmp, '-I', str(PACKAGE), '-O2', '-g0', '-Wall', '-Wextra', '-Werror',
                    '-bundle', '-fvisibility=hidden', '-framework', 'CoreFoundation', '-framework', 'IOKit',
                    str(ROOT / 'hal/Tb710fuAudioPlugIn.c'), '-o', str(executable)], check=True)
if macos:
    info = plistlib.loads((ROOT / 'hal/Info.plist').read_bytes())
    info['CFBundleSupportedPlatforms'] = ['MacOSX']
    info.pop('MinimumOSVersion', None)
    info['LSMinimumSystemVersion'] = re.search(r'macos([0-9.]+)', target).group(1)
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))
else:
    shutil.copy(ROOT / 'hal/Info.plist', bundle / 'Info.plist')
pagesize = os.environ.get('UNIXNU_PAGE_SIZE', '4096')
if pagesize not in ('4096', '16384'):
    raise SystemExit(f'UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}')
subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', pagesize,
                '--digest-algorithm', 'sha256', '--identifier', 'org.unixnu.tb710fu.audio', str(bundle)], check=True)
subprocess.run(['codesign', '--verify', '--strict', str(bundle)], check=True)
detail = subprocess.run(['codesign', '--display', '--verbose=4', str(bundle)], capture_output=True, text=True, check=True).stderr
cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M).group(1)
(out / 'trust.json').write_text(json.dumps({'cdhash': cdhash, 'bundle': 'Tb710fuAudio.driver'}, indent=2) + '\n')
print(f'{bundle} CDHash {cdhash}')
