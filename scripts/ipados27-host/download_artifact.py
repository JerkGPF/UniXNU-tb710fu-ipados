#!/usr/bin/env python3
import pathlib, subprocess, sys
import os
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import gh_api
repo = 'JerkGPF/UniXNU-tb710fu-ipados'
aid, out = sys.argv[1], pathlib.Path(sys.argv[2])
url = f'https://api.github.com/repos/{repo}/actions/artifacts/{aid}/zip'
r = subprocess.run(['curl','-sS','-o','/dev/null','-w','%{redirect_url}','--resolve','api.github.com:443:20.205.243.168','-H','Authorization: Bearer '+gh_api.token(), url], capture_output=True, text=True)
blob = r.stdout.strip()
if not blob:
    raise SystemExit('no redirect URL for artifact ' + aid)
out.parent.mkdir(parents=True, exist_ok=True)
subprocess.run(['aria2c','-q','-x16','-s16','-j4','-k1M','--file-allocation=none','--timeout=30','--max-tries=5','--auto-file-renaming=false','--allow-overwrite=true','-o',out.name,'-d',str(out.parent),blob], check=True)
print(out, out.stat().st_size)
