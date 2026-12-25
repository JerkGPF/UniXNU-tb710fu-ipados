# ipados27-host — 宿主机自动化脚本（参考实现）

这些是开发 TB710FU iPadOS 27 移植时在 Linux 宿主机上使用的脚本，已做最小参数化以便复用。它们假定一个工作区布局：

```
<TB710FU_ROOT>/
├── repo/UniXNU                 # 官方框架（pinned checkout）
├── repo/UniXNU-tb710fu-ipados  # 本仓库的 clone（或 work/restartwt 指向本仓）
├── repo/tb710fu-hyperos        # Firehose loader / stock 工具（flash_slot_a.py 依赖）
├── work/tools/                 # gh_api.py / download_artifact.py 等（可与本目录重复）
├── work/restart/               # finalize 输出 user110_flashable/ artifact-* 等
└── log/                        # CDC 实时日志、采样、监控、reflash 记录
```

默认根目录由脚本位置推算（`parents[4]`），也可用环境变量覆盖：

```sh
export TB710FU_ROOT=/path/to/workspace
export GH_TOKEN=...            # 或者 GH_TOKEN_FILE=/path/to/github.env（含 GH_TOKEN=...）
# export GH_API_RESOLVE=api.github.com:443:<ip>   # 可选：自定义 DNS 解析
```

## 文件说明

| 脚本 | 作用 |
|---|---|
| `gh_api.py` | 极简 GitHub REST 调用（token 从 `GH_TOKEN` 或 `GH_TOKEN_FILE` 读取） |
| `download_artifact.py` | 下载并解压 GitHub Actions artifact |
| `watch110.py` | 轮询 kernel/userland CI run，成功后自动下载 → merge → finalize（runner 排队 15 分钟被取消时自动重派一次） |
| `watch_userland.py` | 只等 `stage=userland` 的 CI run |
| `merge_ios27_userland.py` | 把 userland artifact 合并进 GPU addon + trustcache |
| `finalize_user110.py` | 生成 `boot.img`/`vendor_boot.img`/`vbmeta.img`，断言 bootargs、offline-key-events、appsync 等 |
| `make_pid1diag_flashable.py` | 调试用：替换 payload 里的 userland/trustcache 后重新打包可刷镜像 |
| `build_restart_payload.py` | 早期构建：从 payload 目录生成 vendor_boot/boot/vbmeta（以 `finalize_user110.py` 为准） |
| `wait_reflash.sh` | 等 watcher 结束并确认 finalize 产物时间戳晚于启动时间后，拉起 `auto_reflash110.py` |
| `auto_reflash110.py` | 等待手动新鲜 `05c6:9008` → 停旧 logger → 轮转日志 → 调 `flash_slot_a.py` → 等 `1209:0001` → 重启日志/采样/监控 |
| `flash_slot_a.py` | 仅写 LUN4 `boot_a`/`vendor_boot_a`/`vbmeta_a` 三区（绝不写 GPT/LUN0/ABL） |
| `cdc_live110.py` | 持续读 CDC `1209:0001` 实时日志 + 命令队列（`log/user110_cdc_cmd.json`） |
| `cdc_fetch.py` | 从 CDC 抓单个命令结果（暂停采样器，避免抢占串口） |
| `sample110.py` | 周期采样（网络计数、进程、内存、背光等）写 `log/user110_samples.log` |
| `monitor110.py` | 监控守护进程/崩溃/关键日志并告警 |
| `report110_boot.py` | 汇总一次启动的时序、崩溃、CPU、功耗与背光，输出 `log/user110_boot_report.txt` |
| `rangeserve.py` | 支持 Range 的静态 HTTP 服务（测试视频，默认 8000 端口） |
| `restore_full_backup.py` | 用平板自己的完整 EDL 备份写回 Android（联想官方 key 校验拒绝 testkey；`boot_a` attr 强制 `0x77` bit7=0；从主 entries + 备份头重建完整 5 扇区备份 GPT；主/备 GPT + 全部分区含 super/userdata，读回校验，失败留 9008；支持 `--offline`/`--dry-run`/`--quick`/`--verify-userdata`/`--verify-only`；`--only userdata,metadata` 在原厂系统上只恢复用户数据+加密配套，写前核对 GPT 位置与 keystore） |

## 常用流程

```sh
# 1) 触发/等待 CI 构建、下载、合并、finalize
export GH_TOKEN=...   # 或 GH_TOKEN_FILE
python3 -u scripts/ipados27-host/watch110.py <plugin-run-id> <kernel-run-id> &
bash scripts/ipados27-host/wait_reflash.sh &

# 2) finalize 完成后，手动让设备进入 9008（05c6:9008），等待 auto_reflash 刷入并重启

# 3) 重启 CDC 日志与监控（auto_reflash 会自动做；手动可用）
python3 scripts/ipados27-host/cdc_live110.py &
python3 scripts/ipados27-host/sample110.py &
python3 scripts/ipados27-host/monitor110.py &

# 4) 生成启动报告
python3 scripts/ipados27-host/report110_boot.py

# 5) 测试视频服务
python3 scripts/ipados27-host/rangeserve.py <视频目录> 8000
```

注意：脚本中的 `user110` 命名来自最后一次实测版本；复用时应按自己的构建/产物命名调整 `watch110.py`、`wait_reflash.sh`、`finalize_user110.py` 中的文件名常量。签名密钥、IPSW、备份、日志均不入库。
