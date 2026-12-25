#!/usr/bin/env python3
"""Flash the slot A boot chain (boot_a/vendor_boot_a/vbmeta_a on LUN4) over raw EDL.

After Plan B the LUN0 GPT has no `super`, so edl-flash-ipados.py refuses to run; this
script talks to the Firehose programmer directly. It only ever writes LUN4 partitions
112006..136650 (never LUN4 GPT / ABL / LUN0). Requires a fresh manual 05c6:9008.
"""
import argparse, hashlib, json, pathlib, subprocess, sys, time
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
HYPEROS = ROOT / 'repo/tb710fu-hyperos'
sys.path.insert(0, str(HYPEROS / 'tools'))
from tb import sources as tb_sources
LOADER = str(tb_sources.find_loader())
SECTORS = 4096
PARTITIONS = {
    'boot_a':        {'lun': 4, 'start': 112006, 'sectors': 24576, 'file': 'boot.img'},
    'vendor_boot_a': {'lun': 4, 'start': 281670, 'sectors': 24576, 'file': 'vendor_boot.img'},
    'vbmeta_a':      {'lun': 4, 'start': 136634, 'sectors': 16,    'file': 'vbmeta.img'},
}


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(8 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def usb_mode():
    for d in pathlib.Path('/sys/bus/usb/devices').glob('*'):
        try:
            v = (d / 'idVendor').read_text().strip().lower()
            p = (d / 'idProduct').read_text().strip().lower()
        except OSError:
            continue
        if v == '05c6' and p == '9008':
            return '9008'
        if v == '05c6' and p == '900e':
            return '900e'
    return None


def run_edl(args, logfile, dry_run=False):
    cmd = [*tb_sources.edl_command(), *map(str, args), f'--loader={LOADER}']
    if args[0] not in ('reset', 'setbootablestoragedrive'):
        cmd.append('--memory=ufs')
    print('+', ' '.join(cmd), flush=True)
    if dry_run:
        return ''
    result = subprocess.run(cmd, cwd=str(logfile.parent), text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    with logfile.open('a') as log:
        log.write('$ ' + ' '.join(cmd) + '\n' + result.stdout + '\n')
    if result.returncode:
        print(result.stdout[-4000:])
        raise SystemExit(f'edl failed: {" ".join(map(str, args[:2]))}')
    return result.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dir', required=True, help='flashable dir with boot.img/vendor_boot.img/vbmeta.img')
    ap.add_argument('--backup', help='backup dir (default logs/edl-current-<timestamp>)')
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--yes', action='store_true')
    ap.add_argument('--no-reset', action='store_true')
    args = ap.parse_args()

    fdir = pathlib.Path(args.dir).resolve()
    images = {}
    for name, part in PARTITIONS.items():
        path = fdir / part['file']
        if not path.is_file():
            raise SystemExit(f'missing {path}')
        size = path.stat().st_size
        want = part['sectors'] * SECTORS
        if size != want:
            raise SystemExit(f'{path.name}: size {size} != {want}')
        images[name] = (path, sha256(path))

    mode = usb_mode()
    print('usb mode:', mode)
    if mode != '9008' and not args.dry_run:
        raise SystemExit('device is not in 05c6:9008 (fresh manual EDL required)')

    stamp = time.strftime('%Y%m%d-%H%M%S')
    backup = pathlib.Path(args.backup) if args.backup else ROOT / 'logs' / f'edl-current-{stamp}'
    backup.mkdir(parents=True, exist_ok=True)
    logfile = backup / 'edl.log'
    print('backup dir:', backup)
    for name, part in PARTITIONS.items():
        out = backup / f'{name}.img'
        if args.dry_run:
            print(f'dry-run: read  {name} lun{part["lun"]} {part["start"]}+{part["sectors"]} -> {out}')
        else:
            run_edl(['rs', part['start'], part['sectors'], str(out), f'--lun={part["lun"]}'], logfile)
            if out.stat().st_size != part['sectors'] * SECTORS:
                raise SystemExit(f'backup {name}: unexpected size {out.stat().st_size}')
    if not args.dry_run:
        (backup / 'current-images.json').write_text(json.dumps({
            name: {'bytes': (backup / f'{name}.img').stat().st_size, 'sha256': sha256(backup / f'{name}.img')}
            for name in PARTITIONS}, indent=2) + '\n')
        for name, (path, digest) in images.items():
            print(f'{name}: current={sha256(backup / f"{name}.img")[:16]} new={digest[:16]}')

    if not args.yes:
        print('dry-run/plan only; pass --yes to write')
        return
    for name, part in PARTITIONS.items():
        path, digest = images[name]
        print(f'writing {name} from {path}', flush=True)
        run_edl(['ws', part['start'], str(path), f'--lun={part["lun"]}'], logfile)
        readback = backup / f'{name}.readback.img'
        run_edl(['rs', part['start'], part['sectors'], str(readback), f'--lun={part["lun"]}'], logfile)
        got = sha256(readback)
        if got != digest:
            raise SystemExit(f'{name} readback mismatch {got} != {digest}')
        print(f'{name} readback sha256 {got} OK', flush=True)
        readback.unlink()
    if not args.no_reset:
        try:
            run_edl(['reset', '--resetmode=reset'], logfile)
            print('reset issued')
        except SystemExit as error:
            print('reset failed; power-cycle manually:', error)


if __name__ == '__main__':
    main()
