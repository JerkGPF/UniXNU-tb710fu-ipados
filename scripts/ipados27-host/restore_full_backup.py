#!/usr/bin/env python3
"""Restore TB710FU from its own full EDL backup (complete GPT + every partition, including userdata).

Unlike `tb710fu.py restore` (boot chain + super, and only when the partition table is unchanged) and
`tb710fu.py restore-stock` (factory 495 package), this writes the complete backup back verbatim:
  1. LUN0..5 primary and backup GPT: primary from gpt_main<L>.bin; the backup copy is rebuilt from the
     main entries + the saved backup header (the backup tool only saved the tail from alt-entries_sectors,
     while the board keeps the backup entries at alt-4 -> 5-sector copy: entries, padding, header);
  2. re-reads printgpt and requires the partition table to equal backup.json "table", and LUN4 boot_a
     attr>>48 == 0x77 (bit7=0 bootable, bit6=1 successful; bit7=1 is AB_UNBOOTABLE -> fastboot);
  3. writes every (<partition>.bin) recorded in backup.json at its saved LUN/start, including super and
     userdata, reading every write back (userdata readback is optional).
Only Lenovo official-key signed images are accepted (vbmeta_a / vbmeta_system_a / boot_a / recovery_a
public key sha1 8fcb864f...); no testkey chain is written. Requires a fresh manual 05c6:9008 (EDL) and
never flashes slot B separately: the backup already has both slots and the original GPT attributes.
Leaves the tablet in 9008 on any failure.
"""
import argparse, hashlib, json, math, os, pathlib, re, shutil, struct, subprocess, sys, tempfile, time, zlib

ROOT = pathlib.Path(os.environ.get('TB710FU_ROOT', '/home/jerk/Projects/phoneProjects/TB710FU'))
HYPER = ROOT / 'repo/tb710fu-hyperos'
sys.path.insert(0, str(HYPER / 'tools'))
from tb import layout, sources, backup as backup_mod, flash as flash_mod  # noqa: E402

SECTOR = layout.SECTOR
SS = SECTOR
DEFAULT_BACKUP = ROOT / 'repo/UniXNU-tb710fu-iPadOS/work/backup/device-20261205-123859'
UNIQUE = flash_mod.UNIQUE
BOOT_LUN = 1  # Lenovo's script: fh_loader --setactivepartition=1 (xbl_a is on LUN1)
LENOVO_KEY_SHA1 = '8fcb864f11f53ed11284615fb67685522085d3a2'  # Lenovo official RSA4096 (not AOSP testkey)
OFFICIAL_IMAGES = ('vbmeta_a.bin', 'vbmeta_system_a.bin', 'boot_a.bin', 'recovery_a.bin')
BOOT_A_ATTR = 0x77  # bit7=0 bootable, bit6=1 successful, retry=6 (companyProject M5 / 2026-12-12)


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
        out = self.edl('printgpt', ok=r'Parsing Lun 0')
        self.names_count = layout.printgpt_name_counts(out)
        return layout.parse_printgpt(out)

    def reset(self):
        self.edl('reset', '--resetmode=reset')


def table_from_parts(parts):
    return {n: {k: p[k] for k in ('lun', 'start', 'sectors')} for n, p in sorted(parts.items())}


def patch_boot_a_attr(img, kind, value=BOOT_A_ATTR):
    """Ensure boot_a slot attribute byte (attr>>48) == value in a main/backup GPT image; recompute CRCs.

    Returns (new_image_bytes, old_attr_byte). `kind` is 'main' (header at sector 1, entries at
    entries_lba) or 'backup' (image starts at the backup entries, header in the last sector).
    """
    img = bytearray(img)
    if kind == 'main':
        hdr_off = SECTOR
        if img[hdr_off:hdr_off + 8] != b'EFI PART':
            raise ValueError('主 GPT 头缺失')
        entries_lba, cnt, esz = struct.unpack_from('<QII', img, hdr_off + 72)
        ent_off = entries_lba * SECTOR
    else:
        hdr_off = len(img) - SECTOR
        if img[hdr_off:hdr_off + 8] != b'EFI PART':
            raise ValueError('备份 GPT 头缺失')
        entries_lba, cnt, esz = struct.unpack_from('<QII', img, hdr_off + 72)
        ent_off = 0
    target = None
    for i in range(cnt):
        off = ent_off + i * esz
        e = img[off:off + esz]
        if len(e) < 128 or e[:16] == b'\0' * 16:
            continue
        name = e[56:128].decode('utf-16-le', errors='replace').split('\0')[0]
        if name == 'boot_a':
            target = off
            break
    if target is None:
        raise ValueError('GPT 里找不到 boot_a 分区项')
    attr, = struct.unpack_from('<Q', img, target + 48)
    old = (attr >> 48) & 0xFF
    if old != value:
        struct.pack_into('<Q', img, target + 48, (attr & ~(0xFF << 48)) | (value << 48))
        entries = bytes(img[ent_off:ent_off + cnt * esz])
        struct.pack_into('<I', img, hdr_off + 88, zlib.crc32(entries) & 0xffffffff)
        hsize, = struct.unpack_from('<I', img, hdr_off + 12)
        head = bytearray(img[hdr_off:hdr_off + hsize])
        head[16:20] = b'\0\0\0\0'
        struct.pack_into('<I', img, hdr_off + 16, zlib.crc32(bytes(head)) & 0xffffffff)
        h = bytes(img[hdr_off:hdr_off + hsize])
        chk = bytearray(h)
        chk[16:20] = b'\0\0\0\0'
        if zlib.crc32(chk) & 0xffffffff != struct.unpack_from('<I', h, 16)[0]:
            raise ValueError('header CRC 自检失败')
        if zlib.crc32(bytes(img[ent_off:ent_off + cnt * esz])) & 0xffffffff != struct.unpack_from('<I', h, 88)[0]:
            raise ValueError('entries CRC 自检失败')
    return bytes(img), old


def check_official_key(bdir, errors):
    """Require the AVB-signed boot-chain images to carry Lenovo's official key (not AOSP testkey)."""
    avbtool = HYPER / 'tools/avb/avbtool.py'
    for name in OFFICIAL_IMAGES:
        r = subprocess.run([sys.executable, str(avbtool), 'info_image', '--image', str(pathlib.Path(bdir) / name)],
                           capture_output=True, text=True)
        m = re.search(r'Public key \(sha1\):\s+([0-9a-f]{40})', r.stdout)
        if not m or m.group(1) != LENOVO_KEY_SHA1:
            got = m.group(1) if m else '无公钥'
            errors.append(f'{name}: 公钥 sha1 {got} 不是联想官方 key（{LENOVO_KEY_SHA1}），拒绝写回 testkey 链')
    return len(OFFICIAL_IMAGES)


def build_plan(bdir, st):
    """Validate the backup's GPT images against backup.json and build the write plan (no device access)."""
    bdir = pathlib.Path(bdir)
    table = st['table']
    items = st['items']
    luns = {int(k): v for k, v in st['luns'].items()}
    gpt_plan, errors = [], []
    # GPT: primary and backup copies of every LUN
    by_lun = {}
    for n, p in table.items():
        by_lun.setdefault(p['lun'], {})[n] = (p['start'], p['sectors'])
    for lun in sorted(luns):
        main_name, back_name = f'gpt_main{lun}.bin', f'gpt_backup{lun}.bin'
        if main_name not in items or back_name not in items:
            errors.append(f'备份里缺 {main_name} 或 {back_name}')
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
            continue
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
            continue
        ent_bytes = mb[h['entries_lba'] * SECTOR:h['entries_lba'] * SECTOR + h['entries_sectors'] * SECTOR]
        main_ecrc = struct.unpack_from('<I', mb, SECTOR + 88)[0]
        if zlib.crc32(ent_bytes) & 0xffffffff != main_ecrc:
            errors.append(f'{main_name}: 主 GPT 的 entries CRC 校验失败')
            continue
        # Backup GPT: the backup tool only saved the tail from alt-entries_sectors; on this board the
        # backup entries live at alt-4 (5-sector copy: entries, padding, header). Rebuild the full copy
        # from the main entries + the saved backup header, and require the saved tail to match it.
        bb = bf.read_bytes()
        bh_off = len(bb) - SECTOR
        bh = bb[bh_off:bh_off + SECTOR]
        if bh[:8] != b'EFI PART':
            errors.append(f'{back_name}: 末扇区不是 GPT 头')
            continue
        m_my = struct.unpack_from('<Q', mb, SECTOR + 24)[0]
        b_my, b_alt = struct.unpack_from('<QQ', bh, 24)
        b_el, b_cnt, b_esz = struct.unpack_from('<QII', bh, 72)
        b_ecrc = struct.unpack_from('<I', bh, 88)[0]
        hchk = bytearray(bh[:92])
        hchk[16:20] = b'\0\0\0\0'
        if zlib.crc32(hchk) & 0xffffffff != struct.unpack_from('<I', bh, 16)[0]:
            errors.append(f'{back_name}: 备份 GPT 头 CRC 校验失败')
            continue
        if (b_my != h['alternate_lba'] or b_alt != m_my or b_cnt != h['entries']
                or b_esz != h['entry_size'] or b_ecrc != main_ecrc):
            errors.append(f'{back_name}: 备份 GPT 头与主 GPT 不一致（my={b_my} alt={b_alt} '
                          f'entries={b_cnt}@{b_el} esz={b_esz} ecrc={b_ecrc:#010x}/{main_ecrc:#010x}）')
            continue
        full_sectors = b_my - b_el + 1
        if full_sectors < h['entries_sectors'] + 1 or full_sectors > 8:
            errors.append(f'{back_name}: 备份 GPT 区间 {b_el}..{b_my} 不合理')
            continue
        full = bytearray(full_sectors * SECTOR)
        full[:len(ent_bytes)] = ent_bytes
        full[(full_sectors - 1) * SECTOR:] = bh
        if len(bb) > len(full) or bytes(full[-len(bb):]) != bb:
            errors.append(f'{back_name}: 备份尾部与重建的备份 GPT 不一致（不能安全写回）')
            continue
        main_bytes, back_bytes = bytes(mb), bytes(full)
        boot_attr = None
        if lun == 4:
            try:
                main_bytes, old_m = patch_boot_a_attr(main_bytes, 'main')
                back_bytes, old_b = patch_boot_a_attr(back_bytes, 'backup')
            except ValueError as e:
                errors.append(f'LUN4: {e}')
                continue
            boot_attr = (old_m, old_b)
        gpt_plan.append({'lun': lun, 'main': main_name, 'back': back_name,
                         'main_bytes': main_bytes, 'back_bytes': back_bytes,
                         'main_sectors': n_main, 'back_start': b_el, 'back_sectors': full_sectors,
                         'nds': luns[lun], 'boot_attr': boot_attr})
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


VERIFY_CHUNK_BYTES = 256 << 20


def verify_readback(src, plan, sha, tmpdir, verify):
    """Read a written range back in 256 MiB chunks and compare its sha256 with `sha`.

    Chunked so that verifying userdata (95.5 GiB) never needs a 100 GB temp file.
    """
    if not verify:
        return True
    total = plan['bytes']
    chunk = max(1, VERIFY_CHUNK_BYTES // SECTOR)
    back = os.path.join(tmpdir, 'readback.bin')
    h = hashlib.sha256()
    done = 0
    try:
        while done < total:
            first = done // SECTOR
            count = min(chunk, plan['sectors'] - first)
            src.read_sectors(plan['lun'], plan['start'] + first, count, back)
            data = pathlib.Path(back).read_bytes()
            if len(data) != count * SECTOR:
                return False
            h.update(data)
            done += len(data)
            if total >= (1 << 30) and (done >= total or done % (chunk * SECTOR * 4) == 0):
                print(f'      读回校验 {done / 2**30:.1f}/{total / 2**30:.1f} GiB…', flush=True)
    finally:
        if os.path.exists(back):
            os.remove(back)
    return h.hexdigest() == sha


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--backup', default=str(DEFAULT_BACKUP), help='完整备份目录（默认 %(default)s）')
    ap.add_argument('--loader', help='9008 firehose 加载器（默认自动查找）')
    ap.add_argument('--offline', action='store_true', help='不连设备，只离线核对备份与 GPT/写入计划')
    ap.add_argument('--dry-run', action='store_true', help='连上设备核对并打印计划，不写入（默认复位）')
    ap.add_argument('--verify-only', action='store_true',
                    help='只回读校验（6 套 GPT + 105 个分区，含 userdata 流式校验），不写入（默认复位）')
    ap.add_argument('--only', help='只写这些分区（逗号分隔，如 userdata,metadata），不写 GPT/其余分区；'
                                   '当前 GPT 里这些分区的 LUN/start/size 必须与备份一致')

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
    key_checked = check_official_key(bdir, errors)
    if errors:
        print('备份/GPT 计划校验失败：')
        for e in errors[:30]:
            print('  -', e)
        raise SystemExit(1)
    print(f'官方 key 校验：{key_checked} 个镜像均为联想官方公钥 sha1 {LENOVO_KEY_SHA1}（非 testkey）')

    total = sum(p['bytes'] for p in parts_plan)
    user = next((p for p in parts_plan if p['name'] == 'userdata'), None)
    order = [p for p in parts_plan if p['name'] != 'userdata']
    print(f'\n备份：{len(gpt_plan)} 套 LUN GPT + {len(parts_plan)} 个分区，共 {total / 2**30:.2f} GiB'
          f'（userdata {user["bytes"] / 2**30:.2f} GiB）' if user else '')
    print(f'备份时的芯片序列号：{serial}，当前槽：{st.get("slot")}')
    print('GPT 写入计划：')
    for g in gpt_plan:
        extra = ''
        if g['boot_attr']:
            extra = (f'；boot_a attr>>48 备份主/备 {g["boot_attr"][0]:#04x}/{g["boot_attr"][1]:#04x}'
                     f' → 写回 {BOOT_A_ATTR:#04x}（bit7=0 可启动）')
        print(f'  LUN{g["lun"]}: 主 GPT 0..{g["main_sectors"]} 扇区，备份 GPT {g["back_start"]}..'
              f'{g["back_start"] + g["back_sectors"]} 扇区（LUN 共 {g["nds"]} 扇区）{extra}')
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

    if a.verify_only:
        print('\n--verify-only：只回读校验，不写入。', flush=True)
        t0 = time.time()
        vtmp = tempfile.mkdtemp(prefix='verify-restore-', dir=str(ROOT / 'log'))
        bad = []
        try:
            for g in gpt_plan:
                for kind, start, sectors in (('main', 0, g['main_sectors']),
                                             ('back', g['back_start'], g['back_sectors'])):
                    sha = hashlib.sha256(g[f'{kind}_bytes']).hexdigest()
                    p = {'lun': g['lun'], 'start': start, 'sectors': sectors, 'bytes': sectors * SECTOR}
                    ok = verify_readback(src, p, sha, vtmp, True)
                    print(f'  LUN{g["lun"]} {kind} GPT：{"一致" if ok else "不一致"}', flush=True)
                    if not ok:
                        bad.append(f'LUN{g["lun"]} {kind} GPT')
            vorder = [q for q in parts_plan if q['name'] not in ('super', 'userdata')]
            vorder += [q for q in parts_plan if q['name'] == 'super']
            vorder += [q for q in parts_plan if q['name'] == 'userdata']
            for i, q in enumerate(vorder, 1):
                sha = st['items'][q['file']]['sha256']
                ok = verify_readback(src, q, sha, vtmp, True)
                print(f'[{i}/{len(vorder)}] {q["name"]}：{"一致" if ok else "不一致"}', flush=True)
                if not ok:
                    bad.append(q['name'])
            parts = src.reread_parts()
            table_ok = table_from_parts(parts) == st['table']
            boot = parts.get('boot_a')
            attr = (boot['flags'] >> 48) & 0xFF if boot else None
            msg = f'  分区表与备份一致：{table_ok}'
            if attr is not None:
                msg += f'；boot_a attr>>48={attr:#04x}'
            print(msg, flush=True)
            if not table_ok:
                bad.append('GPT 分区表')
            if attr != BOOT_A_ATTR:
                bad.append(f'boot_a attr {attr:#04x}')
        finally:
            shutil.rmtree(vtmp, ignore_errors=True)
        print(f'\n回读校验完成：{len(gpt_plan) * 2} 个 GPT 区间 + {len(parts_plan)} 个分区，'
              f'用时 {(time.time() - t0) / 60:.1f} 分钟；'
              + ('全部一致 ✅' if not bad else f'不一致：{bad} ❌'), flush=True)
        if not a.no_reset:
            try:
                src.reset()
                print('已复位退出 9008。')
            except sources.SourceError as e:
                print(f'复位失败（拔线长按电源键重启即可）：{e}')
        return 0 if not bad else 1

    if a.only:
        only = [x.strip() for x in a.only.split(',') if x.strip()]
        missing = [x for x in only if x not in st['table']]
        if missing:
            raise SystemExit(f'--only 里的分区不在备份 table 中：{missing}')
        for x in only:
            want = st['table'][x]
            got = src.parts.get(x)
            if not got:
                raise SystemExit(f'当前设备 GPT 里没有 {x}（printgpt 未列出），不能安全写回')
            if (got['lun'], got['start'], got['sectors']) != (want['lun'], want['start'], want['sectors']):
                raise SystemExit(f'当前 {x} 与备份位置不符：设备 LUN{got["lun"]} {got["start"]}+{got["sectors"]}，'
                                 f'备份 LUN{want["lun"]} {want["start"]}+{want["sectors"]}；先恢复正确 GPT')
        print(f'\n--only：只写 {only}（不写 GPT、不动其他分区），每项写完读回 sha256 校验。', flush=True)
        ctmp = tempfile.mkdtemp(prefix='only-check-', dir=str(ROOT / 'log'))
        try:
            if 'keystore' in src.parts and 'keystore.bin' in st['items']:
                ok = verify_readback(src, src.parts['keystore'], st['items']['keystore.bin']['sha256'], ctmp, True)
                print(f'  keystore 与备份（keymaster 密钥）: {"一致" if ok else "不一致 —— 旧 userdata 可能无法解密"}',
                      flush=True)
        finally:
            shutil.rmtree(ctmp, ignore_errors=True)
        t0 = time.time()
        tmpdir = tempfile.mkdtemp(prefix='only-write-', dir=str(ROOT / 'log'))
        try:
            plan = [q for q in parts_plan if q['name'] in only]
            plan.sort(key=lambda q: q['name'] == 'userdata')  # 其余先写，userdata 最后
            for i, q in enumerate(plan, 1):
                sha = st['items'][q['file']]['sha256']
                print(f'[{i}/{len(plan)}] 写 {q["name"]}（LUN{q["lun"]} 扇区 {q["start"]}，'
                      f'{q["bytes"] / 2**30:.2f} GiB）…', flush=True)
                src.edl('ws', q['start'], q['path'], f'--lun={q["lun"]}')
                if a.no_verify:
                    print(f'    写入完成（未读回，累计 {(time.time() - t0) / 60:.1f} 分钟）', flush=True)
                elif not verify_readback(src, q, sha, tmpdir, True):
                    raise sources.SourceError(f'{q["name"]} 读回不一致：停止，平板留在 9008')
                else:
                    print(f'    读回一致（累计 {(time.time() - t0) / 60:.1f} 分钟）', flush=True)
            print(f'\n✅ --only 完成：{len(plan)} 个分区已写回并读回校验一致（{(time.time() - t0) / 60:.1f} 分钟）。',
                  flush=True)
        except sources.SourceError as e:
            print(f'\n❌ {e}', file=sys.stderr)
            print('平板留在 9008（没有复位）。完整日志：' + str(log), file=sys.stderr)
            return 1
        finally:
            shutil.rmtree(tmpdir, ignore_errors=True)
        if not a.no_reset:
            try:
                src.reset()
                print('已复位退出 9008。')
            except sources.SourceError as e:
                print(f'复位失败（拔线长按电源键重启即可）：{e}')
        return 0

    print('\n注意：这会覆盖当前 GPT 与全部 105 个分区（含唯一数据分区与 userdata），把备份恢复成 Android 系统。')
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
                data = g[f'{kind}_bytes']
                path = os.path.join(tmpdir, f'gpt_{kind}{g["lun"]}.bin')
                with open(path, 'wb') as f:
                    f.write(data)
                sha = hashlib.sha256(data).hexdigest()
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
        boot = parts.get('boot_a')
        if not boot:
            raise sources.SourceError('写完 GPT 后 printgpt 里没有 boot_a：停止，平板留在 9008')
        attr = (boot['flags'] >> 48) & 0xFF
        if attr != BOOT_A_ATTR:
            raise sources.SourceError(f'boot_a 槽位属性 attr>>48={attr:#04x}，不是 {BOOT_A_ATTR:#04x}'
                                      f'（bit7 {"仍置位" if attr & 0x80 else "不对"}）：停止，平板留在 9008')
        print(f'  GPT 写入完成，重新读出的分区表与备份一致；boot_a attr>>48={attr:#04x}'
              f'（bit7=0 可启动，bit6=1 successful）', flush=True)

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
