#!/usr/bin/env python3
"""Restore TB710FU from its own full EDL backup (complete GPT + every partition, including userdata).

Unlike `tb710fu.py restore` (boot chain + super, and only when the partition table is unchanged) and
`tb710fu.py restore-stock` (factory 495 package), this writes the complete backup back verbatim:
  1. LUN0..5 primary and backup GPT from gpt_main<L>.bin / gpt_backup<L>.bin;
  2. re-reads printgpt and requires the partition table to equal backup.json "table";
  3. writes every (<partition>.bin) recorded in backup.json at its saved LUN/start, including super and
     userdata, reading every write back (userdata readback is optional).
Requires a fresh manual 05c6:9008 (EDL) and never flashes slot B separately: the backup already has both slots
and the original GPT attributes. Leaves the tablet in 9008 on any failure.
"""
import argparse, hashlib, json, math, os, pathlib, re, shutil, subprocess, sys, tempfile, time

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', pathlib.Path(__file__).resolve().parents[4]))
HYPER = ROOT / 'repo/tb710fu-hyperos'
sys.path.insert(0, str(HYPER / 'tools'))
from tb import layout, sources, backup as backup_mod, flash as flash_mod  # noqa: E402

SECTOR = layout.SECTOR
SS = SECTOR
DEFAULT_BACKUP = ROOT / 'repo/UniXNU-tb710fu-iPadOS/work/backup/device-20261205-123859'
UNIQUE = flash_mod.UNIQUE
BOOT_LUN = 1  # Lenovo's script: fh_loader --setactivepartition=1 (xbl_a is on LUN1)


def file_sha256(path, length=None):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        left = os.path.getsize(path) if length is None else length
        while left:
            b = f.read(min(left, 1 << 22))
            if not b:
                break
            h.update(b)
            left -= len(b)
    return h.hexdigest()


class RawEdl:
    """Minimal edl wrapper that does not require `super` in the current GPT (the iPadOS port replaced it)."""

    def __init__(self, loader, logfile):
        self.loader = loader
        self.logfile = logfile
        self.cwd = os.path.dirname(os.path.abspath(logfile))
        os.makedirs(self.cwd, exist_ok=True)
        out = self.edl('printgpt', ok=r'Parsing Lun 0')
        self.sahara = layout.sahara_info(out)
        self.parts = layout.parse_printgpt(out)
        self.luns = layout.parse_lun_sectors(out)
        self.names_count = layout.printgpt_name_counts(out)

    def edl(self, *args, ok=None, timeout=28800):
        cmd = [*sources.edl_command(), *map(str, args), f'--loader={self.loader}']
        if args[0] not in ('reset', 'setbootablestoragedrive'):
            cmd.append('--memory=ufs')
        try:
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors='replace', timeout=timeout, cwd=self.cwd)
        except FileNotFoundError:
            raise sources.SourceError(f'找不到 edl：{sources.edl_install_hint()}')
        out = p.stdout
        with open(self.logfile, 'a') as f:
            f.write(f'\n$ {" ".join(cmd)}\n{out}')
        bad = [l for l in out.splitlines() if re.search(r"Error:|doesn't exist|\bfailed\b|\bNAK\b", l)
               and not re.search(r"USBError|Couldn't detect", l)]
        if p.returncode or bad or (ok and not re.search(ok, out)):
            tail = '\n    '.join((bad or out.splitlines())[-10:])
            raise sources.SourceError(f'edl {args[0]} 失败（退出码 {p.returncode}），完整输出在 {self.logfile}：\n    {tail}')
        return out

    def read_sectors(self, lun, start, count, path):
        self.edl('rs', start, count, path, f'--lun={lun}')

    def reread_parts(self):
        return layout.parse_printgpt(self.edl('printgpt', ok=r'Parsing Lun 0'))

    def reset(self):
        self.edl('reset', '--resetmode=reset')


def table_from_parts(parts):
    return {n: {k: p[k] for k in ('lun', 'start', 'sectors')} for n, p in sorted(parts.items())}


def build_plan(bdir, st):
    """Validate the backup's GPT images against backup.json and build the write plan (no device access)."""
    bdir = pathlib.Path(bdir)
    table = st['table']
    items = st['items']
    luns = {int(k): v for k, v in st['luns'].items()}
    gpt_plan, errors = [], []
    # GPT: primary and backup copies of every LUN
    gpt_names = set()
    by_lun = {}
    for n, p in table.items():
        by_lun.setdefault(p['lun'], {})[n] = (p['start'], p['sectors'])
    for lun in sorted(luns):
        main_name, back_name = f'gpt_main{lun}.bin', f'gpt_backup{lun}.bin'
        for nm in (main_name, back_name):
            if nm not in items:
                errors.append(f'备份里缺 {nm}')
        if errors:
            continue
        mf, bf = bdir / main_name, bdir / back_name
        try:
            mb = mf.read_bytes()
            h = layout.gpt_header(mb)
        except Exception as e:
            errors.append(f'{main_name}: 读不到 GPT 头（{e}）')
            continue
        n_main = h['entries_lba'] + h['entries_sectors']
        if len(mb) != n_main * SECTOR or len(mb) != items[main_name]['bytes']:
            errors.append(f'{main_name}: 文件 {len(mb)} 字节，GPT 头要求 {n_main * SECTOR} 字节')
        try:
            entries = layout.gpt_partitions(mb)
        except Exception as e:
            errors.append(f'{main_name}: 分区项解析失败（{e}）')
            continue
        if lun not in by_lun:
            if entries:
                errors.append(f'LUN{lun}: GPT 有分区但 backup.json table 为空')
        elif entries != by_lun[lun]:
            errors.append(f'LUN{lun}: gpt_main{lun}.bin 的分区表与 backup.json table 不一致')
        back_start = h['alternate_lba'] - (h['entries_sectors'] + 1) + 1
        n_back = h['entries_sectors'] + 1
        bb = bf.read_bytes()
        if len(bb) != n_back * SECTOR or len(bb) != items[back_name]['bytes']:
            errors.append(f'{back_name}: 文件 {len(bb)} 字节，应为 {(n_back) * SECTOR} 字节')
        if back_start < 0 or back_start + n_back > luns[lun]:
            errors.append(f'{back_name}: 写入位置 {back_start}+{n_back} 超出 LUN{lun}（{luns[lun]} 扇区）')
        gpt_plan.append({'lun': lun, 'main': main_name, 'back': back_name,
                         'main_sectors': n_main, 'back_start': back_start, 'back_sectors': n_back,
                         'nds': luns[lun]})
        gpt_names.update((main_name, back_name))
    # partitions
    parts_plan = []
    for name, p in sorted(table.items(), key=lambda kv: (kv[1]['lun'], kv[1]['start'])):
        key = f'{name}.bin'
        if key not in items:
            errors.append(f'备份里缺 {key}')
            continue
        path = bdir / key
        want = items[key]['bytes']
        pbytes = p['sectors'] * SECTOR
        if not path.is_file():
            errors.append(f'备份里缺文件 {path}')
            continue
        if path.stat().st_size != want or want != pbytes:
            errors.append(f'{key}: 文件 {path.stat().st_size} 字节 / 记录 {want} / 分区 {pbytes} 不一致')
            continue
        if p['start'] + p['sectors'] > luns.get(p['lun'], 0):
            errors.append(f'{key}: LUN{p["lun"]} {p["start"]}+{p["sectors"]} 超出 LUN 大小 {luns.get(p["lun"])}')
        parts_plan.append({'name': name, 'file': key, 'path': str(path), 'lun': p['lun'],
                           'start': p['start'], 'sectors': p['sectors'], 'bytes': want})
    # overlap check among partitions
    for i, a in enumerate(parts_plan):
        for b in parts_plan[i + 1:]:
            if a['lun'] != b['lun']:
                continue
            if a['start'] < b['start'] + b['sectors'] and b['start'] < a['start'] + a['sectors']:
                errors.append(f'分区重叠：{a["name"]} 与 {b["name"]}（LUN{a["lun"]}）')
    return gpt_plan, parts_plan, errors


def safety_copy(src, serial):
    """Read-only copy of every LUN's GPT (both) and every unique-data partition before writing."""
    d = HYPER / 'work/stock-safety' / f'{serial}-{time.strftime("%Y%m%d-%H%M%S")}'
    d.mkdir(parents=True, exist_ok=False)
    print(f'先只读保存分区表和唯一数据分区 → {d}', flush=True)
    sums = []
    for lun, nds in sorted(src.luns.items()):
        for name, start, count in ((f'gpt_main{lun}.bin', 0, 6), (f'gpt_backup{lun}.bin', nds - 5, 5)):
            src.read_sectors(lun, start, count, str(d / name))
            sums.append(name)
    names = [u for u in UNIQUE if u in src.parts]
    for u in names:
        p = src.parts[u]
        src.read_sectors(p['lun'], p['start'], p['sectors'], str(d / f'{u}.bin'))
        sums.append(f'{u}.bin')
    with open(d / 'SHA256SUMS', 'w') as f:
        for n in sums:
            f.write(f'{file_sha256(d / n)}  {n}\n')
    return d


def verify_readback(src, plan, sha, tmpdir, verify):
    back = os.path.join(tmpdir, 'readback.bin')
    try:
        src.read_sectors(plan['lun'], plan['start'], plan['sectors'], back)
        got = file_sha256(back, plan['bytes']) if os.path.getsize(back) >= plan['bytes'] else None
    finally:
        if os.path.exists(back):
            os.remove(back)
    return got == sha


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--backup', default=str(DEFAULT_BACKUP), help='完整备份目录（默认 %(default)s）')
    ap.add_argument('--loader', help='9008 firehose 加载器（默认自动查找）')
    ap.add_argument('--offline', action='store_true', help='不连设备，只离线核对备份与 GPT/写入计划')
    ap.add_argument('--dry-run', action='store_true', help='连上设备核对并打印计划，不写入（默认复位）')
    ap.add_argument('--quick', action='store_true', help='跳过对 117 个备份文件的完整 sha256 复核（只查大小）')
    ap.add_argument('--verify-userdata', action='store_true', help='写入 userdata 后也读回校验（102 GiB，耗时另约 45–60 分钟）')
    ap.add_argument('--no-verify', action='store_true', help='不读回校验任何写入（不推荐）')
    ap.add_argument('--allow-missing-serial', action='store_true', help='本次 edl 没打印芯片序列号时仍继续')
    ap.add_argument('--yes', action='store_true', help='跳过交互确认（仅供受控脚本/测试）')
    ap.add_argument('--no-reset', action='store_true', help='完成后留在 9008')
    ap.add_argument('--log', default=str(ROOT / 'log/restore_full_backup.log'), help='edl 日志路径')
    a = ap.parse_args()

    bdir = pathlib.Path(a.backup).resolve()
    print(f'备份目录：{bdir}')
    if a.quick:
        st = json.load(open(bdir / 'backup.json'))
        for k, v in st['items'].items():
            p = bdir / k
            if not p.is_file() or p.stat().st_size != v['bytes']:
                raise SystemExit(f'备份文件丢失或大小不符：{k}')
        print(f'--quick：{len(st["items"])} 个备份文件存在且大小一致（未复核 sha256）')
    else:
        st = backup_mod.load(str(bdir))
        print(f'备份核对通过：{len(st["items"])} 个文件 sha256 一致')

    serial = (st.get('device') or {}).get('chip_serial')
    gpt_plan, parts_plan, errors = build_plan(bdir, st)
    if errors:
        print('备份/GPT 计划校验失败：')
        for e in errors[:30]:
            print('  -', e)
        raise SystemExit(1)

    total = sum(p['bytes'] for p in parts_plan)
    user = next((p for p in parts_plan if p['name'] == 'userdata'), None)
    order = [p for p in parts_plan if p['name'] != 'userdata']
    print(f'\n备份：{len(gpt_plan)} 套 LUN GPT + {len(parts_plan)} 个分区，共 {total / 2**30:.2f} GiB'
          f'（userdata {user["bytes"] / 2**30:.2f} GiB）' if user else '')
    print(f'备份时的芯片序列号：{serial}，当前槽：{st.get("slot")}')
    print('GPT 写入计划：')
    for g in gpt_plan:
        print(f'  LUN{g["lun"]}: 主 GPT 0..{g["main_sectors"]} 扇区，备份 GPT {g["back_start"]}..'
              f'{g["back_start"] + g["back_sectors"]} 扇区（LUN 共 {g["nds"]} 扇区）')
    print(f'分区写入计划（共 {len(parts_plan)} 个；顺序：其余分区 → super → userdata）：')
    by_name = {p['name']: p for p in parts_plan}
    for nm in sorted(n for n in by_name if n not in ('super', 'userdata')):
        q = by_name[nm]
        if q['bytes'] >= (1 << 20) or nm in ('boot_a', 'vendor_boot_a', 'vbmeta_a', 'vbmeta_b'):
            print(f'  {nm:18} LUN{q["lun"]} 扇区 {q["start"]:>9}  {q["bytes"] / 2**20:8.1f} MiB')
    for nm in ('super', 'userdata'):
        if nm in by_name:
            q = by_name[nm]
            print(f'  {nm:18} LUN{q["lun"]} 扇区 {q["start"]:>9}  {q["bytes"] / 2**20:8.1f} MiB')
    if a.offline:
        print('\n离线核对通过（未连接设备）。')
        return 0

    loader = sources.find_loader(a.loader)
    log = pathlib.Path(a.log)
    print(f'\n连接 9008（loader {loader}）…', flush=True)
    src = RawEdl(str(loader), str(log))
    got_serial = (src.sahara or {}).get('chip_serial')
    if got_serial:
        if serial and got_serial != serial:
            raise SystemExit(f'连接的平板芯片序列号 {got_serial} 不是备份所属的 {serial}，不写')
        print(f'设备芯片序列号：{got_serial}（与备份一致）')
    elif serial:
        if not a.allow_missing_serial:
            raise SystemExit('本次 edl 没打印芯片序列号（不是进入 9008 后的首次连接？）。'
                             f'请拔线重新手动进 9008，或确认无误后加 --allow-missing-serial（期望 {serial}）')
        print(f'⚠ 本次 edl 没打印芯片序列号，按 --allow-missing-serial 继续（备份序列号 {serial}）')
    # current table diff
    cur = table_from_parts(src.parts)
    cur_names, bak_names = set(cur), set(st['table'])
    print('\n当前设备分区表与备份的差异（将按备份原样恢复）：')
    print(f'  LUN 总扇区：设备 {src.luns} / 备份 {st["luns"]}')
    removed = sorted(n for n in cur_names - bak_names)
    added = sorted(n for n in bak_names - cur_names)
    moved = sorted(n for n in cur_names & bak_names if cur[n] != st['table'][n])
    print(f'  当前有、备份无：{removed or "无"}')
    print(f'  备份有、当前无：{added or "无"}')
    print(f'  位置不同：{moved or "无"}')

    if a.dry_run:
        print('\n--dry-run：检查都通过，什么都没写。')
        if not a.no_reset:
            try:
                src.reset()
                print('已复位退出 9008。')
            except sources.SourceError as e:
                print(f'复位失败（拔线长按电源键重启即可）：{e}')
        return 0

    print('\n注意：这会覆盖当前 GPT 与全部 105 个分区（含唯一数据分区与 userdata），把平板恢复成备份里的 Android 系统。')
    flash_mod.confirm('\n确认用这份完整备份写回 GPT 和全部分区？', 'restore', a.yes)
    flash_mod.confirm('\n确认清掉当前 iPadOS 数据并把安卓系统与用户数据恢复成 2026-12-05 备份？', 'android', a.yes)

    safety = safety_copy(src, got_serial or serial)
    print(f'安全副本已保存：{safety}', flush=True)
    flash_mod.forget_record(got_serial or serial)

    tmpdir = tempfile.mkdtemp(prefix='restore-full-', dir=str(ROOT / 'log'))
    t0 = time.time()
    try:
        # 1) GPT
        for g in gpt_plan:
            for kind, start, sectors in (('main', 0, g['main_sectors']), ('back', g['back_start'], g['back_sectors'])):
                path = str(bdir / g[kind])
                sha = file_sha256(path)
                print(f'  写 LUN{g["lun"]} {kind} GPT（扇区 {start}，{sectors} 扇区）…', flush=True)
                src.edl('ws', start, path, f'--lun={g["lun"]}')
                p = {'lun': g['lun'], 'start': start, 'sectors': sectors, 'bytes': sectors * SECTOR}
                if not a.no_verify and not verify_readback(src, p, sha, tmpdir, True):
                    raise sources.SourceError(f'LUN{g["lun"]} {kind} GPT 读回不一致：停止，平板留在 9008')
                print('    读回一致', flush=True)
        parts = src.reread_parts()
        now = table_from_parts(parts)
        if now != st['table']:
            raise sources.SourceError('写完 GPT 后重新读出的分区表与备份不一致：停止，平板留在 9008')
        dup = sorted(n for n in st['table'] if src.names_count.get(n, 0) != 1)
        if dup:
            raise sources.SourceError(f'写完 GPT 后这些分区名在 GPT 里不是唯一：{dup}')
        print('  GPT 写入完成，重新读出的分区表与备份一致', flush=True)

        # 2) partitions: everything except super/userdata first, then super, then userdata
        write_order = [p for p in order if p['name'] != 'super']
        write_order += [p for p in order if p['name'] == 'super']
        if user:
            write_order.append(user)
        done_bytes, todo_bytes = 0, total
        for i, p in enumerate(write_order, 1):
            sha = file_sha256(p['path'])
            if sha != st['items'][p['file']]['sha256']:
                raise sources.SourceError(f'{p["file"]} 在核对后被改动：sha256 不一致，停止')
            ago = time.time() - t0
            rate = done_bytes / ago if ago > 0 and done_bytes else 0
            eta = (todo_bytes - done_bytes) / rate if rate else 0
            print(f'[{i}/{len(write_order)}] 写 {p["name"]}（LUN{p["lun"]} 扇区 {p["start"]}，'
                  f'{p["bytes"] / 2**20:.1f} MiB；已完成 {done_bytes / 2**30:.1f}/{total / 2**30:.1f} GiB'
                  + (f'，约 {eta / 60:.0f} 分钟后写完' if eta else '') + '）…', flush=True)
            tw = time.time()
            src.edl('ws', p['start'], p['path'], f'--lun={p["lun"]}')
            if p['name'] == 'userdata':
                verify = a.verify_userdata and not a.no_verify
            else:
                verify = not a.no_verify
            if verify:
                if not verify_readback(src, p, sha, tmpdir, True):
                    raise sources.SourceError(f'{p["name"]} 读回不一致：停止，平板留在 9008（不要开机）')
                print(f'    读回一致（{time.time() - tw:.0f}s）', flush=True)
            else:
                print(f'    写入完成（{time.time() - tw:.0f}s，未读回）', flush=True)
            done_bytes += p['bytes']

        src.edl('setbootablestoragedrive', BOOT_LUN)
        print(f'\n✅ 完整备份已写回（{len(gpt_plan)} 套 GPT + {len(write_order)} 个分区，用时 {(time.time() - t0) / 60:.1f} 分钟）。'
              f'安全副本：{safety}')
        if not a.no_reset:
            try:
                src.reset()
                print('已复位退出 9008，平板将重启进入备份里的 Android。')
            except sources.SourceError as e:
                print(f'复位失败（拔线长按电源键重启即可）：{e}')
        return 0
    except sources.SourceError as e:
        print(f'\n❌ {e}', file=sys.stderr)
        print('平板留在 9008（没有复位）。完整日志：' + str(log), file=sys.stderr)
        return 1
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
