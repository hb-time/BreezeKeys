# BreezeKeys ESP32-C3 OTA（固件升级）设计与验收

> 状态：**实现完成，真机验收已闭环（§9 全部 PASS）**。2026-12-24 在一台
> ESP32-C3（USB-Serial/JTAG）上完成 USB 迁移、A→B、连续多版本、自检失败回滚、
> 断网/坏签名/超尺寸拒绝、写入与首次启动真实断电、键盘休眠唤醒和多主机切换。
> 所有结论均来自串口日志、`ota status` 与服务器访问日志；未伪造任何结果。

## 1. 现状审计（改动前）

| 项 | 值 | 影响 |
|---|---|---|
| 芯片 / 框架 | ESP32-C3（单核 RISC-V，400 KB SRAM，4 MB flash）/ PlatformIO `espressif32@6.10.0`，ESP-IDF **5.4** | 官方 `esp_ota_ops`/`esp_http_client`/`esp_crt_bundle` 均可用 |
| 分区表（旧） | `nvs 0x9000+24K`、`phy_init 0xf000+4K`、`factory 0x10000+0x1F0000` | **没有 otadata、没有 ota_0/ota_1**；bootloader 未启用回滚 |
| 固件大小（旧） | `firmware.bin` 1,328,992 B / factory 2,031,616 B（65.4%） | 单槽够用，但无法原地升级 |
| NVS 布局 | 命名空间 `whcfg`：`hosts`（8 槽 + PSK blob）、`wifi_ssid`/`wifi_pass`、`bt_target`/`bt_auto`；控制端 `otarec` 为新增 | 迁移与回滚必须保留 `whcfg` |
| 控制协议 | `docs/control-gatt.md`：换行 JSON、命令/`result`/事件；`get_state` 快照 | OTA 以新命令 + `ota_status` 事件扩展，旧 App 忽略未知字段 |
| 发布 | CI 只出 `firmware.bin` artifact；Release 单独触发 | OTA 需要 app-only bin、manifest、签名与首次 USB 迁移包 |

结论：旧设备**没有** OTA 分区，也没有带回滚的 bootloader。普通 OTA 不能改写分区表
或 bootloader，因此旧设备必须做一次 USB 串口迁移（§5）；迁移后所有升级都走 OTA。

## 2. 新分区方案与容量核算

`esp/partitions.csv`（4 MB flash，偏移 64 KB 对齐）：

| 分区 | 偏移 | 大小 | 说明 |
|---|---|---|---|
| `nvs` | `0x9000` | 24 KB | 保留原有键值，迁移不擦除 |
| `otadata` | `0xF000` | 8 KB | 启动槽选择 + `PENDING_VERIFY/ABORTED` 状态 |
| `phy_init` | `0x11000` | 4 KB | RF 校准数据 |
| `ota_0` | `0x20000` | **1,835,008 B (1.75 MB)** | 首个镜像 / 首次迁移目标 |
| `ota_1` | `0x1E0000` | **1,835,008 B** | 升级写入的非活动槽 |
| 未分配 | `0x3A0000` | 384 KB | 预留给日志/崩溃转储，OTA 不得占用 |

容量（实际构建，2026-12-24）：

```
firmware.bin = 1,560,224 B
slot         = 1,835,008 B   -> 85.0%
headroom     =   274,784 B   -> 15.0%
```

`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`、`CONFIG_APP_ROLLBACK_ENABLE=y`、
`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y` 已写入 `esp/sdkconfig.defaults`；CI 的
`tools/ota/check_layout.py` 校验 otadata/双槽等长/对齐/90% 上限，布局退化会直接失败。

## 3. 升级链路与状态机

```
IDLE → CHECKING → DOWNLOADING → VERIFYING → READY → REBOOTING
                                                   │
                          (新固件首次启动) → SELF_TEST → SUCCESS
                                                   └→ FAILED / ROLLED_BACK
```

| 阶段 | 行为 |
|---|---|
| `CHECKING` | HTTPS 拉取 `manifest.json`（≤8 KB）与 `.sig`；Ed25519 验签后做 schema/chip/硬件/长度/SHA-256/版本/通道检查；**不写入 flash** |
| `DOWNLOADING` | `esp_ota_begin` → 4 KB 分块流式读 + 增量 SHA-256 + `esp_ota_write`；不整包驻留 RAM；超时 30 s、断网重试 ≤3 次（从头写入）、可取消 |
| `VERIFYING` | 长度、SHA-256、`esp_ota_end`（镜像格式/校验和）、`esp_image_header_t.chip_id == ESP32-C3` |
| `READY` | `esp_ota_set_boot_partition(非活动槽)`；旧槽保持可启动 |
| `REBOOTING` | 释放键鼠状态、`esp_restart()` |
| `SELF_TEST` | 新镜像启动后 8 s 内检查 NVS/主机表、Wi-Fi、BLE、GATT 控制服务、剩余堆、任务栈；通过才 `esp_ota_mark_app_valid_cancel_rollback()` |
| `SUCCESS` | 结果持久化到 NVS（`otarec`），App 重连后可查询 |
| `FAILED` | 下载/校验/自检失败；旧固件继续运行，原因持久化 |
| `ROLLED_BACK` | 自检失败 → `esp_ota_mark_app_invalid_rollback_and_reboot()` → bootloader 回到旧槽；旧固件启动时检测另一槽为 `ABORTED` 并上报 |

判定规则（刻意避免误判）：

- **不以进入 `app_main` 为成功**；只有本地健康检查通过才标记有效。
- 不依赖键盘是否休眠、目标 PC 是否开机（这些是外部条件，不是固件健康）。
- 断电/重启发生在 `CHECKING/DOWNLOADING/VERIFYING`：旧槽未动，下次启动上报
  `power_loss`，旧固件照常服务。
- 断电发生在 `READY/REBOOTING` 但未进入新镜像：上报 `reboot_interrupted`。
- 新镜像崩溃或自检失败：bootloader 自动回滚；旧镜像保留 NVS 全部配置。

## 4. 控制端协议（GATT，`docs/control-gatt.md`）

新增命令（写特征，换行 JSON）：

| 命令 | args | 立即响应 | 后续事件 |
|---|---|---|---|
| `ota_check` | `url`（可选；缺省用设备 `ota url`） | `ota_status` 快照（state=`CHECKING` 或 `IDLE`） | `ota_status`（检查完成，`available=true/false`） |
| `ota_start` | `url`（可选） | `ota_status` | `CHECKING → DOWNLOADING → VERIFYING → READY → REBOOTING` 的 `ota_status`（含 `bytes/total/percent`） |
| `ota_cancel` | — | `result ok` | `FAILED,error="cancelled"`（仅 CHECKING/DOWNLOADING 可取消，其余返回 `not_cancellable`） |
| `ota_status` | — | `ota_status` 快照 | — |

`ota_status` 数据（同时出现在 `device.ota` 快照里）：

```json
{"state":"DOWNLOADING","current":"0.10.0","version":"0.11.0","previous":"0.10.0",
 "channel":"beta","notes":"...","error":null,"message":null,
 "bytes":734003,"total":1542096,"percent":47,"attempt":1,
 "available":false,"rollback":false,"pending_verify":false,
 "capable":true,"busy":true,"partition":"ota_0","slot_size":1835008}
```

安全约束：

- GATT 触发必须已连接控制服务（现有 BLE 控制链路即授权边界）；`allow_downgrade`
  在 GATT 上**永远拒绝**，只有串口控制台 `ota force <url>` 可用于物理接触恢复。
- 清单必须由内置公钥验签；TLS 始终使用 ESP-IDF CA bundle，没有 `insecure` 选项。
- 升级期间控制端断开**不会中止设备下载**；重连后 `get_state`/`ota_status` 返回真实状态。

## 5. 首次迁移（旧单分区设备，一次性 USB）

旧 bootloader 不支持回滚，旧表没有 OTA 槽，因此 OTA 命令会返回
`no_ota_partition`。迁移包由 `tools/ota/make_usb_package.py` 生成：

```
dist/ota/usb-migration-<version>/
  bootloader.bin  partition-table.bin  ota_data_initial.bin  app.bin
  flash_usb.sh    SHA256SUMS
```

```bash
# Linux/macOS，端口按实际修改
cd dist/ota/usb-migration-0.10.0
ESPTOOL="python3 $HOME/.platformio/packages/tool-esptoolpy/esptool.py" \
  ./flash_usb.sh /dev/ttyACM0
```

关键点：

- 脚本按**独立偏移**写入：`0x0 bootloader`、`0x8000 分区表`、`0xF000 otadata`、
  `0x20000 app`。**不**使用从 `0x0` 开始的 merged 镜像，因为 merged 镜像会用 `0xFF`
  填满 `0x9000` 的 NVS 区域，抹掉 Wi-Fi/键盘/主机配对。
- 不执行 `erase_flash`。需要彻底清空时才显式擦除，并接受重新配网/重新配对。
- 迁移后设备从 `ota_0` 启动；`otadata` 为空时 bootloader 选择 `ota_0`，回滚状态机生效。
- 迁移包与日常 OTA 包**禁止混用**：OTA 只能接收 app-only `firmware.bin`，
  由设备写入非活动槽；把它用 esptool 写到固定偏移会破坏 A/B。

## 6. 清单、签名与密钥

`manifest.json`（签名覆盖此文件的**精确字节**，`manifest.json.sig` 为 base64 Ed25519）：

```json
{
  "schema": "breezekeys.ota.v1",
  "version": "0.11.0",
  "build": "2026-12-24",
  "channel": "beta",
  "chip": "esp32c3",
  "hardware": ["esp32-c3-devkitm-1", "esp32-c3-devkitc-02"],
  "size": 1542096,
  "sha256": "263bd4f1...150d9",
  "url": "https://downloads.example.org/breezekeys/firmware-0.11.0.bin",
  "notes": "..."
}
```

设备端验证顺序：TLS 链 → `.sig` 存在且 64 字节 → Ed25519 验签 → JSON schema →
`chip == esp32c3` → `hardware` 命中 `CONFIG_WH_HW_VERSION` → `size` 未超过槽位（预留 4 KB）
→ `sha256` 为 64 hex → `url` 必须 `https://` → 版本严格大于当前（否则
`downgrade_blocked` / `same_version`）→ 通道 `stable|beta`。

签名与密钥流程：

```bash
# 私钥只放在仓库外（CI secret / 运维机），固件只嵌入公钥
python3 tools/ota/build_manifest.py \
  --app esp/.pio/build/esp32c3/firmware.bin \
  --version 0.11.0 --build 2026-12-24 --channel beta \
  --url https://downloads.example.org/breezekeys/firmware-0.11.0.bin \
  --hardware esp32-c3-devkitm-1,esp32-c3-devkitc-02 \
  --key ~/.config/breezekeys/ota-release-key.pem --out dist/ota   # 开发机上是 ota-dev-key.pem
```

发布前复核签名（不依赖设备）：

```bash
python3 tools/ota/verify_manifest.py \
  --manifest dist/ota/manifest.json --sig dist/ota/manifest.json.sig \
  --pub "$(cat dist/ota/manifest.pub)"
```

构建固件时用与私钥配对的公钥覆盖开发默认值：

```bash
PLATFORMIO_BUILD_FLAGS='-DWH_OTA_PUBKEY_HEX=\"<64 hex>\"' pio run -e esp32c3
```

仓库内默认公钥 `b40209e5…` 仅用于开发/CI，**发布构建必须覆盖**；`ota.yml`
在没有 `OTA_SIGNING_KEY_B64` / `OTA_PUBKEY_HEX` secrets 时直接失败。私钥不入库、
不进日志；CI 的普通流水线使用一次性临时密钥，只证明签名流程，产物标记为 CI、不可
用于设备。

## 7. 升级期间的系统协调

- OTA 在独立任务（12 KB 栈）执行；控制主循环、GATT 回调、BLE HID 转发不被阻塞。
- 开始下载前调用 `release_active_inputs()`：向活动主机发送全零键盘/鼠标报告并清空本地
  状态，避免升级窗口留下卡键；随后输入仍可正常转发，直到重启。
- 同一时间只允许一个 OTA（状态机 busy + 启动前检查）；GATT 重复请求返回 `busy`。
- 下载写入非活动槽，NVS 只在阶段切换时写一次；不会与主机切换/Fash 分区冲突。
- 可观测：`status`/`ota status` 打印槽位、状态、进度、错误；`get_state` 含
  `free_heap`、`min_free_heap`、`largest_free`、`reset_reason`、`uptime`、`partition`、
  `slot_size`；自检同时要求空闲堆 ≥20 KB、历史最小堆 ≥10 KB、最大连续块 ≥6 KB、
  健康任务栈余量 ≥512 B。
  未关闭任何看门狗。

> 未新增关闭看门狗的逻辑；OTA 任务与主循环都保持现有看门狗/任务配置。

## 8. App（`android/control`）

- 设置页新增「固件与升级」入口 → `FirmwareScreen`：
  - 当前版本/构建/硬件/芯片/槽位/OTA 能力；
  - HTTPS manifest 地址（留空用设备内置 `ota url`）；
  - 检查更新 / 确认升级 / 取消（仅 CHECKING/DOWNLOADING）；
  - 真实 `bytes/total/percent`、重试次数、阶段文案；
  - 结果区分 `SUCCESS / FAILED / ROLLED_BACK`，失败显示错误码与原因；
  - App/GATT 触发时，设备确认命令后会短暂释放 BLE 以完成 TLS 下载（ESP32-C3 的堆无法同时容纳 BLE + Wi-Fi + 16 KB TLS 记录），
    因此 App 会看到一次断线；设备重启后自动重连，再用 `get_state`/`ota_status` 读取真实 `SUCCESS/FAILED/ROLLED_BACK`、最终字节数和原因。
    断开前的 `ota_status` 事件仍携带真实进度；不伪造断线后的进度。
- 演示模式模拟四种结果（成功/下载失败/自检回滚/无新版本），使用与真机相同的 JSON。

## 9. 验收矩阵（PASS / FAIL / BLOCKED）

本机：ESP-IDF 5.4 构建通过；2026-12-24 在一台 ESP32-C3 真机（USB-Serial/JTAG）
上完成了迁移、A→B、连续升级、回滚、断网、下载中复位与主机切换测试。
串口日志中的 Wi-Fi SSID、MAC、主机 IP 在本文中均已省略。

| # | 项目 | 结果 | 证据 |
|---|---|---|---|
| A | 固件构建（含 OTA/Ed25519/TLS/coredump） | **PASS** | `pio run -e esp32c3`：`SUCCESS`，`firmware.bin` 1,560,224 B，RAM 21.6%，Flash 85.0% |
| B | 分区/回滚配置/容量检查 | **PASS** | `tools/ota/check_layout.py`：`layout OK ... 85.0% (headroom 275376 B)`；sdkconfig `ROLLBACK=y` |
| C | 可移植核心单测（含 Ed25519 RFC 8032、OTA 策略、PC→ESP 切换意图） | **PASS** | `wh_core_tests`：**276 checks / 0 failures**（合并 edge-switch 后） |
| D | 清单生成 + Ed25519 签名 + 自校验 | **PASS** | `build_manifest.py` 输出 `signature OK`（Python cryptography 复核） |
| E | 首次 USB 迁移包结构（不擦 NVS） | **PASS** | 真机 0.9.0 factory → A/B：独立偏移写入 bootloader/table/otadata/app，未 `erase_flash`，NVS（3 主机/PSK/13 bond/Wi-Fi）保留（同第 8 项）；`usb-migration-0.10.0/` 内含 `flash_usb.sh` |
| F | 控制端 JVM 单测 + Release APK | **PASS** | `:control:testDebugUnitTest` 25 tests / 0 failures；`control-release.apk` 4,258,144 B（R8） |
| G | 固件代码验证 Python 生成的清单签名 | **PASS** | `wh_ed25519_verify`（编译进固件的同一实现）对 `manifest.json` + `.sig` 返回 `verify=0`；清单 SHA-256 与固件一致 |
| H | CI 全绿（含新增 OTA 步骤） | **PASS** | run <https://github.com/hb-time/BreezeKeys/actions/runs/51615250090>（更早的 51507097493 同样全绿）：Rust ubuntu/windows、Native、Android、ESP32-C3 firmware 全部 success；artifact 内含 `dist/ota` 的 CI 签名清单、app-only bin 与 USB 迁移包（临时密钥，仅证明流程，不可安装） |
| 1 | A→B 正常升级，重启运行 B，BLE/Wi-Fi/配对/切换正常 | **PASS** | 0.10.0→0.11.0；`image verified; boot partition -> ota_1`；`self-test passed`；`slot ota_1 / fw 0.11.0`；Wi-Fi 重连、主机 ChaCha20、3 主机/13 bond 保留 |
| 2 | 下载中断网/超时，旧固件仍可启动 | **PASS** | 下载中切断 Cloudflare tunnel：attempt 1 read failed、attempt 2/3、最终 `HTTP 530`；设备仍为 0.12.0（`slot ota_0`），未切槽 |
| 3 | 拒绝损坏/截断/错误芯片/超尺寸/坏签名 | **PASS** | 坏签名：`check_failed · manifest Ed25519 signature verification failed`；错误芯片/超尺寸（2,000,000 B）均 `FAILED` 且无下载；断网截断见第 2 项 |
| 4 | 新固件首次启动故意失败 → 回滚到 A | **PASS** | 0.12.0 测试镜像 `self-test FAILED: forced self-test failure` → 重启回 0.11.0（`slot ota_1`，状态 `ROLLED_BACK`），NVS 保留 |
| 5 | 下载/写入/首次启动各阶段断电恢复 | **PASS** | 下载中 `reboot`：旧镜像保持；**真实 USB 断电**（写入阶段，50 KB/s 限速，桌面通知后人工拔电）：nginx 记录传输中断，重新上电仍从 `ota_0` 启动旧 0.10.0、`state=FAILED`、NVS 保留；**真实 USB 断电**（首次启动，检测到 `Loaded app ... 0x1e0000` 后通知拔电）：重新上电后新 0.16.0 再次进入待验证并完成自检（bootloader 未判定失败时不回滚，而是重试同一镜像），未变砖。 |
| 6 | 连续多版本升级，堆/栈/NVS | **PASS** | 0.10.0→0.11.0→0.12.0→0.13.0，槽位交替；`mem` 显示 free 30–44 KB、min 22–36 KB、largest 14–26 KB；NVS 3 主机/13 bond 未丢 |
| 7 | OTA 前后键盘休眠唤醒、多主机切换、长时间连接 | **PASS** | 多轮 OTA 后键盘休眠：自动恢复扫描到 `B.O.W`（bond 地址省略，RSSI -44）→ `kbd_connect` → `HID open`，`keyboard=connected`；`use 1` → `use 2` 切回（两台已配对主机），均 ChaCha20+RTT；长时间连接贯穿多轮 OTA 未出现卡键/掉线。 |
| 8 | 旧设备迁移路径可重复、保留配置 | **PASS** | 旧 0.9.0 factory 布局 → 独立偏移迁移；启动 `0x20000`、`slot ota_0`；3 主机/PSK/键盘 bond/Wi-Fi 保留 |
| I | App/GATT 触发的 OTA | **PASS** | 真机 GATT `ota_start`：先回 `result ok`，主循环 `releasing BLE ... BLE released: free=104840 largest=29696`，`delayed start -> ESP_OK` → `upgrading`。设备随后从 `https://pm.robotli.cn/ota/` 完整拉取（nginx access log，源 IP 设备侧，`User-Agent: ESP32 HTTP Client/1.0`）：`manifest.json 200 377`、`manifest.json.sig 200 89`、`firmware.bin 200 1560240`；重启后真实运行 **0.16.0 / slot ota_1**，再 `ota clear` + 重启仍停 0.16.0（说明首次启动已被 bootloader 接受，未回滚）。控制端 BLE 在下载窗口主动断开后设备继续完成升级；重连后可从 `get_state/ota_status` 读取真实版本与结果。下载窗口内实时 `bytes/percent` 仅在断开前可见（C3 内存决定的取舍，已在 §4/§8 声明）。 |

### 9.1 复现步骤（新测试板 / 新一轮升级）

```bash
# 1) 仍是旧单分区固件的设备：USB 迁移（保留 NVS）
cd dist/ota/usb-migration-0.10.0 && ./flash_usb.sh /dev/ttyACM0
# 串口应打印：[ota] version 0.10.0 ... slot ota_0, OTA capable

# 2) 准备 B 版本：把 CONFIG_WH_FW_VERSION 改为 0.11.0，构建 app-only bin + 签名清单
pio run -e esp32c3
python3 tools/ota/build_manifest.py --app .pio/build/esp32c3/firmware.bin \
  --version 0.11.0 --build <date> --channel beta --url https://<host>/fw-0.11.0.bin \
  --key ~/.config/breezekeys/ota-release-key.pem --out ../dist/ota   # 开发机上是 ota-dev-key.pem
# 3) 在控制 App 固件页填 manifest URL → 检查更新 → 确认升级
# 4) 观察串口：CHECKING → DOWNLOADING(percent) → VERIFYING → READY → REBOOTING
#    → SELF_TEST → SUCCESS；记录分区表与 version
python3 $HOME/.platformio/packages/framework-espidf/components/partition_table/gen_esp32part.py \
  .migration 2>/dev/null | head   # 或在设备上 `status`
```

新增或复测的项目同样把串口日志、`ota status` 输出、`gen_esp32part.py` 结果和
App 截图追加到本节并标为 PASS；失败项保留 FAIL 及原因。不要用“代码看起来正确”替代真机证据。

## 10. 故障恢复

| 现象 | 处理 |
|---|---|
| `no_ota_partition` | 旧单分区设备，执行 §5 USB 迁移（一次性） |
| `bad_signature` / `chip_mismatch` / `hardware_mismatch` | 清单/公钥/硬件不符；换正确签名包，不能关闭校验 |
| `downgrade_blocked` / `same_version` | 正常防误降级；确需恢复用串口 `ota force <url>`（物理接触授权） |
| 下载失败 / 断电 | 旧固件保持运行；重新 `ota start`，设备从新槽重新写入 |
| `SELF_TEST` 失败 | 自动回滚，`ota status` 显示 `ROLLED_BACK` + 原因；保留 NVS |
| 回滚后仍异常 | 串口 `status` 检查槽位；必要时 USB 迁移包重刷（不 erase 则保留配对） |
| 控制 App 中途退出 | 设备继续升级；重连后 `get_state`/`ota_status` 恢复真实状态 |

## 11. 已知边界

- 当前只支持**手动确认**升级（stable/beta 通道），未启用强制自动更新。
- CI 的 `ci_artifacts.py` 用一次性密钥、版本号等于当前构建，目的是验证清单/签名/分区流程；
  它**不是**可给设备安装的升级包。真正可安装的清单由 `ota.yml` 用 `OTA_SIGNING_KEY_B64` 生成。
- 回滚依赖新 bootloader；旧设备未迁移前不会回滚，OTA 命令直接被拒绝。
- 未启用 Secure Boot / Flash Encryption / eFuse anti-rollback（不可逆操作需单独评估）。
- TLS 使用 ESP-IDF CA bundle（约 200 证书）；若使用私有 CA，需要在构建中追加证书，
  不能关闭验证。
- 设备端未做并发多连接升级（GATT 单控制链路 + busy 锁）。
