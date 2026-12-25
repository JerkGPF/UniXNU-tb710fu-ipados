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

可能根因（待中继日志确认）：GSA/商店认证请求头或 `AKAnisetteData` 在 iPadOS 27 上构造不完整/被拒；或 `akd`/`appstored`/`amsaccountsd` 内原生 BAA/SEP 调用阻塞到超时导致登录窗口与结果都慢。`a0ea86b` 刷入后复现一次登录即可从 anisetted 日志看到 exact HTTP 结果（本分支到此为止只记录现象）。

### 4.2 视频

- 4K50 H.264（`4k50.mp4`）：`vt direct, 6 surfaces`、`dinv in 811 out 811 drop 0`，无 copyFrame，颜色正常。
- 1080p：direct 正常。
- 8K 7680×4320 H.264 High@6.0：无 VT session（`vt 0 dinv in 0 out 0`），根因 `VtHost.cpp` 遗留 `width*height > 4096*2176 → -12910` 硬限制（设备 ENUM_FRAMESIZES 上限 8192×4352）；`a0ea86b` 去掉该限制，由 `decodableSize` 按设备能力把关，待刷入验证。
- 640×360 H.264：解码 direct、6 surfaces、`in 299~300 out 299~300 drop 0`、capture 640×384 stride 640、无 stage 错；但录屏抽帧显示横向错位滚动色带 + 颜色错乱且逐帧变化（小尺寸 direct 采集面→GPU YCbCr 显示路径问题）。`a0ea86b` 增加首帧采集面几何日志（`vt X surf0 <fmt> planes=... p0=...`），待复现记录。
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

本机完整备份：`repo/UniXNU-tb710fu-iPadOS/work/backup/device-20261205-123859/`（121 个分区 bin + `backup.json` + GPT，约 118 GB，含 `super.bin`、`userdata.bin`、启动链与底层固件）。

恢复命令（在 `repo/tb710fu-hyperos/tools` 下）：

```sh
# 可选：让 restore-stock 直接使用已解压的原厂 495 image
mkdir -p work/stock/1.5.04.495
ln -sfn <已解压的 TB710_ZUXOS_1.5.04.495_Tool 目录> work/stock/1.5.04.495

python3 tb710fu.py restore-stock \
  --backup <完整备份目录> \
  --package <原厂 495 包路径或解压目录> \
  --dry-run
python3 tb710fu.py restore-stock \
  --backup <完整备份目录> \
  --package <原厂 495 包路径或解压目录>
```

- `restore-stock` 针对「分区表已改动」场景：按原厂 495 重建 GPT、清除非原厂分区（`unixnu`）、恢复原厂启动链/底层固件、清空数据；需要手动进入新鲜 `05c6:9008`。
- 原厂包为联想官方 `TB710_ZUXOS_1.5.04.495_Tool.7z`（密码由使用者输入，不入库）；本机已解压于 `work/stock495_extract/TB710_ZUXOS_1.5.04.495_Tool`。
- 恢复后首次开机走原厂向导；唯一数据分区/序列号类数据由完整备份回填。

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
