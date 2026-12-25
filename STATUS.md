# TB710FU · iPadOS 27.0.1 (24A446) 状态

> 紧凑状态（硬上限 ≤ 100 行，目标 ≤ 80 行；由 `.githooks/pre-commit` 检查）。
> 分支：`ipados-27`。详细记录见 [README.md](README.md) 与 [docs/IPADOS27_PORT.md](docs/IPADOS27_PORT.md)。

## 当前 Gate（2026-12-25）

- **已硬件验证**：原生 iPadOS 27.0.1 启动到 SpringBoard；120 Hz DPU + NativeMetal（零 Vulkan）；触控/虚拟键盘；Wi‑Fi 自动连接 + DHCP + Safari 上网；蓝牙 HCI/BlueTool；音频输出；电池/充电遥测；Iris33 视频解码 4K50/1080 direct；自动锁屏/熄屏背光；Data 持久化；CDC 诊断台。
- **最后构建**：`a0ea86b`（kernel CI run `51752583840`，userland 来自 `10e0fda`）——含认证日志回环中继、去掉 8K 的 4096×2176 硬上限、640×360 采集面几何诊断；2026-12-25 16:33 已只刷 slot A 并启动到桌面（随后进入 9008 恢复 Android）。
- **已刷入并确认的关键版本**：`c667b5b`（Wi‑Fi 自动连接 + vmm 过滤）、`45d4942`（FairPlayIOKit prelink）、`10e0fda`（认证诊断日志）。
- **Bootargs**：999 B（上限 1016 B），保留 `offline-key-events=1`、`vsync=120`、`appsync=1`、`sheng-data-persist=2`、`aks=1 aks-sls=3`。
- **Flash 范围**：仅 slot A 的 `boot_a` / `vendor_boot_a` / `vbmeta_a`（LUN4）；LUN0 / GPT / ABL / bootloader / Data 不写。

## 已修复里程碑（近期）

1. `6d39e23` / `43757a5` / `b1a7e11`：Wi‑Fi 自动连接（state set 返回 0、WPA2-only 能力、RSSI 阈值、驱动可用事件原子计数、关闭反馈环）。
2. `4643557` / `57b8c7f`：sheng 风格帧门控背光、锁屏无频闪、双击唤醒不多注入 power tap。
3. `8ba3583` / `8374f2d` / `83c2b67`：VtHost direct 默认开启、GPU YCbCr compute 转换、硬件解码 4K50/1080 正常。
4. `7547c58` / `b1a7e11`：`auth_compat` + `unixnu-anisetted`（环回 Anisette-v3 中继、ADI 持久化）；扩展注入到 App Store 相关守护进程的 Keychain 映射。
5. `45d4942`：`FairPlayIOKit` 加入 `[kernel.prelink] roots` + reviewed fixture 绑定 `kmem_free_external`；闭包 58 kext、516/516 引用可解析；`fairplayd.A2` 不再 10 s 重启循环。
6. `10e0fda` / `a0ea86b`：认证诊断日志（文件 + 经 anisetted `/dbg/` 回环中继）；去掉 8K `4096×2176` 限制；640 采集面诊断。

## 未修复 / 只用记录现象（本轮结束后不再修）

- **App Store**：主页白屏（仅 5 个原生按钮）；输入账号密码后长时间转圈 → 弹「验证失败 / 发生未知错误(位置错误)」；登录窗口出现慢。网络正常（Safari 可开 apple.com/baidu.com），`fairplayd.A2`/`akd`/`amsaccountsd`/`appstored`/`storekitd`/`anisetted` 均存活，ADI 已持久化（636 B），`GET / -> 200 OK`。问题在 GSA/商店认证链路；`a0ea86b` 已刷入启动，但未及复测登录即恢复 Android（中继日志 `ANISETTED` 命中 0 次）。
- **视频**：8K 7680×4320 原本被 `VtHost` 4096×2176 硬限制拒绝（已在 `a0ea86b` 去限，未及复测）；640×360 direct 解码 295/295 drop 0 但显示横向错位色带/颜色错乱（采集面几何诊断已加入，未及复测）。
- **Wi‑Fi 速率**：千兆约 500 Mbps（未查 MCS/NSS/80 MHz/TX 聚合）。
- **USB 充电**：SDP 400 mA，亮屏时净掉电。
- **蓝牙音频**：配对/路由未完成。
- **小组件**：`LauncherControlExtension` / `CalculatorWidget` / `WorldClockWidget` / `DockFolderViewService` `Too many corpses`。
- **其他**：冷启动花屏/白屏；MobileSMS/WebKit 异常；AppSync 与 FairPlay 解密未移植。

## 下一步

- 2026-12-25 16:42 起已用完整备份（117 项全量 SHA256 通过，含 6 套 GPT + 105 分区 + userdata）经 `restore_full_backup.py` 直接写回 Android（无需 495 包；脚本强制联想官方 key 校验、`boot_a` attr `0x77`（bit7=0）、重建完整 5 扇区备份 GPT）；首轮 GPT 写后名称计数未刷新被拦，修正后 16:51 在同一 9008 会话续跑（`--quick --allow-missing-serial`），正在写 105 个分区（userdata 95.5 GiB 最后）。日志 `log/restore_full_backup.stdout.log`。
- 后续可选方向（供他人继续）：商店认证链路（GSA HTTP 错误码 / `akd` 设备身份）、`appsync` 运行时 + `unixnu-fpdec`、视频 direct 小尺寸采集面、Wi‑Fi 速率、USB SDP 电流、蓝牙音频。
