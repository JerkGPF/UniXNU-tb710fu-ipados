#!/usr/bin/env python3
"""Watch a userland-only CI run, download its artifact, replace artifact-userland110, run finalize, then arm auto_reflash110."""
import json, pathlib, shutil, subprocess, sys, time, zipfile
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
LOG = ROOT / 'log'
REST = ROOT / 'work/restart'
OUT = LOG / 'watch_userland.out'
RUN = sys.argv[1]
EXPECT_SHA = sys.argv[2] if len(sys.argv) > 2 else ''

sys.path.insert(0, str(ROOT / 'work/tools'))
import gh_api


def log(m):
    line = time.strftime('%F %T ') + m
    print(line, flush=True)
    with OUT.open('a') as f:
        f.write(line + '\n')


def main():
    log('watching userland run ' + RUN)
    while True:
        r = gh_api.api('GET', f'/repos/{gh_api.REPO}/actions/runs/{RUN}')
        st, cc = r.get('status'), r.get('conclusion')
        sha = r.get('head_sha', '')
        if st == 'completed':
            log(f'completed conclusion={cc} sha={sha[:7]}')
            break
        time.sleep(15)
    if cc != 'success':
        log('FAILED: ' + str(cc))
        return 1
    if EXPECT_SHA and not sha.startswith(EXPECT_SHA):
        log(f'FAILED: unexpected sha {sha}')
        return 1
    arts = gh_api.api('GET', f'/repos/{gh_api.REPO}/actions/runs/{RUN}/artifacts')
    target = None
    for a in arts.get('artifacts', []):
        if a['name'] == f'tb710fu-ipados27-userland-{RUN}':
            target = a
            break
    if target is None:
        log('artifact not found: ' + str([a['name'] for a in arts.get('artifacts', [])]))
        return 1
    zpath = LOG / f'userland-{RUN}.zip'
    log(f'downloading artifact {target["id"]} ({target["size_in_bytes"]} B)')
    subprocess.run([sys.executable, str(ROOT / 'work/tools/download_artifact.py'),
                    str(target['id']), str(zpath)], check=True)
    newdir = REST / 'artifact-userland110.new'
    if newdir.exists():
        shutil.rmtree(newdir)
    newdir.mkdir(parents=True)
    with zipfile.ZipFile(zpath) as z:
        z.extractall(newdir)
    if not (newdir / 'manifest.json').is_file():
        log('FAILED: extracted artifact has no manifest.json')
        return 1
    cur = REST / 'artifact-userland110'
    old = REST / 'artifact-userland110.predebug'
    if old.exists():
        shutil.rmtree(old)
    if cur.exists():
        cur.rename(old)
    newdir.rename(cur)
    log('replaced artifact-userland110')
    r = subprocess.run([sys.executable, str(REST / 'finalize_user110.py')],
                       text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       cwd=str(ROOT))
    (LOG / 'finalize109.log').write_text(r.stdout)
    log(f'finalize rc={r.returncode}')
    if r.returncode:
        log('finalize tail: ' + r.stdout[-800:])
        return 1
    # arm manual-EDL auto reflash
    log('starting auto_reflash110 (waits for manual 05c6:9008)')
    subprocess.Popen(['setsid', sys.executable, '-u', str(LOG / 'auto_reflash110.py')],
                     stdin=subprocess.DEVNULL, stdout=(LOG / 'auto_reflash110_stdout.out').open('ab'),
                     stderr=subprocess.STDOUT)
    log('ARMED_REFLASH')
    return 0


if __name__ == '__main__':
    sys.exit(main())
