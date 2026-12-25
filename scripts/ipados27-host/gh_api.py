#!/usr/bin/env python3
"""Minimal GitHub API helper for the TB710FU port (token from github.env)."""
import json, os, pathlib, subprocess, sys
import os

CRED = pathlib.Path(os.environ.get('GH_TOKEN_FILE', pathlib.Path.home() / '.workbuddy/credentials/github.env'))
REPO = os.environ.get('GH_REPO_OVERRIDE', 'JerkGPF/UniXNU-tb710fu-ipados')

def token():
    env = os.environ.get('GH_TOKEN')
    if env:
        return env.strip()
    for line in CRED.read_text().splitlines():
        if line.startswith('GH_TOKEN='):
            return line.split('=', 1)[1].strip()
    raise SystemExit('GH_TOKEN not found in ' + str(CRED))

def curl(args, data=None):
    cmd = ['curl', '-sS', '--connect-timeout', '10', '--max-time', '45']
    resolve = os.environ.get('GH_API_RESOLVE')
    if resolve and 'api.github.com' in ' '.join(args):
        cmd += ['--resolve', resolve]
    cmd += ['-H', 'Accept: application/vnd.github+json',
           '-H', 'Authorization: Bearer ' + token(), '-H', 'X-GitHub-Api-Version: 2022-11-28']
    cmd += args
    r = subprocess.run(cmd, input=data, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit('curl failed: ' + r.stderr)
    return r.stdout

def api(method, path, data=None, raw=False):
    url = path if path.startswith('http') else 'https://api.github.com' + path
    args = ['-X', method, url]
    body = None
    if data is not None:
        body = json.dumps(data)
        args += ['-H', 'Content-Type: application/json', '--data-binary', '@-']
    out = curl(args, body)
    if raw:
        return out
    if not out.strip():
        return None
    try:
        return json.loads(out)
    except Exception:
        raise SystemExit('non-JSON response: ' + out[:500])

def repo_path(p):
    return f'/repos/{REPO}' + p

if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit('usage: gh_api.py METHOD PATH [JSON]')
    data = json.loads(sys.argv[3]) if len(sys.argv) > 3 else None
    print(json.dumps(api(sys.argv[1], sys.argv[2], data), indent=2, ensure_ascii=False))
