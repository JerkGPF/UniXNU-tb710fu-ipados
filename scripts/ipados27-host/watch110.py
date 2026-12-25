#!/usr/bin/env python3
"""Watch plugin + kernel CI for user110, download artifacts, merge plugin addon, finalize flashable."""
import json, pathlib, shutil, subprocess, sys, time, zipfile
import os

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
sys.path.insert(0, str(ROOT / 'work/tools'))
import gh_api

REPO = 'JerkGPF/UniXNU-tb710fu-ipados'
ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
RESTART = ROOT / 'work/restart'
STATE = ROOT / 'log/watch110_state.json'
LOG = ROOT / 'log/watch110.out'

WORKFLOWS = {
    'plugin': ('ios27-metal-plugin.yml', None),
    'kernel': ('ipados-kernel.yml', {'stage': 'prelink'}),
}


def log(msg):
    line = time.strftime('%H:%M:%S ') + msg
    print(line, flush=True)
    with LOG.open('a') as f:
        f.write(line + '\n')


def load_state():
    if STATE.exists():
        return json.loads(STATE.read_text())
    return {}


def save_state(st):
    STATE.write_text(json.dumps(st, indent=2))


def dispatch(which):
    wf, inputs = WORKFLOWS[which]
    data = {'ref': 'ipados-27'}
    if inputs:
        data['inputs'] = inputs
    gh_api.api('POST', f'/repos/{REPO}/actions/workflows/{wf}/dispatches', data)
    time.sleep(4)
    runs = gh_api.api('GET', f'/repos/{REPO}/actions/runs?per_page=8')
    for r in runs['workflow_runs']:
        if r['path'].endswith('/' + wf) and r['head_sha'].startswith('a0ea86b'):
            return str(r['id'])
    return str(runs['workflow_runs'][0]['id'])


def check_run(which, rid, st):
    r = gh_api.api('GET', f'/repos/{REPO}/actions/runs/{rid}')
    key = f'{which}_state'
    cur = (r['status'], r['conclusion'])
    if st.get(key) != list(cur):
        log(f'{which} run {rid}: {cur} started={r.get("run_started_at")} updated={r["updated_at"]}')
        st[key] = list(cur)
        save_state(st)
    return r


def download_artifact(aid, out_zip, out_dir):
    subprocess.run([sys.executable, str(ROOT / 'work/tools/download_artifact.py'), str(aid), str(out_zip)], check=True)
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)
    with zipfile.ZipFile(out_zip) as zf:
        zf.extractall(out_dir)
    log(f'extracted {out_dir}: {sorted(p.name for p in out_dir.iterdir())[:8]}')


def main():
    st = load_state()
    if 'plugin' not in st or 'kernel' not in st:
        st['plugin'] = sys.argv[1] if len(sys.argv) > 1 else st.get('plugin')
        st['kernel'] = sys.argv[2] if len(sys.argv) > 2 else st.get('kernel')
        save_state(st)
    log('starting watcher ' + json.dumps(st))
    while True:
        all_done = True
        for which in ('plugin', 'kernel'):
            rid = st[which]
            try:
                r = check_run(which, rid, st)
            except SystemExit as e:
                log(f'{which} api error: {e}')
                all_done = False
                continue
            if r['status'] != 'completed':
                all_done = False
                continue
            if r['conclusion'] != 'success':
                j = gh_api.api('GET', f'/repos/{REPO}/actions/runs/{rid}/jobs')
                executed = 0
                for x in j['jobs']:
                    log(f'job {x["name"]} {x["status"]} {x["conclusion"]}')
                    for s in x.get('steps', []):
                        if s['status'] != 'skipped':
                            executed += 1
                            if s['conclusion'] not in ('success', 'skipped', None):
                                log(f'  step {s["number"]} {s["name"]}: {s["status"]}/{s["conclusion"]}')
                if r['conclusion'] == 'cancelled' or executed <= 2:
                    log(f'{which} runner cancelled, re-dispatching')
                    st[which] = dispatch(which)
                    st.pop(f'{which}_state', None)
                    save_state(st)
                    all_done = False
                    continue
                log(f'BUILD FAILED {which} run {rid} conclusion {r["conclusion"]}')
                sys.exit(1)
        if all_done:
            break
        time.sleep(20)

    # Download artifacts
    log('both builds succeeded; downloading artifacts')
    kr_id = st['kernel']
    pr_id = st['plugin']
    arts = gh_api.api('GET', f'/repos/{REPO}/actions/runs/{kr_id}/artifacts')
    amap = {x['name']: x['id'] for x in arts['artifacts']}
    log(f'kernel artifacts: {amap}')
    k_id = next(v for k, v in amap.items() if 'kernel' in k.lower())
    u_id = next(v for k, v in amap.items() if 'userland' in k.lower())
    download_artifact(k_id, RESTART / 'artifact-kernel110.zip', RESTART / 'artifact-kernel110')
    download_artifact(u_id, RESTART / 'artifact-userland110.zip', RESTART / 'artifact-userland110')

    parts = gh_api.api('GET', f'/repos/{REPO}/actions/runs/{pr_id}/artifacts')
    pmap = {x['name']: x['id'] for x in parts['artifacts']}
    log(f'plugin artifacts: {pmap}')
    p_id = next(v for k, v in pmap.items() if 'metal' in k.lower() or 'plugin' in k.lower())
    download_artifact(p_id, RESTART / 'artifact-plugin16.zip', RESTART / 'artifact-plugin16')

    log('merging plugin into base addon')
    r = subprocess.run([sys.executable, str(RESTART / 'merge_plugin_addon.py'),
                        '--artifact', str(RESTART / 'artifact-plugin16'),
                        '--old-addon', str(RESTART / 'gpuaddon-ios27-user98.bin'),
                        '--old-trust', str(RESTART / 'kernel.macho.trustcache.ios27.user98'),
                        '--out-addon', str(RESTART / 'gpuaddon-ios27-plugin16.bin'),
                        '--out-trust', str(RESTART / 'kernel.macho.trustcache.ios27.plugin16')],
                       text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log('merge rc=' + str(r.returncode) + '\n' + r.stdout[-2500:])
    if r.returncode:
        sys.exit(1)

    log('running finalize_user110.py')
    fr = subprocess.run([sys.executable, str(RESTART / 'finalize_user110.py')],
                        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (ROOT / 'log/finalize109.log').write_text(fr.stdout)
    log('finalize rc=' + str(fr.returncode) + '\n' + fr.stdout[-3000:])
    log('DONE' if fr.returncode == 0 else 'FAILED')
    sys.exit(fr.returncode)


if __name__ == '__main__':
    main()
