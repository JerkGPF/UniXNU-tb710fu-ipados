#!/usr/bin/env python3
"""Summarize one user110 boot: timing, stability, crashes, CPU storm, power, backlight."""
import re, sys, time, pathlib
import os
ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))

BASE = (ROOT / 'log')
LIVE = BASE / 'user110_cdc_live.log'
SAMPLES = BASE / 'user110_samples.log'
TIME = BASE / 'user110_cdc_time.log'
REFLASH = BASE / 'reflash110.out'
OUT = BASE / 'user110_boot_report.txt'


def read(p):
    try:
        return p.read_bytes().decode('utf-8', 'replace').replace('\x00', '')
    except Exception:
        return ''


def parse_ts_lines(raw):
    """Yield (timestamp, line) using the logger's [HH:MM:SS.mmm] chunk markers."""
    raw = re.sub(r'(?<!\n)\[(\d\d:\d\d:\d\d\.\d+)\] ', r'\n[\1] ', raw)
    cur = ''
    for l in raw.splitlines():
        m = re.match(r'^\[(\d\d:\d\d:\d\d\.\d+)\] (.*)$', l)
        if m:
            cur, l = m.group(1), m.group(2)
        yield cur, l


def parse_samples(raw):
    cur = ''
    out = []
    for l in raw.splitlines():
        m = re.match(r'^--- (\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) ---$', l)
        if m:
            cur = m.group(1)[11:]
            continue
        out.append((cur, l))
    return out


def main():
    live = list(parse_ts_lines(read(LIVE)))
    samples = parse_samples(read(SAMPLES))
    rep = []
    rep.append(f'===== user110 boot report {time.strftime("%F %T")} =====')
    # reflash / logger timing
    rf = [l.strip() for l in read(REFLASH).splitlines() if l.strip()]
    rep.append('-- flash/logger timeline --')
    for l in rf[-12:]:
        rep.append('  ' + l)
    tl = [l.strip() for l in read(TIME).splitlines() if ('logger start' in l or 'connected /dev' in l)]
    for l in tl[-4:]:
        rep.append('  ' + l)

    # key boot/display events
    pats = re.compile(r'GopDisplay: pm transition|compositor blank, backlight off|surface after blank, waiting|backlight wake|Backlight: power|request_power_change|sheng-fb: frame|double-tap|keys: power|Sleep Reason|Wake Reason|TB710FU battery: percent|TB710FU DISP: transfer|TB710FU A750: faults|TB710FU iris33-vt')
    ev = []
    for ts, l in live:
        if pats.search(l):
            ev.append((ts, l.strip()[:180]))
    rep.append(f'-- key events (live lines={len(live)}, events={len(ev)}, last 60) --')
    for ts, l in ev[-60:]:
        rep.append(f'  {ts} {l}')

    # stability / crashes
    panic = [l.strip()[:160] for ts, l in live if 'panic(' in l or 'BSD process name' in l]
    crashes = []
    for ts, l in live:
        if ('crashed:' in l or 'Too many corpses' in l or 'exited due to' in l or 'watchdog timeout' in l
                or 'userspace watchdog' in l or 'Failed to exec' in l or 'SIGSEGV' in l or 'SIGBUS' in l):
            crashes.append((ts, l.strip()[:180]))
    rep.append(f'-- stability: panics={len(panic)} crash_lines={len(crashes)} --')
    for p in panic[:8]:
        rep.append('  PANIC ' + p)
    for ts, l in crashes[-25:]:
        rep.append(f'  {ts} {l}')

    # cpu windows / storm
    wins = []
    for ts, l in samples:
        if 'cpufreq: window_ms=' in l:
            m = re.search(r'window_ms=(\d+) mean_vote_mhz=([\d/]+) mean_peak_core_busy_pct=([\d/]+)', l)
            if m:
                wins.append((ts, int(m.group(1)), m.group(2), m.group(3)))
    rep.append(f'-- cpufreq windows ({len(wins)} total) --')
    for ts, ms, vote, busy in wins[-20:]:
        peak = max(int(x) for x in busy.split('/'))
        rep.append(f'  {ts} {ms}ms busy={busy} vote={vote}{" STORM" if peak >= 90 else ""}')

    # power / backlight status
    pwr = [(ts, l.strip()) for ts, l in samples if 'battery_mv=' in l or 'usb_mv=' in l]
    rep.append(f'-- power samples ({len(pwr)}, last 12) --')
    for ts, l in pwr[-12:]:
        rep.append(f'  {ts} {l}')
    bl = [(ts, l.strip()) for ts, l in samples if 'TB710FU Backlight: enabled=' in l]
    rep.append(f'-- backlight status ({len(bl)}, last 6) --')
    for ts, l in bl[-6:]:
        rep.append(f'  {ts} {l}')
    rep.append('-- backlight event counts --')
    for key, pat in (('pm_on', 'pm transition -> ON'), ('pm_off', 'pm transition -> OFF'),
                     ('blank_off', 'compositor blank, backlight off'), ('wake_wait', 'surface after blank, waiting'),
                     ('wake_ready', 'backlight wake frames_delta'), ('power_off', 'Backlight: power OFF ok'),
                     ('power_on', 'Backlight: power ON ok'), ('powerstate0', 'powerstate 0'),
                     ('powerstate1', 'powerstate 1'), ('dtw', 'double-tap wake'), ('awake_key', 'keys: power down (awake)'),
                     ('asleep_key', 'keys: power down (asleep)')):
        n = sum(1 for ts, l in live if pat in l)
        rep.append(f'  {key}={n}')

    # direct video evidence (if any)
    direct = [l.strip()[:160] for ts, l in live if ' direct, ' in l and 'vt ' in l]
    copies = [l.strip()[:160] for ts, l in live if 'copyFrame' in l]
    rep.append(f'-- video: direct_lines={len(direct)} copyFrame_lines={len(copies)} --')
    for l in direct[-5:]:
        rep.append('  ' + l)
    for l in copies[-3:]:
        rep.append('  ' + l)

    text = '\n'.join(rep) + '\n'
    OUT.write_text(text)
    print(text, end='')


if __name__ == '__main__':
    main()
