# TB710FU · iPadOS 27.0.1 (24A446) 移植报告与现象记录

本文件是 `ipados-27` 分支的完整实测记录：修复项、未修项、现象、诊断方法、踩坑与恢复 Android 步骤。日期：2026-12-25。对应最终构建 `a0ea86b`（kernel CI `51752583840` / userland `10e0fda`）。

## 1. 目标与基线

- 设备：Lenovo TB710FU（SM8650Q-AB，Adreno 750，8 GB，3200×2000 120 Hz NT36532，WCN7850，Iris33 VPU，AW88461 ADSP，SY7758 背光）。
- 系统：iPadOS 27.0.1（24A446），arm64e，4 KiB 页，XNU 12377.121.6；profile `ipados-27.0.1-24A446`。
- 参考优先级：`UniXNU-sheng` → `UniXNU-tb710fu` → `UniXNU-caihong` → 上游 `UniXNU`。
- 工程：`work/restartwt`（本仓），上游 pin：`UniXNU@0c1bac3`、XnuPrelink `c9082c97`、QcaBluetooth `2e10ce0`。

## 2. 启动链与运行时布局

- `stock ABL → boot_a DarwinBoot → vendor_boot_a payload FAT（UNXNFAT1，150 MiB）→ kernel.macho（严格 prelink）→ launchd → SpringBoard/backboardd`。
- Data 在 LUN0 `unixnu` 分区（99 GiB APFS seed，`sheng-data-persist=2 data-persist=2 owner-dataprotect=1`），跨重启持久化。
- bootargs 999 B（上限 1016 B）：`-v serial=3 debug=0x14e kt_fixed_zones=120 -no_slto_panic ... tb710fu-cdc=1 tb710fu-root-partition=unixnu ... lite=1 aks=1 aks-sls=3 no-lc=1 offline-legacy-gop=1 offline-key-events=1 adsp=2 audio=4 battery=1 usb-sdp-ma=500 gpu-power=9 gpu-metal=1 gpu-addon=1 fb-bgra=1 dpu-scanout=2 tb710fu-dpu-scanout=1 tb710fu-touch=3 tb710fu-keys=1 tb710fu-backlight=2 tb710fu-als=1 wifi=5 bt=4 vsync=120 ca-triple-buffer=1 appsync=1`。
- prelink roots 45 项（含排除项 `!AppleOnboardSerial`、`!AppleSMC`）；实际闭包 58 kext（含 `com.apple.driver.FairPlayIOKit`）。
- userland overlay（由 `tools/build-ipados27-userland.py` + auth compat 构建）：
  - `xpc/launchd.plist`（stock + supplicant + BlueTool + anisetted/mediaserve/autolock）
  - `wifi-bin/{unixnu-wpa_supplicant, backboardd, unixnu-autolock, unixnu-mediaserve, unixnu-anisetted}`
  - `bluetooth-bin/{BlueTool, bluetoothd, QcaBluetooth.runtime}`、`bluetooth-lib/{QcaBTType0.dylib, UniXNUBacklightMode.dylib, libunixnu_ios_auth_compat.dylib}`
  - `audio/Tb710fuAudio.driver/Tb710fuAudio`、`firmware/{aw88461_tb710fu.bin, vpu33_4v.mbn}`
  - GPU addon `gpuaddon-ios27-plugin16.bin` + `kernel.macho.trustcache.ios27.plugin16`。

## 3. 已修复项（按主题）

| 主题 | 关键提交 | 说明与验证 |
|---|---|---|
| Wi‑Fi 自动连接 | `6d39e23`、`43757a5`、`b1a7e11` | `wifid` state set 返回 0（`ioctl type 483 set len 1 val 0 -> 0`）、去 MFP/SAE 能力位、自动加入 RSSI 阈值、驱动可用事件重复上报且计数器改 CAS 原子、关闭事件反馈环；`sta=6` 自动连接成功，DHCP 正常，Safari 打开 apple.com / baidu.com |
| Wi‑Fi 扫描/UI | `bf37764`、`b594c66`、`e6a30c5` | 扫描通道/命名扫描透传到射频；双频扫描；5 GHz reg/scan 通道同步 |
| 背光/锁屏/唤醒 | `4643557`、`a6cec8b`、`57b8c7f`、`83c2b67` | 帧门控背光：blank 后关背光、唤醒等 2 帧再亮，消除锁屏频闪；双击唤醒不再注入额外 power tap；背光由 compositor blank/surface swap 驱动 |
| 电源/待机 | `94a4f69`、`8ebb046`、`be6445b`、`0036` | sheng 风格 `native_legacy_power_transition`；平台睡眠后恢复 DWC3 CDC 与 Wi‑Fi；sleep-without-PCS |
| GPU / NativeMetal | `bcc49d2`、`f05f836`、`61b4c51`、`7f6db3a`、`990f76a` | iOS 27 AIR 缓存 A750 chip id；NativeMetal V2 plugin16 零 Vulkan：stage 9/9、faults 0、DCVS；GPU fence 高优先级完成线程；YCbCr→RGBA8 compute shader |
| 视频解码 | `8ba3583`、`8374f2d`、`baf1919`、`1b5ed91`、`44f14da` | Iris33 VPU 固件/解码器/SMMU/sandbox；VtHost direct 默认开启（无 copyFrame）；HEVC `hvc1` 重打；4K50 direct `in 811 out 811 drop 0` 颜色正常；1080p 正常；640×360 解码 `in 295/300 out 295/300 drop 0` |
| 认证基础 | `7547c58`、`b1a7e11`、`45d4942`、`10e0fda`、`a0ea86b` | `auth_compat` dylib + `unixnu-anisetted`（127.0.0.1:6969 环回 Anisette-v3 中继、ADI 落盘 `/private/var/db/unixnu-auth/adi`）；0042 注入白名单 + AMFI csid 放行，扩展到商店守护进程的 Keychain 映射；`FairPlayIOKit` 进 prelink roots（见 §4.1）；诊断日志 + `/dbg/` 中继 |
| 音频 | `2795ad4`、`6cf2938`、`7a09ef5`、`702dba8` | `Tb710fuAudio` HAL、单级功放音量/静音、CoreAudio 同步、音量曲线、待机 tick |
| 电池 / 时间 | `d48fee7`、`c576d0a` | PMK8550 RTC 恢复系统时间；`AppleRawExternalConnected`/`BatteryData`/`ChargerData`/健康与序列号；充电中百分比刷新 |
| 输入 | `53e0035`、`f756b84` | NT36532 触控、SPMI 按键、RealType 输入限速、虚拟 USB HID 键盘（CDC `type`） |
| 启动稳定性 | `5a58bfa`、`d48fee7` | sheng lite jobs + `BootWatchdogPolicy` 抑制 `lskdd`/`xpcproxy` 重启风暴；保留 Apple ID/App Store 守护进程 |
| 持久化 / 挂载 | `7547c58`、`0032`、`0033`、`0034`、`0035` | bindfs 稳定 fsid/uuid；addon skip marker；AIR 缓存 bundle mount/union；Data 持久化 |

## 4. 未修复项与现象记录

### 4.1 App Store 白屏与 Apple ID 登录失败（核心遗留）

现象（2026-12-25 多次复现）：
1. App Store 打开后主页白屏，只有顶部「Today / 游戏 / App / 搜索 / 用户」原生按钮，无任何内容；打开时有一次网络突发（如 14:36:24 打开后 14:36:36→14:37:36 `en0` 入向 +2.8 万包约 21 MB；15:31 打开后一分钟 +1942 入 / +866 出），随后流量回落，不像完全没联网，更像 storefront 请求被拒/返回空。
2. 点「用户 → 登录」要等较久才出现密码框；输入账号密码后长时间转圈，最终弹「验证失败 / 发生未知错误(位置错误)」。
3. Safari 打开 `https://www.apple.com`、`https://www.baidu.com` 正常 → DNS/TLS/外网正常。

已确认的事实：
- `fairplayd.A2` 修复前每 ~10 s 被拉起并 `exit(0)`（7 分钟 ~47 个 pid）；`45d4942` 将 `FairPlayIOKit` 加入 prelink roots 后，`fairplayd.A2` 从开机起一直存活（pid 89，13:53→14:28+ 未重启），`fairplaydeviceid` 也稳定。
- `unixnu-anisetted` 正常：ADI 已 provision 并持久化（`state.json`: `store_guid=66D152B752C0`, `rinfo=84215040`, `device_id=B0B9CBDF-...`, `hw_hex=87eab56a...`；`profile.bin` 636 B 0600）；每次登录点击时日志出现 `GET / -> 200 OK (551/552 B)`（单次 boot 累计约 30 次，全部 200，无 `/reprovision`）。
- 早期日志里的 `connect/TLS failed for gsa.apple.com (0 candidates)`、`lookup failed http=0` 是 ADI 尚未生成、DNS 未就绪阶段的历史记录，非当前状态。
- `akd`/`amsaccountsd`/`appstored`/`storekitd`/`appleaccountd`/`accountsd`/`fairplayd.A2`/`fairplaydeviceid`/`trustd`/`securityd` 均存活；无 AppStore/appstored/amsaccountsd/akd 崩溃报告、无 panic、无 AMFI/MACF 报错。
- 认证兼容层（`libunixnu_ios_auth_compat.dylib`）参考上游设计：内核 0042 注入白名单（上游：akd/accountsd/appleaccountd/Preferences/ind/familycircled/cdpd/cloudd/bird/cloudphotod/photolibraryd/dataaccessd/calaccessd/com.apple.sbd/ProtectedCloudKeySyncing/apsd；本分支额外给商店守护进程做了 Keychain 映射注入）；dylib 提供 Keychain protection-class 映射、anisette 中继、GSA 四元组对齐、AIASSession `cpd`、BAA VM 豁免、AppleAccount Absinthe 跳过、`*.icloud.com` 头对齐、akd APNs 兼容。
- 已加入诊断（`10e0fda`）：`accountsd`/`cdpd`/`cloudd` 等写日志成功，`accountsd` 的 `NSURLSession dataTaskWithRequest:completionHandler:` swizzle 成功；但 iPadOS 27 上 `NSMutableURLRequest` 的 `ak_addAnisetteHeaders` 等为 NOSEL（方法不存在）；`akd`/`appstored`/`amsaccountsd` 因沙箱写不了文件。`a0ea86b` 改为写文件失败时走 `http://127.0.0.1:6969/dbg/<encoded>`，由 anisetted 记入 `/private/var/log/unixnu-anisetted.log`，并记录 GSA/icloud HTTP 状态码、错误码、响应体前 200 字节、耗时。
- 与参考实现的关系：`UniXNU-sheng` 的 iPadOS 27 默认开启 `apple_auth_compat` 与 `appsync`，但**未验证 iPadOS 27 上 App Store 登录**；其 macOS 27.3 验证成功依赖 `FairPlayIOKit` prelink + `SoftwareAES 0x899` + vmm 过滤 + `acm_fastsim=1`，且 BAA 仍失败（`-26275`）、iCloud Keychain 未加入。上游 auth-compat 注入白名单不含 `appstored`/`amsaccountsd`/`storekitd`；本分支额外注入商店守护进程的 Keychain 映射。

可能根因（待中继日志确认）：GSA/商店认证请求头或 `AKAnisetteData` 在 iPadOS 27 上构造不完整/被拒；或 `akd`/`appstored`/`amsaccountsd` 内原生 BAA/SEP 调用阻塞到超时导致登录窗口与结果都慢。`a0ea86b` 已于 2026-12-25 16:33 刷入并启动到桌面；随后用户进入 9008 恢复 Android，未及复测登录（`log/user110_cdc_live.log` 里 `ANISETTED`/`AKDATA`/`NOSEL`/`HTTP` 命中 0 次），中继诊断留给后续适配者复现采集。

### 4.2 视频

- 4K50 H.264（`4k50.mp4`）：`vt direct, 6 surfaces`、`dinv in 811 out 811 drop 0`，无 copyFrame，颜色正常。
- 1080p：direct 正常。
- 8K 7680×4320 H.264 High@6.0：无 VT session（`vt 0 dinv in 0 out 0`），根因 `VtHost.cpp` 遗留 `width*height > 4096*2176 → -12910` 硬限制（设备 ENUM_FRAMESIZES 上限 8192×4352）；`a0ea86b` 去掉该限制，由 `decodableSize` 按设备能力把关（已刷入并启动，未及复测即恢复 Android）。
- 640×360 H.264：解码 direct、6 surfaces、`in 299~300 out 299~300 drop 0`、capture 640×384 stride 640、无 stage 错；但录屏抽帧显示横向错位滚动色带 + 颜色错乱且逐帧变化（小尺寸 direct 采集面→GPU YCbCr 显示路径问题）。`a0ea86b` 增加首帧采集面几何日志（`vt X surf0 <fmt> planes=... p0=...`，已刷入，未及复测）。
- 测试视频通过宿主机 8000 端口根路径提供（`/4k.mp4`、`/8k.mp4`、`/4k50.mp4`、`/1080.mp4`、`/640.mp4`、`/sample-20MB.h264` 等），`scripts/ipados27-host/rangeserve.py` 支持 Range 请求。

### 4.3 其他遗留

- **Wi‑Fi 速率**：千兆网络实测约 500 Mbps，未查 MCS/NSS/80 MHz/TX 聚合。
- **USB 充电**：SDP 模式 400 mA 上限，亮屏使用会净掉电；`usb-sdp-ma=500` 已请求但未生效。
- **蓝牙音频**：控制器、固件、BlueTool/bluetoothd 上线，但耳机配对/音频路由未完成。
- **小组件崩溃**：`LauncherControlExtension`、`CalculatorWidget`、`WorldClockWidget`、`DockFolderViewService` 报 `Too many corpses`。
- **冷启动**：最初若干帧花屏/短暂白屏。
- **MobileSMS / WebKit**：信息与部分 WebKit 内容异常。
- **AppSync / FairPlay 解密**：本分支有 `appsync=1` bootarg，但未移植 sheng 的 AppSync 运行时/内核补丁；anisetted 带 hakios 的 `/v1/fairplay/*` 与 `unixnu-fpdec` 监视逻辑，但未构建 `unixnu-fpdec` 二进制。sheng 的 AppSync 也明确不提供 FairPlay 解密与商店授权。
- **CDC 休眠断开**：设备进入 Idle Sleep 后 USB CDC 断开，需亮屏解锁恢复。

## 5. 构建、打包与刷机链路

1. CI `ipados-kernel.yml stage=prelink`（macos-26）产出 `artifact-kernel`、`artifact-userland`；`ios27-metal-plugin.yml` 产出 GPU addon。
2. 宿主机 `scripts/ipados27-host/watch110.py` 轮询并下载 artifact（runner 排队超时 15 分钟取消时自动重派一次）。
3. `merge_ios27_userland.py`：合并 userland 到 GPU addon，登记 trustcache。
4. `finalize_user110.py`：生成 `boot.img` / `vendor_boot.img` / `vbmeta.img`，断言 bootargs < 1016 B、`offline-key-events=1`、`vsync=120`、`appsync=1`。
5. `wait_reflash.sh` 检测 finalize 产物时间戳后拉起 `auto_reflash110.py`，等待用户**手动**进入新鲜 `05c6:9008`，停旧 logger → 轮转日志 → `flash_slot_a.py` 只写 slot A 三区 → 等 `1209:0001` → 重启 `cdc_live110.py` / `sample110.py` / `monitor110.py`。
6. 结果写 `log/reflash110.out`、`log/flash110_fix.log`。

刷机安全：只写 LUN4 `boot_a`(112006/24576)、`vendor_boot_a`(281670/24576)、`vbmeta_a`(136634/16)；禁止 LUN0/GPT/ABL/Data/bootloader；禁止 CDC 进 9008；bootargs < 1016 B 且保留 `offline-key-events=1`。

## 6. 设备端诊断速查

- CDC `1209:0001` 命令：`help/ls/cat/stat/ioreg/ps/disp/frame/gpu/bl/input/cpu/power/sensors/audio/iris/wifi/type/edl/reboot`。
- `cat <path> <offset>` 每次读 4096 B（`\xNN` 转义）；`ioreg <name>` 过滤不可靠，kext 是否 prelink 看 `kernel.macho` 的 `__PRELINK_INFO`。
- 认证日志：`/private/var/mobile/Library/Logs/unixnu-auth-debug.log`（回退 `/private/var/tmp`、`/private/var/log`、容器 Documents、回环 `/dbg/`）；anisetted 日志 `/private/var/log/unixnu-anisetted.log`；ADI `/private/var/db/unixnu-auth/adi/{state.json,profile.bin}`。
- 视频日志关键字：`vt <id> direct`、`vt <id> dinv: in/out/drop`、`copyFrame`、`vt X surf0`。
- 宿主机日志：`log/user110_cdc_live.log`、`log/user110_samples.log`、`log/user110_cdc_time.log`、`log/user110_boot_report.txt`。

## 7. 恢复 Android

本机完整备份：`repo/UniXNU-tb710fu-iPadOS/work/backup/device-20261205-123859/`。**这份备份自带完整 GPT 与全部分区**，2026-12-25 全量校验通过：

- `backup.json`：`complete: true`，`slot: _a`，芯片序列号 `44826704ebc`，HWID `003050e100400000`；117 项（6 套 LUN 主/备份 GPT `gpt_main0..5.bin`/`gpt_backup0..5.bin` + 105 个分区镜像，含 `super.bin` 19.0 GiB、`userdata.bin` 95.5 GiB、`boot_a/b`、`vendor_boot_a/b`、`abl_a/b`、唯一数据分区 `persist/modemst1/modemst2/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore/cdt/ddr` 等），总计 117.80 GiB。
- 全量 `sha256sum -c SHA256SUMS.all`：**117/117 成功、0 失败**；117 个文件大小与 `backup.json` 记录及 GPT 分区大小逐一吻合（0 个缺失/大小不符）。

恢复直接用这份完整备份写回，**不需要 495 原厂包**（`restore-stock` 是另一条按原厂包重建的路，仅在没有完整备份时才用）。工具：`scripts/ipados27-host/restore_full_backup.py`（宿主机实现，放在 `work/tools/restore_full_backup.py` 同一份）：

```sh
# 1) 离线核对备份、GPT 镜像与写入计划（不连设备）
python3 scripts/ipados27-host/restore_full_backup.py --backup <完整备份目录> --offline

# 2) 设备手动进入新鲜 05c6:9008 后，连上只核对并打印计划（默认复位退出 9008）
python3 scripts/ipados27-host/restore_full_backup.py --backup <完整备份目录> --dry-run

# 3) 再次手动进入新鲜 9008，正式写回（交互确认 restore / android）
python3 scripts/ipados27-host/restore_full_backup.py --backup <完整备份目录>
```

流程与安全设计：

1. `backup_mod.load()` 重新校验备份内 117 个文件的 sha256；校验芯片序列号与备份 `44826704ebc` 一致（`edl` 仅首次连接打印序列号，必要时重新手动进 9008）。
2. **联想官方 key 校验**（不用 testkey）：备份启动链本来就是联想官方签名——`vbmeta_a.bin`/`vbmeta_system_a.bin`/`boot_a.bin`/`recovery_a.bin` 公钥 sha1 `8fcb864f11f53ed11284615fb67685522085d3a2`（Lenovo RSA4096；flags=0；rollback 依次 0 / 1783209600 / 1736035200 / 1），`abl_a.bin` 为联想官方 ABL（sha256 `1cdc214a8f5c…`、signer `LENOVO`）。脚本写前用 `avbtool info_image` 逐个断言这 4 个镜像的公钥，非联想官方 key 直接报错；写回会把当前 slot A 的 279 testkey ABL 换回备份的联想官方 `abl_a`，不留任何 testkey 镜像。
3. **完整备份 GPT 重建**：备份工具的 `gpt_backup<L>.bin` 只保存了尾部（从 `alternate_lba - entries_sectors` 读起：LUN0 2 扇区、LUN4 4 扇区），而本板备份 GPT 的 entries 实际位于 `alternate_lba - 4`（5 扇区：entries + 填充 + 头）。脚本从主 GPT 的 entries 数组 + 备份文件末扇区的备份头重建完整 5 扇区备份 GPT（LUN0 `30150651..30150656`、LUN1/2 `5115..5120`、LUN3/5 `8187..8192`、LUN4 `1048571..1048576`），并断言：备份头 CRC 有效、`my_lba/alternate_lba/entries/entry_size/entries_crc` 与主 GPT 一致、备份文件与重建结果尾部逐字节一致。这样避免旧备份产物写回后备份 GPT entries 与头 CRC 不一致（Plan B 已把设备 LUN0 备份 GPT 改成 `unixnu` 布局，必须重建覆盖）。
4. **`boot_a` slot 属性 `0x77`（bit7=0）**：LUN4 `boot_a` 的 `attr>>48` 必须是 `0x77`（bit7=0 可启动、bit6=1 successful、retry=6）；bit7=1（`0xF7`，`AB_UNBOOTABLE`）时 ABL 不读 boot 分区、直接掉 fastboot。脚本在写回前把主/备份 GPT 的 `boot_a` 属性强制为 `0x77` 并重算两级 CRC（备份主/备本来就是 `0x77` 时不改），写后重新 `printgpt` 再断言 `attr>>48 == 0x77` 且 bit7=0。
5. 打印当前设备 GPT 与备份差异（当前设备因 iPadOS 移植改过 LUN0：有 `unixnu`、无 `super`）。
6. 写入前只读保存当前 GPT（每 LUN 主 6 扇区 + 备份 5 扇区，完整包含 LUN4/LUN0 备份 entries）与唯一数据分区到 `repo/tb710fu-hyperos/work/stock-safety/<serial>-<ts>/`（含 `SHA256SUMS`）。
7. 写回 6 套 LUN 的主 GPT 与重建后的备份 GPT，每次写后读回校验；重新 `printgpt`，要求分区表与 `backup.json` 的 `table` 完全一致、分区名唯一、`boot_a` 属性 `0x77`，否则停止并留在 9008。
8. 按备份的 LUN/start 写回全部 105 个分区：顺序为「除 super/userdata 外全部分区（启动链、固件、system 相关小分区、metadata 等）→ super（19.0 GiB）→ userdata（95.5 GiB）」；每个文件写入前复核 sha256，写完读回校验（`--no-verify` 可关闭；`--verify-userdata` 可让 userdata 也读回，额外约 45–60 分钟）。
9. 全部完成后 `setbootablestoragedrive 1`、清除本项目刷入记录、复位重启进入备份里的 Android。任一步失败都不复位、留在 9008 并写完整日志到 `log/restore_full_backup.log`。

2026-12-25 16:42 起已在本机设备上执行正式写回（`python3 -u work/tools/restore_full_backup.py --yes`，stdout `log/restore_full_backup.stdout.log`，edl 日志 `log/restore_full_backup.log`）。首轮在写完 6 套 GPT 后被「分区名不是唯一」检查拦下：`RawEdl.names_count` 是首次连接的 `printgpt` 快照，GPT 写完后未刷新，旧表里不存在的 7 个分区（metadata/pstoredump/rawdump/super/userdata/vbmeta_system_a/b）计数为 0。已修 `reread_parts()` 在重新 `printgpt` 时同步刷新 `names_count`；首轮只写了 GPT（未动数据分区），读回确认分区表已与备份完全一致、`boot_a attr=0x77`。16:51 在同一 9008 会话以 `--quick --allow-missing-serial --yes` 续跑（备份 sha256 数分钟前刚全量校验，序列号首轮已核对 `44826704ebc`），从第 1 个分区开始写回；中途为加入 userdata 读回校验停掉进程，firehose 被中断后进入 900e 崩溃转储，需长按电源强制关机后重新进 9008。

**只恢复用户数据（2026-12-25 17:15，用户已用另一台电脑刷回 495 原厂包）**：`--only userdata,metadata` 模式（不写 GPT、不动系统分区）：写前要求当前 GPT 的 `userdata`/`metadata` LUN/start/size 与备份一致，并检查 `keystore` 与备份一致（keymaster 密钥在则旧 userdata 可解密）；`metadata`（64 MiB）是 userdata 的 FBE/dm-default-key 配套，必须一起写；先写 metadata 再写 userdata（95.5 GiB），每项写完 256 MiB 分块读回 sha256 对比，失败留在 9008。日志 `log/write_userdata.stdout.log`。

预计耗时：备份 117.8 GiB 在 9008 下约 30–40 MiB/s，正式写回约 1–1.5 小时（主要耗在 102 GB userdata）；`--quick` 可跳过恢复前对 117 个文件的 sha256 复核（此前已全量校验通过）。恢复后首次开机会慢一些（重新校验/挂载数据），桌面与用户数据回到 2026-12-05 备份状态。

## 8. 适配经验（供后续移植）

- 先用 sheng/tb710fu/caihong 的现成驱动与补丁，再考虑上游框架。
- 每个改动保持单变量；prelink 变更必须跑依赖闭包与未配对引用审计；fixture 只做人工复核的精确绑定。
- 显示/触控/电源先于 Wi‑Fi/蓝牙/音频/视频；每步都要能在 CDC 上看到状态。
- launchd 缓存、addon 挂载、trustcache 三者要同步；新二进制必须登记 cdhash。
- 认证类兼容层注意进程白名单、AMFI csid、Keychain 映射、沙箱日志回退（回环中继）。
- 刷机永远只写 slot A，且刷前做 sha256 与 bootargs 断言。

## 9. 后续可继续的方向

1. 认证链路：从 `a0ea86b` 的 anisetted 中继日志读取 GSA HTTP 状态码/错误码，确认是请求头、`AKAnisetteData` 还是 BAA/SEP 超时；必要时把 `appstored`/`amsaccountsd`/`storekitd`/`AppStore` 纳入完整 auth hook（BAA 豁免 + in-process anisette + 请求头）并扩大 HTTP 响应日志主机范围。
2. App Store 下载/安装：移植 sheng 的 AppSync 运行时与内核信任补丁；再评估 FairPlay 解密（`unixnu-fpdec` / Redwood）与商店授权。
3. 视频：验证 8K 去限结果；根据 `vt X surf0` 几何日志修复小尺寸 direct 采集面显示；首帧预热与功耗。
4. Wi‑Fi 速率、USB SDP 电流、蓝牙音频路由、小组件崩溃、冷启动花屏、MobileSMS/WebKit。
