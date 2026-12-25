#!/usr/bin/env python3
"""Fetch a device file (or tail of it) over the CDC shell queue in 4096-byte chunks."""
import json, os, pathlib, re, signal, sys, time, random
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
LOG = ROOT / 'log'
CMD = LOG / 'user110_cdc_cmd.json'


def pause_sampler():
    p = LOG / 'sample110.pid'
    if p.exists():
        try:
            pid = int(p.read_text().strip())
            os.kill(pid, signal.SIGSTOP)
            return pid
        except Exception:
            return None
    return None


def resume_sampler(pid):
    if pid:
        try:
            os.kill(pid, signal.SIGCONT)
        except Exception:
            pass


def cdc(cmd, timeout=3.0, wait=3.5):
    rid = f'f{random.randrange(1<<30):08x}'
    CMD.write_text(json.dumps({'cmd': cmd, 'timeout': timeout, 'id': rid}))
    resp = LOG / f'user110_cdc_resp_{rid}.txt'
    t0 = time.time()
    while time.time() - t0 < wait + 6:
        if resp.exists():
            time.sleep(0.05)
            data = resp.read_text(errors='replace')
            resp.unlink(missing_ok=True)
            return data
        time.sleep(0.05)
    return ''


def main():
    path = sys.argv[1]
    out = pathlib.Path(sys.argv[2])
    mode = sys.argv[3] if len(sys.argv) > 3 else 'all'
    s_pid = pause_sampler()
    try:
        size = None
        st = cdc(f'stat {path}')
        m = re.search(r'size=(\d+)', st)
        if m:
            size = int(m.group(1))
        print(f'stat: size={size}')
        start = 0
        if mode == 'tail':
            n = int(sys.argv[4]) if len(sys.argv) > 4 else 16384
            start = max(0, (size or 0) - n)
        elif mode == 'range':
            start = int(sys.argv[4])
            end = int(sys.argv[5])
            size = end
        chunks = []
        off = start
        while size is None or off < size:
            r = cdc(f'cat {path} {off}', timeout=3.0, wait=4.0)
            m = re.search(r'TB710FU CAT: begin .*? offset=(\d+)', r)
            if not m:
                print('no cat output at', off, repr(r[:200]))
                break
            body = r.split('\n', 1)[1] if '\n' in r else ''
            m2 = re.search(r'TB710FU CAT: ' + re.escape(path) + r' bytes=(\d+) resid=', body)
            body = re.split(r'TB710FU CAT: ' + re.escape(path) + r' bytes=', body)[0]
            chunks.append(body)
            got = int(m2.group(1)) if m2 else len(body)
            off += got
            if got < 4096:
                break
        data = ''.join(chunks)
        out.write_text(data)
        print(f'wrote {len(data)} bytes -> {out}')
    finally:
        resume_sampler(s_pid)


if __name__ == '__main__':
    main()
