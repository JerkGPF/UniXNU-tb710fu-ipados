#!/usr/bin/env python3
"""Continuously sample CDC telemetry while the user validates user110 (read-only queries)."""
import json, pathlib, time, uuid
import os
ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))

BASE = (ROOT / 'log')
CMD = BASE / 'user110_cdc_cmd.json'
TIME_LOG = BASE / 'user110_cdc_time.log'
OUT = BASE / 'user110_samples.log'
STOP = BASE / 'stop_sample110'


def q(cmd, timeout=3.0):
    rid = uuid.uuid4().hex[:8]
    out = BASE / f'user110_cdc_resp_{rid}.txt'
    CMD.write_text(json.dumps({'id': rid, 'cmd': cmd, 'timeout': timeout}))
    end = time.time() + timeout + 10
    while time.time() < end and not out.exists():
        time.sleep(0.1)
    if not out.exists():
        return ''
    data = out.read_bytes()
    out.unlink(missing_ok=True)
    return data.decode('utf-8', 'replace')


def main():
    if STOP.exists():
        STOP.unlink()
    # wait until the logger's latest connect/disconnect state is connected
    start = time.time()
    while time.time() - start < 900:
        if TIME_LOG.exists():
            last_conn = TIME_LOG.read_text(errors='replace').rfind('connected /dev/ttyACM')
            last_disc = TIME_LOG.read_text(errors='replace').rfind('disconnected ')
            if last_conn > last_disc >= 0 or (last_conn >= 0 and last_disc < 0):
                break
        time.sleep(2)
    else:
        with OUT.open('a') as f:
            f.write(time.strftime('%F %T ') + 'CDC did not connect within 15 min\n')
        return 1
    with OUT.open('a') as f:
        f.write(time.strftime('%F %T ') + 'sampler connected\n')
    start = time.time()
    tick = 0
    while time.time() - start < 3 * 3600 and not STOP.exists():
        now = time.strftime('%F %T')
        lines = [f'--- {now} ---']
        for cmd in ('bl', 'power'):
            r = q(cmd)
            for line in r.splitlines():
                if ('TB710FU Backlight:' in line or 'TB710FU power:' in line):
                    lines.append(line)
        if tick % 2 == 0:
            r = q('cpu', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:8])
        if tick % 3 == 0:
            r = q('ps')
            lines.extend([l for l in r.splitlines() if any(x in l for x in ('SpringBoard', 'backboardd', 'appstored', 'wifid', 'bluetoothd', 'lsd', 'ReportCrash'))][:8])
            r = q('audio', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'audio-client' in l or 'audio-hal' in l][:4])
        if tick % 4 == 0:
            r = q('sensors', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:10])
        if tick % 5 == 0:
            r = q('wifi status', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:8])
        if tick % 6 == 0:
            r = q('iris', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:8])
        if tick % 7 == 0:
            r = q('disp', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:8])
        if tick % 8 == 0:
            r = q('gpu', timeout=4.0)
            lines.extend([l for l in r.splitlines() if 'TB710FU' in l][:8])
        # expose AutoLock/BacklightDiag lines captured by the live CDC logger
        try:
            raw = (BASE / 'user110_cdc_live.log').read_bytes()[-400000:].decode('utf-8','replace')
            al = [x.strip() for x in raw.splitlines() if 'AutoLock:' in x]
            if al:
                lines.extend(al[-4:])
            l2 = [x.strip() for x in raw.splitlines() if 'l2cap ' in x or 'l2cap summary' in x]
            if l2:
                lines.extend(l2[-4:])
        except Exception:
            pass
        with OUT.open('a') as f:
            f.write('\n'.join(lines) + '\n')
        tick += 1
        time.sleep(20)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
