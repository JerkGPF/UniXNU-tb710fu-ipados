#!/usr/bin/env python3
"""Summarize user110 CDC log + samples for boot stability / power / backlight / storm checks."""
import re, sys, time, pathlib
import os
ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))

BASE = (ROOT / 'log')
LIVE = BASE / 'user110_cdc_live.log'
SAMPLES = BASE / 'user110_samples.log'
OUT = BASE / 'monitor110.out'

TS_RE = re.compile(r'^\[(\d\d:\d\d:\d\d\.\d+)\] (.*)$')
EVENT_PATTERNS = [
    ('PM', re.compile(r'GopDisplay: pm transition')),
    ('PWR', re.compile(r'request_power_change')),
    ('BL', re.compile(r'TB710FU Backlight: power (ON|OFF)')),
    ('BLZERO', re.compile(r'BacklightSvc: brightness-nits raw=0x0* ')),
    ('BLANK', re.compile(r'sheng-fb: frame \d+ kind 1')),
    ('DTW', re.compile(r'touch: double-tap wake')),
    ('KEYDN', re.compile(r'keys: power down \((asleep|awake)\)')),
    ('KEYUP', re.compile(r'keys: power up')),
    ('SLEEP', re.compile(r'\[Event: Sleep Reason\]')),
    ('WAKE', re.compile(r'\[Event: Wake Reason\]')),
    ('BATT%', re.compile(r'TB710FU battery: percent')),
    ('PANIC', re.compile(r'panic\(|Debugger|panic:')),
    ('CRASH', re.compile(r'crashed|Too many corpses|exited due to|watchdog')),
    ('WIFI', re.compile(r'TB710FU wifi: .*(auto|join|scan|link|driver_avail)')),
    ('FAIRPLAY', re.compile(r'fairplayd|AppStore\[|appstored')),
    ('YCBCR', re.compile(r'ycbcr gpu|nm_v2 ycbcr')),
    ('VT', re.compile(r'\bvt \d+ d(?:inv|isp)')),
]


def parse_live():
    if not LIVE.exists():
        return []
    raw = LIVE.read_bytes().decode('utf-8', 'replace')
    raw = re.sub(r'(?<!\n)\[(\d\d:\d\d:\d\d\.\d+)\] ', r'\n[\1] ', raw)
    out = []
    cur_ts = ''
    for line in raw.splitlines():
        m = TS_RE.match(line)
        if m:
            cur_ts, line = m.group(1), m.group(2)
        out.append((cur_ts, line))
    return out


def parse_samples():
    if not SAMPLES.exists():
        return []
    out = []
    cur = ''
    for line in SAMPLES.read_text(errors='replace').splitlines():
        m = re.match(r'^--- (\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) ---$', line)
        if m:
            cur = m.group(1)[11:]
            continue
        out.append((cur, line))
    return out


def secs(t):
    try:
        h, m, s = t.split(':')
        return int(h) * 3600 + int(m) * 60 + float(s)
    except Exception:
        return None


def build_report():
    live = parse_live()
    samples = parse_samples()
    now = time.strftime('%F %T')
    rep = [f'===== monitor110 {now} =====']

    connects = [(ts, l) for ts, l in live if 'CDC connect' in l or 'logger start' in l]
    panics = [(ts, l.strip()[:160]) for ts, l in live if 'panic(' in l or 'BSD process name' in l]
    rep.append(f'live lines={len(live)} connects={len(connects)} panics={len(panics)} '
               f'samples lines={len(samples)}')
    for ts, l in panics[:8]:
        rep.append(f'  PANIC {ts} {l}')

    events = []
    for ts, l in live:
        for name, pat in EVENT_PATTERNS:
            if pat.search(l):
                events.append((ts, name, l.strip()[:150]))
                break
    rep.append(f'-- display/power timeline ({len(events)} events, last 60) --')
    for ts, name, l in events[-60:]:
        rep.append(f'  {ts} {name:7s} {l}')
    counts = {}
    for _, name, _ in events:
        counts[name] = counts.get(name, 0) + 1
    rep.append('-- event counts -- ' + ' '.join(f'{k}={v}' for k, v in sorted(counts.items())))

    first_ts = samples[0][0] if samples else ''
    windows = []
    for ts, l in samples:
        if 'cpufreq: window_ms=' in l:
            m = re.search(r'mean_vote_mhz=([\d/]+) mean_peak_core_busy_pct=([\d/]+)', l)
            if m:
                windows.append((ts, m.group(1), m.group(2)))
    rep.append(f'-- cpufreq windows ({len(windows)} total; first sampler ts={first_ts}) --')
    base_s = secs(first_ts) if first_ts else None
    for ts, vote, busy in windows[-40:]:
        d = ''
        s = secs(ts)
        if base_s is not None and s is not None:
            d = f'+{int(s - base_s):4d}s'
        peak = max(int(x) for x in busy.split('/'))
        flag = ' STORM' if peak >= 90 else ''
        rep.append(f'  {ts} {d:6s} busy={busy} vote={vote}{flag}')

    pwr = [(ts, l.strip()) for ts, l in samples if 'battery_mv=' in l]
    rep.append(f'-- power battery ({len(pwr)} samples, last 8) --')
    for ts, l in pwr[-8:]:
        rep.append(f'  {ts} {l}')
    bat = [(ts, l.strip()) for ts, l in live if 'TB710FU battery: percent' in l or 'TB710FU battery: published' in l]
    rep.append(f'-- battery percent changes ({len(bat)}, last 10) --')
    for ts, l in bat[-10:]:
        rep.append(f'  {ts} {l[:150]}')

    for label, key in (('wifi', 'WIFI'), ('fairplay', 'FAIRPLAY'), ('ycbcr', 'YCBCR'), ('vt', 'VT')):
        hits = [(ts, l.strip()[:170]) for ts, l in live if any(n == key and p.search(l) for n, p in EVENT_PATTERNS)]
        rep.append(f'-- {label} ({len(hits)} hits, last 8) --')
        for ts, l in hits[-8:]:
            rep.append(f'  {ts} {l}')

    return '\n'.join(rep) + '\n'


if __name__ == '__main__':
    if len(sys.argv) > 1 and sys.argv[1] == '--watch':
        interval = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0
        while True:
            try:
                OUT.write_text(build_report())
            except Exception as e:
                OUT.write_text('monitor error: %r\n' % (e,))
            time.sleep(interval)
    else:
        print(build_report(), end='')
