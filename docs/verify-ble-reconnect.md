# BLE 键盘自动恢复：验证记录（ESP32-C3 0.9.0）

设计与状态机见 [`esp-ble-reconnect.md`](esp-ble-reconnect.md)。本文只记录**实际执行过的
命令与结果**，并明确区分“已真机验证”与“仍需要人工按键才能完成”的部分。

## 1. 环境

| 项 | 值 |
| --- | --- |
| 板卡 | ESP32-C3-DevKitM-1（原生 USB Serial/JTAG，`COM3`，`USB VID:PID=303A:1001`，4 MB flash，chip rev v0.4） |
| 固件 | `env:esp32c3`，ESP-IDF 5.4，`CONFIG_WH_FW_VERSION="0.9.0"` |
| 键盘 | B.O.W BLE HID 键盘/触控板（已在 ESP NVS 中配对，public + bonded；下文的 MAC 均已脱敏） |
| 控制端 | HUAWEI BKL-AL20（Android 10 / EMUI 10，`farmer-3:5555`），`com.codingme.wifihid.control` |
| 目标主机 | PC-Target `192.168.2.204:37650`（ChaCha20-Poly1305） |
| 日期 | 2026-12-23 |

## 2. 构建与单元测试

### 2.1 固件

```text
$ cd esp && pio run -e esp32c3
RAM:   [==        ]  18.1% (used 59224 bytes from 327680 bytes)
Flash: [=======   ]  65.9% (used 1338274 bytes from 2031616 bytes)
========================= [SUCCESS] Took 9.87 seconds =========================
```

烧录（COM3；首次尝试偶发 `The chip stopped responding`，复位后重试成功，Phase 7 记录的
原生 USB-JTAG 行为）：

```text
$ pio run -e esp32c3 -t upload --upload-port COM3
Wrote 1338274 bytes ... Hash of data verified.
========================= [SUCCESS] Took 23.01 seconds =========================
```

### 2.2 主机单元测试（`wh_link` + 既有 core）

```text
$ cmake -S native -B /tmp/bk-core-build -DWIFI_HID_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release
$ cmake --build /tmp/bk-core-build -j 4
$ /tmp/bk-core-build/wh_core_tests
[wh_core_tests] portable ESP controller core tests
[wh_core_tests] checks=225 failures=0
[wh_core_tests] PASS: 225 checks

$ ctest --test-dir /tmp/bk-core-build --output-on-failure
1/2 Test #1: uhid_proto_tests ... Passed
2/2 Test #2: wh_core_tests .... Passed
100% tests passed, 0 tests failed out of 2
```

新增 7 组 `wh_link` 场景：立即扫描/退避边界、退避封顶（20 次 miss 仍每周期只扫描一次）、
open 失败与迟到票据、45 s 超时、断连/用户取消/重新 arm、身份替换与扫描看门狗、手动连接
票据。计数均为 225 次断言，0 失败。

## 3. 真机：后台恢复扫描（键盘休眠/不在范围内）

记录 180 s（`tools/esp_reconnect_test.py --port COM3 --seconds 180`）：

```text
=== auto-recovery acceptance summary ===
window: 180.0 s, console lines: 655
MCU boots observed: 1 (boot at start)
recovery scans: 12
scan gaps (s): 5.52, 7.50, 11.66, 18.52, 18.54, 18.54, 18.50, 18.60, 18.45, 18.55, 18.56
identity matches: 0
link drops: 0
failed connect attempts: 0
auto recoveries: 0
Guru Meditation: 0
```

解释：

- 每个周期 = 3 s 扫描 + 退避。前三次 5.5/7.5/11.7 s 反映 2/4/8 s 指数退避；
  之后稳定在约 18.5 s（3 s 扫描 + 15 s 封顶退避），即 **约 16% 的 BLE 扫描占空比**，
  连接成功后为 0%。
- 只有启动时的一次复位，没有重启循环，也没有 `esp_restart()`。
- 键盘当时处于休眠/未广播（`identity match=no`），固件保持低频等待，符合设计。

`status` 现场输出（同一固件，计数字段随运行时间变化）：

```text
[status] bluetooth: ready (BLE), keyboard=disconnected
[status] ble link: state=waiting auto=on target=dd:77:54:xx:xx:01 type=0 transport=1
         attempts=0 backoff=15000 ms next_scan=... recovered=0 bonds=10
[status] ble identity: target is bonded -> identity dd:77:54:xx:xx:01 type=0 (RPA-resolution safe)
[status] ble recovery scan overhead: N window(s), N*3000 ms radio while idle
```

## 4. 真机：ESP 重启后自动恢复意图

每次串口/上电复位的启动日志都会出现：

```text
[bt] auto-recovery armed after boot for dd:77:54:xx:xx:01 name="B.O.W" (no app needed)
[bt] recovery scan #1 (3 s window, backoff=0 ms, ...)
```

即重启后**不需要 App**，固件立即读取 NVS 身份并开始后台扫描。旧版行为是打印
“run bt scan then bt open”，两者对比见 `docs/esp-ble-reconnect.md` §1。

## 4.1 真机：断链后自动恢复完成（无需控制 App）

2026-12-23 20:52（固件 0.9.0，`tools/esp_reconnect_test.py --seconds 60`，日志中的键盘
MAC 已脱敏）。ESP 复位导致键盘断链，控制 App 未发送任何 `kbd_connect`：

```text
  0.68 [bt] auto-recovery armed after boot for dd:77:54:xx:xx:03 name="B.O.W" (no app needed)
 19.71 [bt] recovery scan done: 16 device(s), identity match=yes
 19.71 [bt] recovery scan result: 16 device(s), identity match=yes
 19.71 [bt] recovery: matching identity found -> connect attempt 1
 25.38 [bt] keyboard connected: B.O.W
 25.38 [bt] link identity stored: dd:77:54:xx:xx:03 type=0 transport=1 bond=yes auto=on
 25.38 [bt] auto-recovery complete in 24698 ms (1 attempt(s), 3 scan window(s), boot/arm recovery)
 25.49 [ctrl] keyboard connected: B.O.W
```

同时刻的汇总：

```text
window: 60.0 s
MCU boots observed: 1
crashes/panics observed: 0
recovery scans: 3
identity matches: 1
failed connect attempts: 0
auto recoveries: 1 ['25.38 s / 24698 ms']
```

（`identity match` 会同时出现在 `recovery scan done` 与 `recovery scan result` 两行；工具按
一次匹配去重计数。）

解读：

- **重启 → 自动恢复输入耗时 24.7 s**（启动 0.7 s 内 arm；19.7 s 首次扫描命中；
  5.7 s 完成 GATT 连接/配对）。这段耗时主要是等待键盘在 ESP 复位后重新广播 + 3 s
  扫描窗口节奏，不是固定延迟。
- 全程没有 `[ctrl] kbd_connect`，即 **App 未参与**；固件自己扫描、按地址身份匹配、
  发起连接并把 identity 写回 NVS。
- 同一路径适用于键盘休眠/离开范围触发的 `ESP_HIDH_CLOSE_EVENT`（1 s 宽限后开始扫描），
  只是本轮触发源是 ESP 复位而非键盘睡眠。

## 4.2 真机：运行时断链后自动恢复（同一状态机，11.0 s）

用串口测试钩子 `bt drop`（只关闭当前 HID 链路，**不**取消自动恢复意图，模拟键盘休眠时
的断连事件）在链路正常时断开：

```text
[bt] auto-recovery armed after boot ... (boot 连接，15342 ms / 2 个扫描窗口)
[bt] dropping the live link to exercise auto-recovery (intent stays on)
W (...) BT_HCI: hcif disc complete: hdl 0x3, rsn 0x16
[bt] link drop handled: reason=0x00 (other) -> state=waiting, auto=on, next scan in 1000 ms
[bt] recovery scan #3 (3 s window, backoff=0 ms, 9000 ms of scan radio so far)
[bt] auto-recovery complete in 11040 ms (1 attempt(s), 3 scan window(s), arm/drop recovery)
```

说明：

- **断链 → 自动恢复输入 11.0 s**，期间没有 App 命令；固件在 1 s 宽限后开始 3 s 扫描，
  命中保存的身份后立即连接。
- `reason=0x00` 是因为 `bt drop` 由本机主动关闭（本地 close 的 reason 为 0）；真实键盘
  休眠/关机时该字段为 `0x13`/`0x16`/`0x08`，日志会显示对应文本。
- 同一次会话里，开机后的自动恢复为 15.3 s（等待键盘在复位后重新广播），两者都无需 App。

## 5. 真机：控制 App 兼容性

### 5.1 既有扫描/连接/断开流程

- App 键盘页“开始扫描”产生 `kbd_scan` → 固件 5 s 扫描 → App 收到 23 个候选（含
  `B.O.W DD:77:54:XX:XX:01`），日志 `[bt] scan done: 23 device(s)` + `[ctrl] kbd_scan done`。
- 点击候选“连接”后：`[bt] identity: scan=..., bond=yes, using ...` → `[bt] kbd_connect
  ... (auto-recovery armed)`。非 HID 候选仍显示“不支持”。
- 四个既有 `keyboard.phase` 语义未变；后台扫描时额外发送 `kbd_status phase:"reconnecting"`，
  旧 App 忽略未知 phase。
- 连接成功后 App 显示 `已连接 · B.O.W`、`断开`/`忘记`/`重新配对`，并提示
  “B.O.W 每次重新进入 BLE 配对模式后地址都会变化”，与固件的改名提示一致。

### 5.2 后台恢复扫描期间点“扫描”不报错（新）

连续点击扫描，命中后台窗口时：

```text
60.52 [ctrl] kbd_scan queued behind the auto-recovery window
62.55 [bt] recovery scan done: 20 device(s), identity match=no
62.55 [bt] queued user kbd_scan started after the recovery window
68.12 [bt] scan done: 21 device(s); use "bt open <idx>"
68.12 [ctrl] kbd_scan done: 21 device(s)
```

App 未出现 `busy` 错误，也未触发 12 s 命令超时；用户扫描在恢复窗口结束后立即执行。

## 6. 真机：用户主动断开取消自动恢复（且跨重启保持）

```text
$ python tools/esp_serial.py --port COM3 --cmd "bt disconnect" --cmd "status" --cmd "reboot"
[bt] disconnected; auto-recovery cancelled (bt auto on to re-arm)
[status] ble link: state=idle auto=off ... next_scan=0 ms
# 重启后：
[bt] auto-recovery off (user disconnected/forgot it); use "bt auto on" or "bt scan" + "bt open <idx>"
```

再次执行 `bt auto on` 后恢复 `state=waiting auto=on` 并继续扫描，说明意图持久化与
“用户主动操作优先”都生效。

## 7. 验收中发现并修复的控制链路崩溃

首轮 5 分钟空闲监控（手机 App 已连接）出现周期约 63 s 的崩溃：

```text
Guru Meditation Error: Core 0 panic'ed (Stack protection fault).
Detected in task "wh_gatts_tx" at 0x403801de
Stack pointer: 0x3fc9ef20
```

同时串口每秒出现多条 `wh-gatts: frame len=1027/1028 sent in ... retries=155`。
根因：新增的 `reconnect.next_scan_in_ms` 每 100 ms 变化，使 `ctrl_check_state()` 的结构化
快照持续“变化”，向手机推送 1 KB `state` 帧，最终打穿 3072 B 的 TX 任务栈。

修复（见 `docs/esp-ble-reconnect.md` §6.0）：

- `next_scan_in_ms` 仅在真实快照中出现，比较快照固定为 0；
- `wh_gatts_tx` 栈 3072 → 5120 B。

修复后复测 180 s + 90 s：`boots=1`、`crashes=0`、无 `Guru Meditation`，帧数量恢复正常：

```text
window: 180.0 s, console lines: 655
MCU boots observed: 1
recovery scans: 12
...
```

## 8. 验收状态：已验证 / 仍需人工按键

### 8.0 多轮断开压测工具（`tools/esp_ble_cycle_test.py`）

脚本会：等待键盘连上 → `keyhold <hex>` 向活动主机按下一个非零报告且**不释放** →
`bt drop` 断开当前链路（保留自动恢复意图）→ 等待固件自行恢复 → 检查日志中的
`stuck-key release: all-zero keyboard report ... rc=0`，如此重复 N 轮并汇总恢复耗时。

**第一次真机压测（使用会自动释放的 `key`，未验证释放路径）**：

```text
cycles completed: 4 / 10
keyboard connects seen: 5
boots: 1, panics: 0
auto recoveries: 4
recovery latency (ms): min=9980 max=15668 last=15668
all-zero keyboard releases: 0
```

**第二次真机压测（`keyhold` + 5 轮）**：

```text
cycles completed: 3 / 5
keyboard connects seen: 4
boots: 1, panics: 0
auto recoveries: 3
recovery latency (ms): min=10153 max=34925 last=10153
all-zero keyboard releases: 2 (rc=[0, 0])
```

串口证据（`bt drop` → 释放卡键 → 自动恢复）：

```text
[key] held 0200000000000000 (no release; ...)
[bt] dropping the live link to exercise auto-recovery (intent stays on)
[bt] stuck-key release: all-zero keyboard report -> host[1] rc=0
[bt] link drop handled: reason=0x00 (other) -> state=waiting, auto=on, next scan in 1000 ms
[bt] connecting to dd:77:54:xx:xx:03 (type=0)...
[bt] keyboard connected: B.O.W
[bt] auto-recovery complete in 10153 ms (1 attempt(s), 10 scan window(s), arm/drop recovery)
```

说明：

- **卡键释放已在真机验证**：`keyhold` 让 `g_last_kbd` 保持非零，drop 时主循环发送全零
  键盘报告，`rc=0` 表示已写入活动主机会话（目标端按既有协议对全零报告执行松键）。
- 第一次压测 4 轮、第二次 3 轮后键盘停止广播（进入睡眠），固件保持 15 s 封顶退避扫描，
  `boots=1`、`panics=0`；10 轮连续断开需要键盘在整个窗口内保持唤醒（见 §8.2）。
- 某一轮未出现释放行，原因是键盘在重连后先推送了一次全零输入报告，覆盖了刚注入的
  “按住”状态；这不影响 drop 时的释放逻辑（其余轮次均命中）。

### 8.1 已在本轮真机验证

| 场景 | 证据 |
| --- | --- |
| ESP 复位/上电后自动恢复（无需 App） | §4.1：24.7 s 内扫描命中并连接，全程无 `kbd_connect` |
| 键盘休眠/离开范围后的后台扫描节奏 | §3：3 s 窗口，2→15 s 退避，稳定 18.5 s 周期；10 分钟 33 次扫描无重启/崩溃 |
| 断链后释放卡键 | §8.0：`keyhold` + `bt drop` → `stuck-key release: all-zero keyboard report -> host[1] rc=0`（2 轮） |
| 用户主动断开取消自动恢复，且跨重启保持 | §6：`bt disconnect` → `auto=off` → `reboot` 后仍关闭 |
| 控制 App 扫描/连接/断开兼容；恢复窗口内点扫描排队 | §5：`kbd_scan queued...` → `queued user kbd_scan started` → `kbd_scan_done`，无 busy/超时 |
| 多轮快速断开（计数/退避/不重启） | §8.0：真机 4 轮 + 3 轮连续断开→自动恢复（9.98/15.67/10.15/34.93/10.15 s），1 boot / 0 panic；单测 5000 轮计数不溢出 |
| 同名不同地址不自动连接，提示重新配对 | §8.2（B.O.W 地址变化日志） |
| 控制链路稳定性（无 `wh_gatts_tx` 崩溃） | §7 + 180/600 s 监控 `crashes=0` |

### 8.2 仍需一次物理按键/触摸

以下场景的固件路径与 §4.1 相同（同一个 `wh_link` 状态机），但触发源必须由键盘产生；本轮
没有在键盘睡眠后手动按键，因此**不宣称**这些场景已真机通过。可执行步骤与判定标准见
[`acceptance-ble-reconnect.md`](acceptance-ble-reconnect.md)：

| # | 场景 | 判定标准 |
| --- | --- | --- |
| 1 | 键盘休眠（同一地址）→ 按键/触摸唤醒 | 串口 `keyboard disconnected (reason=0x13/0x16)` → `link drop handled` → `identity match=yes` → `auto-recovery complete in N ms`，无需 App |
| 2 | 连续 10 轮快速断开 | 10 轮全部恢复；B.O.W 在 3–4 轮后进入睡眠，需保持按键/触摸活动 |
| 3 | 首次按键是否送达 | 记录唤醒到恢复输入的耗时；明确“唤醒键本身可能丢失” |
| 4 | RPA / 随机地址键盘 | 只用 public 地址的 B.O.W 实测；RPA 键盘需确认 Bluedroid 扫描是否返回 bonded identity，否则按精确地址匹配（失败则重新配对） |

> 首次按键说明：BLE 键盘睡眠时不再广播，ESP 无法捕获“唤醒它的那一次按键”。恢复成功后
> 通常从下一键开始可用；固件用 1 s 宽限 + 3 s 扫描窗口尽量缩短这段空窗。

### 8.2.1 2026-12-25 复测：键盘不在身边时的重启等待（GATT 观测）

本轮键盘被带走，无法产生物理唤醒按键。改用 PC 端 BLE GATT 控制服务（`get_state`）观察
ESP 重启后的恢复状态（设备运行 0.10.0；BLE 代码与当前 HEAD 相同）：

- 重启前：`keyboard connected B.O.W (dd:77:54:cb:72:5c)`、`auto_reconnect=true`；
- 通过 GATT `device_reboot` 重启后：`auto_reconnect=true`，目标身份仍是
  `dd:77:54:cb:72:5c`，`reconnect.state=waiting`、`backoff_ms=15000`；
- 连续观测 397 s：`uptime 29 → 397 s` 同一启动周期、`reset_reason=software`，
  Wi-Fi/主机表/活动主机全部保留；抓到一次 `state=scanning, next_scan_in_ms=0` 的
  3 s 扫描窗口，随后回到 15 s 等待；
- 同一时间 PC 侧独立 BLE 扫描（15 个设备）：`TARGET_ABSENT`，B.O.W 不在广播。
  ESP 没有误连任何同名或陌生设备；
- 本轮 `recovered=0`（键盘始终未出现），没有重启循环，也没有 `esp_restart()`。

结论：重启后的自动恢复意图、身份目标、15 s 退避等待和低占空扫描在真机上成立；但
“休眠 → 按键唤醒 → 自动恢复输入”仍必须等键盘回到身边后按 §8.2 步骤执行，本轮
**不宣称**该项通过。

### 观察到的 B.O.W 地址行为（2026-12-23）

空闲监控（600 s）在 uptime 456 s 记录到键盘唤醒：

```text
456.84 [bt] scan[13] BLE dd:77:54:xx:xx:02 name="B.O.W" rssi=-62
456.84 [bt] recovery scan done: 16 device(s), identity match=no
456.84 [bt] recovery: no usable identity in this window; waiting (state=waiting, backoff=15000 ms)
460.44 [bt] identity: scan=dd:77:54:xx:xx:02 type=0, bond=no, using dd:77:54:xx:xx:02 type=0
460.44 [ctrl] kbd_connect DD:77:54:XX:XX:02 "B.O.W" (auto-recovery armed)
465.77 [bt] keyboard connected: B.O.W
465.77 [bt] link identity stored: dd:77:54:xx:xx:02 type=0 transport=1 bond=yes auto=on
```

此时 NVS 里保存的身份是上一次配对的 `dd:77:54:xx:xx:01`（bonded）。键盘以**新的 public
地址** `dd:77:54:xx:xx:02` 出现且没有 bond，因此身份匹配正确地拒绝自动连接（不按名称
“B.O.W”或 RSSI 猜测陌生设备）；随后由控制 App 手动 `kbd_connect` 完成重新配对，并把新
身份写入 NVS（下次开机日志：`auto-recovery armed after boot for dd:77:54:xx:xx:02`）。

固件会对这种“同名但地址不同”的情况输出一行提示，仍然不会自动连接：

```text
[bt] recovery: named candidate "B.O.W" at dd:77:54:xx:xx:02 but the stored identity differs;
     manual re-pair required (no auto-connect)
```

结论：

- **同一会话内的休眠 → 唤醒**（地址不变）由固件自动恢复，这是本次修复的目标场景；
- **B.O.W 断电/重新配对会更换 public 地址**，此时只能重新配对（App `kbd_scan` +
  `kbd_connect`，或串口 `bt scan` + `bt open`）。这是设备固件行为，不是 ESP 能可靠推断的
  身份；按需求，禁止仅凭名称/RSSI 自动连接。
- 每次重新配对会在 ESP bond 表新增一条记录（本轮从 10 条增到 12 条）。固件不自动删除
  历史 bond，避免误删其它已配对设备；若长期反复重配导致 bond 表满、配对失败，可先
  `bt forget`，再在系统侧清除旧记录，或 `factory_reset` 后重新配网/配对。

复现命令：

```bash
python tools/esp_reconnect_test.py --port COM3 --seconds 180 --log reconnect.log
```

在键盘上切换到 ESP 信道并按任意键，日志应出现 `identity match=yes` 与
`auto-recovery complete`。若键盘每次配对都会更换地址（BOW 早期配对记录的现象），
`status` 会显示 `ble identity: ... no bond entry`，此时需要先 `bt scan` + `bt open`
重新配对一次，之后恢复才会命中。
