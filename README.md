# TB710FU · 原生 iPadOS 27.0.1 (24A446) 移植

在 **联想小新 Pad Pro GT（TB710FU，SM8650Q-AB / Adreno 750）** 上以原生方式启动 Apple iPadOS 27.0.1（24A446，arm64e，4 KiB 页 XNU 12377.121.6）的完整移植工程：prelinked XNU、launchd、SpringBoard/backboardd、NativeMetal（Adreno 750，零 Vulkan）、Wi‑Fi 7 / 蓝牙、触控 / 键盘、显示 / 背光 / 音频 / 电池、VideoToolbox 硬件解码与 USB CDC 诊断台。

本分支 `ipados-27` 同时是一份**可复用的适配模板与实测记录**：所有有效结论、已修项、未修项、踩坑与宿主机自动化脚本都在这里，目标是让他人在适配同 SoC / 同系列设备时尽量开箱即用。

> 状态速览（2026-12-25，详见 [STATUS.md](STATUS.md) 与 [docs/IPADOS27_PORT.md](docs/IPADOS27_PORT.md)）
>
> - **可用**：启动到 SpringBoard、Legacy GOP 显示、NativeMetal GPU、触控/虚拟键盘、Wi‑Fi 自动连接 + DHCP + Safari 上网、蓝牙 HCI/BlueTool、音频输出、电池/充电遥测、硬件视频解码（4K50/1080 direct）、自动锁屏/熄屏背光、CDC 诊断台、Data 持久化。
> - **未完成**：App Store 登录（转圈后「验证失败/发生未知错误」）与主页白屏、8K/640×360 视频显示问题、Wi‑Fi 速率（千兆约 500 Mbps）、USB SDP 400 mA、蓝牙音频路由、小组件 `Too many corpses`、冷启动花屏、AppSync/FairPlay 解密未移植。

---

## 硬件与目标

| 项目 | 规格 |
|---|---|
| 设备 | Lenovo TB710FU（小新 Pad Pro GT） |
| SoC | Qualcomm SM8650Q-AB（Snapdragon 8 Gen 3） |
| GPU | Adreno 750（AGXMetalA750） |
| 内存 / 存储 | 8 GB RAM / UFS（LUN0 用户区 + LUN4 启动链） |
| 屏幕 | 3200×2000，120 Hz，DPU 直通扫描（`dpu-scanout=2` + `tb710fu-dpu-scanout=1`） |
| 触控 / 背光 | Novatek NT36532（SPI）/ 双 SY7758（GENI I2C） |
| Wi‑Fi / 蓝牙 | WCN7850（Wi‑Fi 7 + BT，PCIe + QUP2 SE6 UART） |
| 视频 | Iris33 VPU（`vpu33_4v.mbn`）+ VtHost / VtParavirt |
| 音频 / 电源 | AW88461 ADSP + TDM 扬声器 / PMK8550 + PM8550 + GLINK 电池遥测 |
| 目标系统 | iPadOS 27.0.1（24A446），arm64e，4 KiB 页，XNU 12377.121.6 |

## 启动链与架构

```
stock ABL (slot A)
  └─ boot_a      DarwinBoot（未改动 bootloader / GPT / Data）
       └─ vendor_boot_a  payload FAT (UNXNFAT1, 150 MiB)
            ├─ kernel.macho   严格 prelink 的原生 arm64e XNU（profile ipados-27.0.1-24A446）
            ├─ kernel.map.json / kernel.json
            ├─ GPU addon      gpuaddon-ios27-plugin16.bin（NativeMetal V2 + YCbCr compute shader）
            ├─ userland overlay  /usr/lib, /usr/libexec, LaunchDaemon, 音频驱动, 固件
            └─ ADT / bootargs（999 B < 1016 B 上限）
                 └─ launchd → SpringBoard / backboardd（BacklightMode 钩子）→ 桌面
```

关键设计：

- **4 KiB 页 XNU**：沿用 `ipados-27.0.1-24A446` profile 的 4 KiB 配置；预链接产物 `kernel.macho` 的 `__PRELINK_INFO` 记录实际闭包（当前 58 个 kext，含 `com.apple.driver.FairPlayIOKit`）。
- **严格 prelink + reviewed fixture**：`[kernel.prelink].roots` 决定闭包；未配对的 24A446 内核引用用 `scripts/prelink-fixtures/fileset-*-symbols.json` 做人工复核绑定（hash + size + 符号证据）。
- **零 Vulkan GPU**：NativeMetal V2 以 addon 方式挂载，iOS 27 AIR 缓存用 A750 chip id 修补，GPU 侧做 NV12/P010→RGBA8 compute 转换。
- **系统路径叠加**：内核补丁把 addon 的 `xpc/`、`wifi-bin/`、`bluetooth-bin/`、`bluetooth-lib/`、`audio/`、`firmware/` 覆盖挂到 sealed system 路径；launchd 缓存合并 stock 作业与 `unixnu-wpa_supplicant`、`unixnu-anisetted`、`unixnu-mediaserve`、`unixnu-autolock`、BlueTool 覆盖。
- **只写 Slot A**：只写 LUN4 的 `boot_a` / `vendor_boot_a` / `vbmeta_a`；LUN0 上建立 `unixnu` 分区承载 99 GiB APFS Data（持久化），**不动** LUN0 GPT / super / ABL / bootloader。
- **CDC 诊断优先**：从启动早期就把内核日志、panic、用户态采样通过 DWC3 CDC（`1209:0001`）送到宿主机，开发全程靠它闭环。

## 已验证可用（修复项）

| 领域 | 结论与关键改动 |
|---|---|
| 启动与显示 | Legacy GOP + `GopFramebuffer`（53f49cd，3 级管线 / fence）；120 Hz 面板扫描、DPU 4 管直通；冷启动、亮度滑块、ALS 自动亮度与系统滑块同步 |
| 锁屏 / 背光 / 电源 | `unixnu-autolock` + backboardd `BacklightMode` 钩子；sheng 风格帧门控背光（blank 后关背光、唤醒 2 帧后再亮，无频闪）；双击唤醒不再注入多余 power tap；平台睡眠/唤醒后恢复 CDC 与 Wi‑Fi |
| GPU | NativeMetal V2（plugin16）零 Vulkan 运行：`stage 9/9`、faults 0、DCVS、GPU fence 高优先级完成线程、YCbCr→RGBA8 compute shader（预编译 AIR） |
| 视频 | Iris33 VPU 固件 + 解码器 + SMMU/sandbox；`VtHost` direct 模式默认开启（无 copyFrame）；4K50 H.264 direct 811/811 drop 0 颜色正常；1080p 正常；HEVC 标签 `hvc1` 重打 |
| Wi‑Fi | WCN7850 Stage‑1 SMMU + MHI/QRTR/QMI/ath12k；修复自动连接（`wifid` state set 返回 0、WPA2-only 能力位、自动加入 RSSI 阈值、驱动可用事件循环改为 CAS 原子计数、关闭事件反馈环）；DHCP 与 Safari 打开 apple.com / baidu.com 正常 |
| 蓝牙 | WCN7850 QUP2 SE6 UART，H4 分块/随机地址/页扫描/唤醒通道；BlueTool/bluetoothd + QcaBTType0 适配器上线 |
| 音频 | `Tb710fuAudio` HAL / TDM 扬声器；音量曲线、静音、CoreAudio 同步、待机 tick |
| 电池 / 充电 | PMK8550 RTC 恢复系统时间；ADSP GLINK 电池遥测、充电 UI 属性（百分比/健康/序列号）刷新；自动锁屏 |
| 输入 | NT36532 触控、SPMI 按键、虚拟 USB HID 键盘（CDC `type`）；输入限速与 RealType |
| 认证基础 | 内核 0042 注入 `libunixnu_ios_auth_compat.dylib`（比上游多含商店守护进程的 Keychain 映射）；`unixnu-anisetted` 本机 127.0.0.1:6969 中继 + ADI 持久化（636 B）；APNs/AppleAccount/akd 兼容；`FairPlayIOKit` 已加入 prelink 闭包，`fairplayd.A2` 不再 10 秒重启循环 |
| 持久化 / 服务 | `sheng-data-persist=2` + `data-persist=2` + `owner-dataprotect=1`，99 GiB APFS Data 跨重启保留；`sheng lite jobs` + `BootWatchdogPolicy` 抑制崩溃循环 |
| 诊断 | CDC 命令行（`help/ls/cat/stat/ioreg/ps/disp/frame/gpu/bl/input/cpu/power/sensors/audio/iris/wifi/type/edl/reboot`）；panic 落盘与 CDC 输出；实时日志、采样器、监控与启动报告脚本 |

## 未修复 / 已知问题（只记录现象）

| 问题 | 现象与已定位的根因 |
|---|---|
| **App Store 白屏** | 主页只有「Today / 游戏 / App / 搜索 / 用户」原生按钮，无内容；打开时确有网络突发（约 +1.9k 入 / +0.9k 出包）但随后停止，更像请求被拒或返回空。`fairplayd.A2` 修复后已稳定存活、`anisetted` 返回 200 OK、ADI 已持久化、Safari 可上网，说明问题在 GSA/商店认证链路（`akd`/`appstored`/`amsaccountsd` 的请求头/响应）。 |
| **Apple ID 登录失败** | 输入账号密码后长时间转圈，最终弹「验证失败 / 发生未知错误(位置错误)」；登录窗口出现也慢（疑似 BAA/SEP 或网络重试超时）。已加诊断日志（`10e0fda`）与经 anisetted 的回环中继（`a0ea86b`，2026-12-25 16:33 已刷入并启动到桌面，未及复测登录即恢复 Android，中继日志未捕获到 `ANISETTED` 行）用于记录 GSA HTTP 状态码/错误码/响应体。 |
| **8K 视频静止** | 7680×4320 H.264 High@6.0 无 VT session；`VtHost.cpp` 遗留 `width*height > 4096*2176 → -12910` 硬限制（设备能力 8192×4352）。`a0ea86b` 已去掉该上限（已刷入，未及复测）。 |
| **640×360 画面波动/撕裂** | 解码与 direct 均成功（6 surfaces、295/295 drop 0、无 stage 错），但显示为横向错位滚动色带、颜色错乱且逐帧变化；`a0ea86b` 增加首个采集面几何诊断（`vt X surf0 ...`，已刷入，未及复测）。 |
| **Wi‑Fi 速率** | 千兆网络实测约 500 Mbps；尚未查 MCS/NSS/80 MHz/TX 聚合。 |
| **USB 充电电流** | SDP 上限 400 mA，边亮屏边充会净掉电（`usb-sdp-ma=500` 已请求但未生效）。 |
| **蓝牙音频路由** | 控制器与配对流程已上线，但耳机音频路由未打通。 |
| **小组件崩溃循环** | `LauncherControlExtension`、`CalculatorWidget`、`WorldClockWidget`、`DockFolderViewService` 报 `Too many corpses`。 |
| **冷启动花屏/白屏** | 开机最初若干帧有花屏或短暂白屏。 |
| **MobileSMS / WebKit** | 信息 App 与部分 WebKit 内容异常。 |
| **AppSync / FairPlay 解密** | 未移植 sheng 的 AppSync 运行时与内核补丁，也未构建 `unixnu-fpdec`；因此即使登录成功也无法安装/运行 App Store 加密包（上游 sheng 的 AppSync 同样不提供 FairPlay 解密与商店授权）。 |

更详细的现象、日志证据与排查过程见 [docs/IPADOS27_PORT.md](docs/IPADOS27_PORT.md)。

## 仓库结构

| 路径 | 说明 |
|---|---|
| `board.toml` | 设备身份、组件、内核配置/补丁顺序/prelink roots、ADT、bootargs（999 B）、打包参数 |
| `patches/` | `xnu/ipados27`（设备补丁系列，含 0042 auth 注入）、`xnu/core`、`xnu/gpu-abi`、`pre-os`、`iris33`、`llvm`、`prelink` |
| `package/` | 驱动与内核扩展源码：`Tb710fuWifi`、`Tb710fuBluetooth`、`Tb710fuIris`、`Tb710fuAudio`、`Tb710fuInput`、`Tb710fuPower`、`Tb710fuA750`、`Tb710fuUsbCdc`、`SoftwareAES`、`AppleKeyStoreHooks`、`BootWatchdogPolicy` 等 |
| `tools/` | `build-ipados27-userland.py`、`tb710fu_bootargs.py` 等宿主机/CI 工具 |
| `scripts/` | `prelink-fixtures/`（reviewed 符号绑定）、`ipados27-host/`（宿主机自动化脚本，见下） |
| `.github/workflows/` | `ipados-kernel.yml`（prelink/native/userland）、`ios27-metal-plugin.yml`、`ipados-userdata.yml`、`pack-ipados-boot.yml` 等 |
| `assets/` | 不含 Apple 二进制；构建时从本机合法 IPSW/备份提供 |
| `docs/` | 设计记录、[IPADOS27_PORT.md](docs/IPADOS27_PORT.md) 完整报告与历史文档 |

## 构建与 CI

所有 Apple 二进制、IPSW 成员、签名密钥均不入库；云构建使用 GitHub `macos-26`（Xcode 26.6，Python 3.13）：

1. `ipados-kernel.yml`（`workflow_dispatch`）：
   - `stage=prelink`（默认）：编译原生 arm64e XNU → 严格 prelink → 产出 `artifact-kernel`（`kernel.macho`、`kernel.map.json`、`kernel.json`、`build-prelink.log`）与 `artifact-userland`；
   - `stage=userland`：只重建 Wi‑Fi/蓝牙/背光/认证用户态 overlay。
2. `ios27-metal-plugin.yml`：构建 NativeMetal V2 iOS 27 插件（`gpuaddon-ios27-plugin16.bin` + trustcache）。
3. `ipados-userdata.yml`：生成干净 APFS Data seed（99 GiB，`data.dbr`）。
4. `pack-ipados-boot.yml`：打包可刷入的 `boot.img` / `vendor_boot.img` / `vbmeta.img`。

固定上游版本：`UniXNU@0c1bac3`、XnuPrelink `c9082c97`、QcaBluetooth `2e10ce0`、NativeMetal 对应 iOS 27 插件提交；均在工作流中 pin。

本地校验：

```sh
python3 tools/tb710fu_bootargs.py --check
```

## 打包与刷机（只写 Slot A）

宿主机脚本在 [scripts/ipados27-host/](scripts/ipados27-host/README.md)（需配合外部工作区目录：`repo/UniXNU`、`repo/tb710fu-hyperos`、`work/restart/`、`log/`，用 `TB710FU_ROOT` 指向工作区根）。

流程：下载 CI artifact → `merge_ios27_userland.py` 合并 GPU addon 与 trustcache → `finalize_user110.py` 生成 `boot.img`/`vendor_boot.img`/`vbmeta.img`（校验 bootargs < 1016 B、`offline-key-events=1`、`vsync=120`、`appsync=1`）→ 用户**手动进入新鲜 `05c6:9008`** → `flash_slot_a.py` 只写 LUN4 `boot_a`(112006, 24576 扇区) / `vendor_boot_a`(281670, 24576) / `vbmeta_a`(136634, 16) → 自动重启。

硬性安全约束：

- 只写 slot A 三区；**禁止**写 LUN0 / GPT / ABL / Data / bootloader；
- EDL 必须由用户**手动**进入的新鲜 `05c6:9008`，禁止通过 CDC 命令进入；
- bootargs < 1016 B，必须保留 `offline-key-events=1`；
- GitHub 凭据不落库（`GH_TOKEN` 或 `GH_TOKEN_FILE`）。

## 设备端 CDC 诊断

设备枚举为 `1209:0001`。常用命令（`log/cdc_fetch.py` 或 `cdc_live110.py` 命令队列）：

```
help | ls [dir] | cat <path> [offset] | stat <path> | ioreg <name> | ps
disp | frame | gpu | bl | input | cpu | power | sensors | audio | iris
wifi [status|scan|join <ssid> [pass]|disconnect|req|trace on|off]
type <text> | edl | reboot
```

日志位置：内核/panic 经 CDC 实时落盘；用户态调试日志 `/private/var/mobile/Library/Logs/unixnu-auth-debug.log`（沙箱进程回退 `/private/var/tmp`、`/private/var/log` 或回环 `/dbg/`）；anisetted 日志 `/private/var/log/unixnu-anisetted.log`；ADI 状态 `/private/var/db/unixnu-auth/adi/{state.json,profile.bin}`。

## 适配新设备指南

1. **先读参考仓**（优先级固定）：`UniXNU-sheng` → `UniXNU-tb710fu` → `UniXNU-caihong`，最后是上游 `UniXNU` 框架；能直接复用的驱动/补丁优先移植，避免重复造轮子。
2. **建板级工程**：复制本分支，改 `board.toml` 的 `[board]`（name/soc/os_profile）、ADT 身份（`chip_id`/`unique-chip-id`）、`[userdata]` LBA 布局、`[payload]` 大小与 bootargs。
3. **先让 CDC 跑通**：内核早期日志 + panic 输出到 CDC 是后续所有调试的前提；保留 `tb710fu-cdc` 同类开关。
4. **内核 profile 与页大小**：确认目标 OS profile（4 KiB vs 16 KiB）、预链接 roots 闭包；新 kext 加入 roots 后跑 `dependency_closure`，对未配对引用写 reviewed fixture（`fileset-*-symbols.json`：原地址、size、sha256、native 符号与证据）。
5. **显示与 GPU**：先 Legacy GOP 出画面，再接 NativeMetal addon；注意 iOS 27 AIR 缓存 chip id 与 sealed system 路径叠加。
6. **驱动分步启用**：存储 → 显示/触控/按键 → 电源/背光/ALS → Wi‑Fi → 蓝牙 → 音频 → 视频；每一步都留 CDC 诊断命令与采样。
7. **用户态 overlay**：launchd 缓存合并、HAL/驱动挂载、auth compat 与 anisetted；用 trustcache 登记所有新二进制。
8. **CI 与打包**：按 `ipados-kernel.yml` / `ios27-metal-plugin.yml` / `ipados-userdata.yml` 顺序产出 artifact，再走 `finalize` 校验链打包。
9. **刷机纪律**：只写 slot A、只用手动新鲜 9008、bootargs 与分区布局做断言；刷前记录 sha256 与计划。
10. **验收清单**：开机时序/稳定性、Wi‑Fi 自动连接、Safari、触控/键盘、音频、视频 4K/1080、锁屏/背光/待机、电池百分比、CDC 日志与 panic。

### 踩坑清单（省时间）

- 4 KiB XNU 下不要给压缩 dyld shared cache 页打单页 text-fixup（`apfs_pagein` `EAUTH 94`）。
- bootargs 超过 1016 B 会被截断/拒绝；每次改动跑 `tb710fu_bootargs.py --check`。
- `ioreg <name>` 过滤在部分 kext 上恒返回 0，判断 kext 是否 prelink 要解析 `kernel.macho` 的 `__PRELINK_INFO`。
- 新加 kext 会让 `matcher_signature` 失效并重新配对；未配对引用必须给出 reviewed fixture，不要放宽匹配。
- launchd 缓存只重建一次（`0027` once-per-boot），改 plist 要确认缓存实际生效。
- Wi‑Fi 自动连接要同时处理：`wifid` state set 返回值、WPA2 能力位、自动加入 RSSI 阈值、驱动可用事件（且避免事件反馈环）。
- 认证兼容层只给白名单进程装 hook；新增守护进程注入要同步 AMFI csid 放行与 Keychain 映射，并用回环日志绕过沙箱写文件限制。
- FairPlayIOKit 必须进 prelink roots 才有 FairPlay 服务；24A446 里 `_kmem_free_external` 需 fixture 绑定，且没有 macOS 26C5035r 的 +4 interior pointer 问题。
- `unixnu-anisetted` 的 ADI 持久化在 `/private/var/db/unixnu-auth/adi`（0600）；历史日志里的 `0 candidates` 是早期 DNS 未就绪，不代表当前故障。
- 不要用 CDC 进 9008；恢复 Android 直接用完整备份（`restore_full_backup.py`，见下节）：脚本强制校验联想官方 key（拒绝 testkey 链）、写回 `boot_a` slot 属性 `0x77`（bit7=0 可启动，bit7=1 会掉 fastboot），并从主 GPT entries + 备份头重建完整备份 GPT。

## 恢复 Android

本机完整备份位于 `repo/UniXNU-tb710fu-iPadOS/work/backup/device-20261205-123859/`（117 项，约 117.8 GiB，已全量 SHA256 校验通过：6 套 LUN GPT + 105 个分区，含启动链 / super / 唯一数据分区 / userdata）。恢复时**直接用这份完整备份写回**，不需要 495 原厂包：

```sh
# 离线核对备份与 GPT/写入计划（不连设备）
python3 scripts/ipados27-host/restore_full_backup.py --backup <备份目录> --offline

# 连手动 9008 只核对并打印计划，不写入
python3 scripts/ipados27-host/restore_full_backup.py --backup <备份目录> --dry-run

# 正式写回（交互确认 restore / android 两次；失败自动停在 9008）
python3 scripts/ipados27-host/restore_full_backup.py --backup <备份目录>
```

写回约束（脚本内置断言，缺一不写）：

1. **联想官方 key，不用 testkey**：备份里的启动链本身就是联想官方 key 签名——`vbmeta_a.bin` / `vbmeta_system_a.bin` / `boot_a.bin` / `recovery_a.bin` 公钥 sha1 `8fcb864f11f53ed11284615fb67685522085d3a2`（Lenovo RSA4096；`vbmeta_a` flags=0、rollback 0；`vbmeta_system_a` rollback 1783209600；`boot_a` rollback 1736035200），`abl_a.bin` 为联想官方 ABL（sha256 `1cdc214a8f5c…`，signer `LENOVO`）。`restore_full_backup.py` 写前用 `avbtool info_image` 校验这 4 个镜像的公钥，不是联想官方 key 就拒绝；写回时会把当前 slot A 的 279 testkey ABL 换回备份的联想官方 `abl_a`，不会留下任何 testkey 签名镜像。
2. **`boot_a` slot 属性 `0x77`（bit7=0）**：LUN4 GPT `boot_a` 的 `attr>>48` 必须是 `0x77`（bit7=0 可启动、bit6=1 successful、retry=6）。ABL 启动失败后会把该字节写成 `0xF7`（bit7=1，`AB_UNBOOTABLE`），随后 ABL **不读 boot 分区**、直接掉 fastboot。脚本在写回主/备份 GPT 前把 `boot_a` 属性强制为 `0x77` 并重算两级 CRC（备份本来就是 `0x77` 时不改动），写后重新 `printgpt` 再断言 `attr>>48 == 0x77` 且 bit7=0。
3. **完整备份 GPT 重建**：备份工具的 `gpt_backup<L>.bin` 只存了尾部（从 `alternate_lba - entries_sectors` 读起），而本板备份 GPT 的 entries 实际在 `alternate_lba - 4`（5 扇区：entries + 填充 + 头）。脚本从主 GPT 的 entries 数组 + 备份文件末扇区的备份头重建完整 5 扇区备份 GPT（如 LUN0 `30150651..30150656`、LUN4 `1048571..1048576`），并要求备份文件与重建结果尾部逐字节一致、头/entries CRC 与主 GPT 匹配，避免直接写旧产物造成备份 GPT entries 与头 CRC 不一致（LUN0 在 Plan B 后备份 GPT 已被改成 `unixnu` 布局，必须重建覆盖）。

`restore_full_backup.py` 会先只读保存当前 GPT 与唯一数据分区到 `work/stock-safety/`，然后写回 6 套 LUN 的主/备份 GPT，重新 `printgpt` 确认分区表与备份完全一致，再按备份 LUN/start 写回全部 105 个分区（顺序：其余分区 → super → userdata），每写必读回校验（userdata 默认不读回，可加 `--verify-userdata`）。需要手动进入新鲜 `05c6:9008`；写回 117.8 GiB 约需 1–1.5 小时（主要耗在 102 GB userdata）。2026-12-25 16:42 已在设备上执行正式写回（日志 `log/restore_full_backup.stdout.log` 与 `log/restore_full_backup.log`）。详见 [docs/IPADOS27_PORT.md](docs/IPADOS27_PORT.md#恢复-android)。

**只恢复用户数据（原厂系统已刷好时）**：加 `--only userdata,metadata`，只写这两个分区、不写 GPT/不动系统分区；写前要求当前 GPT 里 `userdata`/`metadata` 的 LUN/start/size 与备份一致，并检查 `keystore` 与备份一致（keymaster 密钥决定旧 userdata 能否解密）。`metadata` 是 userdata 的加密配套，必须一起写，否则旧数据解不开。每项写完同样分块读回校验：

```sh
python3 scripts/ipados27-host/restore_full_backup.py --backup <备份目录> --quick --only userdata,metadata
```

另外 `--verify-only` 可只回读校验（6 套 GPT + 105 个分区，含 userdata 流式校验，不写入）。

> `tb710fu.py restore-stock --backup <备份目录> --package <495 包>` 是另一条路（按原厂 495 重建 GPT、清数据，需要解压原厂包密码）；在已有完整备份的情况下不需要它。

## 参考与致谢

- **[UniXNU](https://github.com/UniXNU/UniXNU)** — 核心 Darwin/XNU ARM64e 框架、`GopFramebuffer`、`AppleKeyStoreState`、`SoftwareAES`、`NativeMetal`、`apple-auth-compat`、`appsync` 与 `XnuPrelink`。
- **[UniXNU-sheng](repo/UniXNU-sheng)** — SM8650 参考实现（Wi‑Fi/BT、电源策略、lite 作业表、Apple ID/AppSync 方案）。
- **tb710fu-macos / tb710fu-ipados27-clean** — 同板前期硬件验证与适配基线。
- **[UniXNU-caihong](https://github.com/breezeczz/UniXNU-caihong)** — SM8650 WCN7850 Stage‑1 SMMU、QUP2 SE6 UART 与 HCI VSC shim 参考。
- **[fakerUZI/tb710fu-macos](https://github.com/fakerUZI/tb710fu-macos)** — TB710FU GENI SPI/I2C 与 NT36532 / SY7758 硬件验证。
