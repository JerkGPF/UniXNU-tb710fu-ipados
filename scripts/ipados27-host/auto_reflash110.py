#!/usr/bin/env python3
"""Wait for the device (CDC or EDL), enter EDL via CDC if needed, flash corrected user110, restart loggers."""
import json, os, pathlib, signal, subprocess, sys, time
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
LOG = ROOT / 'log'
REST = ROOT / 'work/restart'
OUT = LOG / 'reflash110.out'


def log(m):
    line = time.strftime('%F %T ') + m
    print(line, flush=True)
    with OUT.open('a') as f:
        f.write(line + '\n')


def usb_ids():
    try:
        return subprocess.run(['lsusb'], text=True, stdout=subprocess.PIPE).stdout
    except Exception:
        return ''


def has_1209():
    return '1209:0001' in usb_ids()


def has_9008():
    return '05c6:9008' in usb_ids()


def cdc_connected():
    p = LOG / 'user110_cdc_time.log'
    if not p.exists():
        return False
    t = p.read_text(errors='replace')
    return t.rfind('connected /dev/ttyACM') > t.rfind('disconnected ')


def stop_loggers():
    for f in ('log/cdc_live110_wrapper.pid', 'log/sample110.pid', 'log/monitor110.pid'):
        p = ROOT / f
        if p.exists():
            try:
                pid = int(p.read_text().strip())
                for sig in (signal.SIGTERM, signal.SIGKILL):
                    try:
                        os.killpg(pid, sig)
                    except Exception:
                        try:
                            os.kill(pid, sig)
                        except Exception:
                            pass
                p.unlink(missing_ok=True)
            except Exception:
                pass
    for p in pathlib.Path('/proc').iterdir():
        if not p.name.isdigit():
            continue
        try:
            cmd = (p / 'cmdline').read_bytes().decode('utf-8', 'replace')
        except Exception:
            continue
        if any(x in cmd for x in ('/log/cdc_live110.py', '/log/sample110.py', '/log/monitor110.py')):
            try:
                os.kill(int(p.name), signal.SIGKILL)
            except Exception:
                pass
    for f in ('log/stop_cdc_live110', 'log/stop_sample110', 'log/user110_cdc_cmd.json'):
        (ROOT / f).unlink(missing_ok=True)


def rotate_logs():
    stamp = time.strftime('%Y%m%d-%H%M%S')
    for name in ('user110_cdc_live.log', 'user110_cdc_time.log', 'user110_samples.log'):
        p = LOG / name
        if p.exists() and p.stat().st_size > 0:
            dst = LOG / (name[:-4] + f'.wrongkernel-{stamp}.log')
            p.rename(dst)
            log(f'rotated {p.name} -> {dst.name}')
    for p in LOG.glob('user110_cdc_resp_*.txt'):
        p.unlink(missing_ok=True)


def start_loggers():
    wcmd = f"while true; do python3 -u {ROOT}/log/cdc_live110.py; sleep 1; done"
    w = subprocess.Popen(['setsid', 'bash', '-c', wcmd], stdin=subprocess.DEVNULL,
                         stdout=(LOG / 'cdc_live110_wrapper.out').open('ab'), stderr=subprocess.STDOUT)
    (LOG / 'cdc_live110_wrapper.pid').write_text(str(w.pid))
    s = subprocess.Popen(['setsid', sys.executable, '-u', str(LOG / 'sample110.py')],
                         stdin=subprocess.DEVNULL, stdout=(LOG / 'sample110.out').open('ab'), stderr=subprocess.STDOUT)
    (LOG / 'sample110.pid').write_text(str(s.pid))
    m = subprocess.Popen(['setsid', sys.executable, '-u', str(LOG / 'monitor110.py'), '--watch', '15'],
                         stdin=subprocess.DEVNULL, stdout=(LOG / 'monitor110_stdout.out').open('ab'), stderr=subprocess.STDOUT)
    (LOG / 'monitor110.pid').write_text(str(m.pid))
    log(f'loggers started wrapper={w.pid} sampler={s.pid} monitor={m.pid}')


def main():
    OUT.write_text('')
    log('waiting for device in EDL 05c6:9008 (no CDC edl command)')
    deadline = time.time() + 6 * 3600
    saw_cdc = False
    while time.time() < deadline:
        if has_9008():
            log('device is in EDL 05c6:9008')
            break
        if has_1209() and not saw_cdc:
            saw_cdc = True
            log('CDC 1209 seen; waiting for manual EDL entry into 05c6:9008')
        time.sleep(2)
    else:
        log('TIMEOUT waiting for device')
        sys.exit(1)

    stop_loggers()
    rotate_logs()
    backup = str(LOG / ('edl-user110-fix-' + time.strftime('%Y%m%d-%H%M%S')))
    log('flashing corrected user110 slot A backup=' + backup)
    r = subprocess.run([sys.executable, str(ROOT / 'work/tools/flash_slot_a.py'),
                        '--dir', str(REST / 'user110_flashable'), '--backup', backup, '--yes'],
                       text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (LOG / 'flash110_fix.log').write_text(r.stdout)
    log(f'flash rc={r.returncode} tail={r.stdout[-300:]}')
    if r.returncode:
        log('REFLASH_FAILED')
        sys.exit(2)
    # wait for CDC after reset
    t0 = time.time()
    while time.time() - t0 < 90:
        if has_1209():
            log('CDC 1209:0001 enumerated after reset')
            break
        time.sleep(1)
    else:
        log('CDC did not enumerate within 90s after reset')
    start_loggers()
    log('REFLASH_DONE_LOGGING_STARTED')


if __name__ == '__main__':
    main()
