#!/usr/bin/env python3
"""Build TB710FU iPadOS 27 (24A446) OS services archive.

Includes CPU EPSS/L3 DVFS, Rpmh helpers, the COM5 ioreg helper, the ADSP PMIC GLINK
transport (adsp=2) and the battery/PMIC power source (battery=1, usb-sdp-ma=N) with
AppleSMC gauge telemetry.
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def revision(path):
    top = Path(subprocess.check_output(
        ['git', '-C', str(path), 'rev-parse', '--show-toplevel'], text=True).strip()).resolve()
    if top != path.resolve():
        raise SystemExit(f'Initialize the pinned component before native build: {path}')
    return subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()


def helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def defer_constructor(obj, late, init):
    """Move the IOKit metaclass constructor out of __mod_init_func so the probe runs it explicitly."""
    data = bytearray(obj.read_bytes())
    if struct.unpack_from('<I', data)[0] != 0xfeedfacf:
        raise SystemExit(f'{obj}: not a 64-bit Mach-O object')
    count = struct.unpack_from('<I', data, 16)[0]
    symtab, renamed, offset = None, 0, 32
    for _ in range(count):
        command, size = struct.unpack_from('<II', data, offset)
        if command == 0x19:
            sections = struct.unpack_from('<I', data, offset + 64)[0]
            for index in range(sections):
                section = offset + 72 + index * 80
                if data[section:section + 16].rstrip(b'\0') == b'__mod_init_func':
                    data[section:section + 16] = b'__mod_deferred\0\0'
                    flags = struct.unpack_from('<I', data, section + 64)[0]
                    struct.pack_into('<I', data, section + 64, flags & ~0xff)
                    renamed += 1
        elif command == 0x2:
            symtab = struct.unpack_from('<IIII', data, offset + 8)
        offset += size
    if not renamed:
        raise SystemExit(f'{obj}: expected eager metaclass constructor section missing')
    if symtab is None:
        raise SystemExit(f'{obj}: no symbol table')
    symoff, nsyms, stroff, _ = symtab
    external = 0
    for index in range(nsyms):
        entry = symoff + index * 16
        string, n_type = struct.unpack_from('<IB', data, entry)
        name = bytes(data[stroff + string:]).split(b'\0', 1)[0]
        if name == init.encode():
            struct.pack_into('<B', data, entry + 4, n_type | 0x01)
            external += 1
    if not external:
        raise SystemExit(f'{obj}: expected deferred constructor {init} missing from symbols')
    late.write_bytes(bytes(data))


def compile_record(record, source, output, includes, extra=()):
    arguments = record['arguments']
    command, replaced, index = [], False, 0
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
            replaced = True
        elif value == '-o':
            command.extend(['-o', str(output)])
            index += 1
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif value.startswith('-Wno-'):
            command.append(value)
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced:
        raise SystemExit(f'{record["file"]}: compile record does not name its source')
    command = ['--target=arm64e-apple-ios27.0' if v.startswith('--target=') else v for v in command]
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-overriding-option', '-Wno-unused-parameter', *extra]
    for directory in includes:
        command += ['-I', str(directory)]
    return command


def main():
    device = Path(os.environ['UNIXNU_DEVICE']).resolve()
    tree = Path.cwd().resolve()
    catalog = tree / 'components.toml'
    if not catalog.is_symlink():
        raise SystemExit('Expected the fixed framework catalog link in the resolved tree')
    framework = catalog.resolve().parent
    lock = json.loads((device / 'upstream.lock.json').read_text())
    if revision(framework) != lock['unixnu']['commit']:
        raise SystemExit('Framework revision differs from upstream.lock.json')

    records = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp_record_path = records / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    c_record_path = records / 'osfmk/DEVELOPMENT/startup.o.json'
    bsd_record_path = records / 'bsd/DEVELOPMENT/crc32.o.json'
    for path in (cpp_record_path, c_record_path, bsd_record_path):
        if not path.is_file():
            raise SystemExit(f'Missing compile record: {path}')
    cpp_record = json.loads(cpp_record_path.read_text().strip().rstrip(','))
    c_record = json.loads(c_record_path.read_text().strip().rstrip(','))
    bsd_record = json.loads(bsd_record_path.read_text().strip().rstrip(','))

    adapter = helper('tb710fu_ufs_adapter', device / 'scripts/build-tb710fu-ufs-adapter.py')
    target = helper('tb710fu_source_target', framework / 'scripts/kernel_target.py')

    output = tree / 'build/tb710fu-ipados27-services'
    output.mkdir(parents=True, exist_ok=True)
    archive = output / 'libTb710fuIpados27Services.a'
    archive.unlink(missing_ok=True)

    power_dir = device / 'package/Tb710fuPower'
    adsp_dir = device / 'package/Tb710fuAdsp'
    a750_dir = device / 'package/Tb710fuA750'
    iris_dir = device / 'package/Tb710fuIris'
    base_includes = [tree / '.cache/xnu-work/osfmk', tree / '.cache/xnu-work/libkern']
    objects = []

    cpp_sources = [
        (device / 'package/Tb710fuCpuFreq.cpp', [output, *base_includes], (), None),
        (device / 'package/Tb710fuRpmhXnu.cpp', [output, *base_includes], (), None),
        (device / 'package/Ipados27Services.cpp', [output, *base_includes], (), None),
        (adsp_dir / 'Tb710fuAdsp.cpp', [adsp_dir, power_dir, a750_dir],
         ('-Wno-unused-parameter', '-Wno-implicit-fallthrough', '-Wno-missing-designated-field-initializers'), None),
        (power_dir / 'Tb710fuBattery.cpp', [power_dir, *base_includes], (), '__GLOBAL__sub_I_Tb710fuBattery.cpp'),
        (power_dir / 'Tb710fuSmc.cpp', [power_dir, *base_includes], (), '__GLOBAL__sub_I_Tb710fuSmc.cpp'),
    ]
    for path, includes, extra, defer in cpp_sources:
        obj = output / (path.stem + '.o')
        command = adapter.compile_command(cpp_record, path, obj, includes, [])
        command = ['--target=arm64e-apple-ios27.0' if v.startswith('--target=') else v for v in command]
        command += ['-Wno-missing-designated-field-initializers', *extra]
        result = subprocess.run(command, cwd=cpp_record['directory'], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / (path.stem + '.log')).write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f'{path.name}:\n{result.stdout[-6000:]}')
        target.check_object(obj.read_bytes(), path.name)
        if defer:
            late = output / (path.stem + '.late.o')
            defer_constructor(obj, late, defer)
            target.check_object(late.read_bytes(), path.name + ' deferred')
            obj = late
        objects.append(obj)

    c_sources = [
        (c_record, power_dir / 'Tb710fuBattmgr.c', [power_dir, *base_includes], ('-mgeneral-regs-only',)),
        (c_record, adsp_dir / 'QcomSmem.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, adsp_dir / 'QcomSmp2p.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, adsp_dir / 'QcomGlink.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, adsp_dir / 'QcomQmp.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, adsp_dir / 'QcomMdt.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, adsp_dir / 'QcomQrtr.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (c_record, iris_dir / 'Tb710fuIrisFirmware.c', [iris_dir, adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (bsd_record, adsp_dir / 'Tb710fuAdspFirmware.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
        (bsd_record, adsp_dir / 'Tb710fuQrtrAls.c', [adsp_dir, power_dir, a750_dir], ('-mgeneral-regs-only', '-Wno-implicit-fallthrough')),
    ]
    for record, path, includes, extra in c_sources:
        obj = output / (path.stem + '.o')
        command = compile_record(record, path, obj, includes, extra)
        result = subprocess.run(command, cwd=record['directory'], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / (path.stem + '.log')).write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f'{path.name}:\n{result.stdout[-6000:]}')
        target.check_object(obj.read_bytes(), path.name)
        objects.append(obj)

    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)], check=True)
    digest = sha(archive)
    (output / 'build-report.json').write_text(json.dumps({
        'archive': str(archive),
        'archive_sha256': digest,
        'objects_sha256': {o.name: sha(o) for o in objects},
    }, indent=2) + '\n')

    link_target = records / 'mach.development.bcm2837.unstripped.noctf'
    stamp = records / '.tb710fu-ipados27-services-link-input.json'
    stamp_text = json.dumps({'archive_sha256': digest}, indent=2) + '\n'
    prev = stamp.read_text() if stamp.is_file() else ''
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode='w', dir=records, prefix=stamp.name + '.', delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f'TB710FU iPadOS 27 services archive changed: invalidated {link_target}')
    print(f'TB710FU iPadOS 27 services archive passed: {archive} ({digest[:12]})')


if __name__ == '__main__':
    main()
