# ESP32-C3 BLE 键盘自动恢复（固件设计说明）

本文记录 BreezeKeys ESP32-C3 固件对 **BLE HID 键盘休眠后无法自动恢复** 问题的根因、
单一重连状态机、脱敏日志、测试方法与真机验收清单。

相关文件：

| 文件 | 作用 |
| --- | --- |
| `esp/src/core/wh_link.c` / `wh_link.h` | 便携、可在主机上单测的重连状态机（唯一策略来源） |
| `esp/src/wh_esp_main.c` | 把状态机接到 Bluedroid/esp_hidh：扫描、打开、身份持久化、卡键释放 |
| `esp/src/bt/esp_hid_gap.c` | 有界 BLE 扫描（`wh_ble_scan_bounded`） |
| `esp/host/wh_core_tests.c` | 主机侧单元测试（含 `wh_link` 的 6 组场景） |
| `tools/esp_reconnect_test.py` | 串口验收记录器（时间戳、扫描间隔、恢复耗时汇总） |

## 1. 根因（按代码路径）

| 现象/代码位置 | 原来的行为 | 后果 |
| --- | --- | --- |
| `wh_esp_main.c` `ESP_HIDH_CLOSE_EVENT` | 只把 `g_bt_connected=false` 并打印日志 | 断连后**没有任何后续动作**，键盘不再被扫描 |
| `wh_esp_main.c` `app_main` 启动路径 | 从 NVS 读出 `bt_bda` 后只提示 “run bt scan then bt open” | ESP 重启后不会自动恢复，必须打开 App 手动扫描 |
| `wh_esp_main.c` `bt_open_watchdog` | 打开尝试超过 15 s 直接 `esp_restart()` | 键盘休眠时不响应连接请求 → 每次重连都可能把 MCU 重启（潜在重启循环） |
| `bt_open_async` / 扫描任务 | 没有任何失败计数、退避或身份匹配 | 不能区分“键盘休眠”和“连接失败”，也没有可审查的重连节奏 |
| 扫描结果表上限 | 结果表先到先得（24 个） | 2.4 GHz 拥挤环境下已配对的键盘可能被挤出列表 |

结论：问题不是某个 BLE supervision timeout 参数，而是 **断连事件与重启路径都缺少
“已配对键盘的后台恢复” 这一层**；再加上“超时就重启”的保护逻辑，使睡眠键盘场景更糟。

区分的断连来源（日志中都会带出来）：

- 键盘省电休眠 / 主动断开：`HID close reason=0x13` (`remote user terminated`)、`0x16`
  (`remote device terminated`)，或 supervision timeout `0x08`；
- ESP 重启：启动横幅 + `auto-recovery armed after boot`；
- Wi-Fi/目标主机断连：`[host]` 会话日志，与 BLE 链路完全独立（`session_tick` 里只处理
  `g_conns`，`bt_link_poll` 里只处理 BLE）。

## 2. 单一状态机

`wh_link.c` 是唯一的策略实现；`wh_esp_main.c` 只负责把事件喂给它并执行它要求的动作。

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> WAITING: arm(target)\n/ 手动连接或开机加载已配对键盘
    WAITING --> SCANNING: tick() 到期\n3 s 有界扫描
    SCANNING --> WAITING: 未匹配 / 扫描卡死\nfails+1，退避 2→15 s
    SCANNING --> CONNECTING: 地址身份匹配\n发连接票据 seq
    CONNECTING --> CONNECTED: OPEN 事件成功\n计数清零
    CONNECTING --> WAITING: open 失败 / 45 s 超时\nfails+1，退避
    CONNECTED --> WAITING: HID close 事件\n(1 s 宽限后开始扫描)
    CONNECTED --> IDLE: disarm()\n用户主动断开/忘记
    WAITING --> IDLE: disarm()
```

要点：

1. **只有一个重连意图**（`intent`）和一个目标身份（`target.bda/addr_type/transport`）。
   没有第二套“自动连接”实现。
2. `WAITING/SCANNING/CONNECTING` 的所有等待都有上限：
   - 首次恢复扫描延迟 1 s（给刚被按键唤醒的键盘留出广播时间）；
   - 扫描窗口 3 s；
   - 打开尝试 45 s 超时（Bluedroid 连接本身约 30 s 内会给出结果）；
   - 失败退避 2 s → 4 s → 8 s → 15 s（封顶），成功后清零；
   - 封顶后仍是每 15 s 一个 3 s 扫描窗口（约 20% 占空比，连接成功后为 0%）。
3. **绝不重启 MCU**。`bt_open_watchdog` 已删除；挂起的 open 由状态机 45 s 超时放弃，
   迟到的结果凭 `seq` 票据被忽略。避免“睡眠键盘 → 连接超时 → 重启 → 再超时”的循环。
4. **不在回调里阻塞**：`esp_hidh` 事件回调只置 `g_bt_close_pending` /
   `g_bt_open_result_pending` / `g_bt_kbd_release_pending` 等标志；扫描与 open 在独立
   FreeRTOS 任务执行；所有状态推进在主循环 `bt_link_poll()` 中完成。
5. **不允许并行扫描/连接**：`g_bt_scanning`、`g_bt_open_busy` 双重门禁；状态机在
   `SCANNING` 期间不会再产生扫描动作；`bt_open_async` 拒绝第二次打开。
6. **用户主动操作优先**：`kbd_disconnect` / `kbd_forget` / 串口 `bt disconnect` 会
   `wh_link_disarm()` 并把 `bt_auto=false` 写入 NVS；只有用户再次连接（App `kbd_connect`
   或串口 `bt open`）才恢复自动意图，重启后仍保持关闭。后台恢复扫描期间 App 点“扫描”
   不再返回 busy，而是排队到恢复窗口结束后执行 5 s 用户扫描（`g_bt_user_scan_queued`）。
   用户扫描或手动连接后的 30 s 内暂停后台扫描（`g_bt_user_quiet_until`），避免 App 在
   选择候选/点击连接时被恢复窗口抢占射频或收到 busy。

## 3. 身份与 bonding

- 连接成功时把 **bonded identity 地址**（若栈里有 bond）写入 NVS：
  `bt_bda`、`bt_at`（0 public / 1 random）、`bt_tr`、`bt_name`、`bt_auto`。
  `esp_ble_get_bond_device_list()` 只读取栈的 bond 表，不复制、不打印任何密钥。
- 恢复匹配只接受 **地址 + 传输方式** 完全一致的广播（含定向广播），绝不按名称或 RSSI
  自动连接陌生设备。
- RPA（可解析随机地址）键盘：bond 表里的 identity 地址用于匹配；`status` 的
  `ble identity: ... (RPA-resolution safe)` 只表示「目标地址命中 bond 表」。扫描结果里
  能否拿到解析后的 identity 取决于控制器/Bluedroid 的解析列表；本项目**只用 public
  地址的 B.O.W 做了实测，RPA 键盘未实测**。若解析后地址不一致，匹配失败，保留 App/串口
  的扫描、选择、连接入口，不做名称/RSSI 猜测。没有 bond 时只能精确匹配上次地址，
  `status` 会提示重新配对。
- 扫描结果表（32 项）在写满时仍会**强制保留**与目标身份匹配的那一条，避免拥挤频段把
  已配对键盘挤掉。
- **B.O.W 实测**：该键盘断电/重新配对时会更换 public 地址（`dd:77:54:xx:xx:01` →
  `dd:77:54:xx:xx:02`），此时身份匹配会拒绝自动连接，需要控制 App 重新扫描+连接一次；
  同一会话内休眠→唤醒（地址不变）才是后台自动恢复覆盖的场景。详细日志见
  [`verify-ble-reconnect.md`](verify-ble-reconnect.md) §8。

## 4. 卡键释放（BLE 与 Wi-Fi 链路解耦）

`ESP_HIDH_CLOSE_EVENT` 只置 `g_bt_kbd_release_pending`；主循环随后调用
`release_active_inputs()`，向**当前活动目标**发送全零键盘报告和全零鼠标报告（仅当上一次
报告非零时才发送），然后清零 `g_last_kbd/g_last_mouse`。重连后不会重放旧报告。

Wi-Fi → 目标的恢复仍由原有 `session_tick()` 负责（active host，2 s 重试）；BLE 断连不会
关闭 Wi-Fi 会话，Wi-Fi 断连也不会取消 BLE 自动恢复意图。

## 5. 日志（脱敏，不含密钥；字段示例）

```
[bt] auto-recovery armed after boot for dd:77:54:xx:xx:01 name="B.O.W" (no app needed)
[bt] recovery scan #1 (3 s window, backoff=0 ms, 3000 ms of scan radio so far)
[bt] recovery scan done: 17 device(s), identity match=no
[bt] recovery: no usable identity in this window; waiting (state=waiting, backoff=2000 ms)
[bt] recovery: matching identity found -> connect attempt 1
[bt] link identity stored: dd:77:54:xx:xx:01 type=0 transport=1 bond=yes auto=on
[bt] auto-recovery complete in 4200 ms (1 attempt(s), 1 scan window(s), reason was 0x13 remote user terminated)
[bt] keyboard disconnected (reason=0x13 remote user terminated)
[bt] link drop handled: reason=0x13 (remote user terminated) -> state=waiting, auto=on, next scan in 1000 ms
[bt] stuck-key release: all-zero keyboard report -> host[1] rc=0
[bt] stuck-key release: all-zero mouse report -> host[1] rc=0
[bt] recovery: named candidate "B.O.W" at dd:77:54:xx:xx:02 but the stored identity differs; manual re-pair required (no auto-connect)
```

`status` 增加：

```
[status] ble link: state=waiting auto=on target=dd:77:54:xx:xx:01 type=0 transport=1
         attempts=0 backoff=2000 ms next_scan=238 ms recovered=0 bonds=10
[status] ble identity: target is bonded -> identity dd:77:54:xx:xx:01 type=0 (RPA-resolution safe)
[status] ble recovery scan overhead: 1 window(s), 3000 ms radio while idle
[status] ble last drop: reason=0x13 (remote user terminated) at uptime=...; last recovery=... ms
```

控制端 `get_state` 的 `keyboard` 新增（App 忽略未知字段，四个既有 phase 不变）：

```json
{
  "auto_reconnect": true,
  "reconnect": {
    "state": "waiting", "target": "dd:77:54:xx:xx:01",
    "attempts": 0, "backoff_ms": 2000, "next_scan_in_ms": 238,
    "recovered": 0, "last_recovery_ms": 0, "last_drop_reason": 19
  }
}
```

## 6. 测试

### 6.0 控制链路稳定性修复（验收中发现）

首轮 5 分钟空闲监控发现 `wh_gatts_tx` 任务每约 63 s 触发
`Guru Meditation ... Stack protection fault`。原因不是 BLE 扫描，而是新增的
`reconnect.next_scan_in_ms` 每次都变化，使 `ctrl_check_state()` 的结构化快照每 100 ms
都“变化”，向手机连续推送约 1 KB 的 `state` 帧，最终把 3072 B 的 TX 任务栈打穿。

修复：

- `next_scan_in_ms` 只在真实快照（`real=true`）中出现，用于比较的结构化快照固定为 0；
- `wh_gatts_tx` 栈从 3072 B 提升到 5120 B（大帧 + Bluedroid notify 路径的余量）。

同一轮还验证了控制 App 的兼容性：App 在后台恢复扫描期间点“扫描”不再收到 busy 错误，
而是排队执行；`kbd_status` 的四个既有 phase 语义不变。

### 6.1 主机单元测试（`wh_link`）

```bash
cmake -S native -B native/build -DWIFI_HID_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build native/build -j
ctest --test-dir native/build --output-on-failure
```

覆盖：正常连接→休眠→唤醒→恢复；键盘关机（长时间无广播，退避封顶且不忙等）；短时离开
范围（匹配失败回到等待）；ESP 重启（`arm` 后立即恢复扫描）；地址身份变化（bond identity
替换）；手动断开/忘记（`disarm` 后永不扫描）；多轮快速断连（计数不溢出）；open 失败与
45 s 超时后的迟到结果（凭票据忽略）；扫描任务卡死（看门狗按 miss 推进）。

### 6.2 固件编译

```bash
cd esp && pio run -e esp32c3
```

### 6.3 串口验收记录

```bash
python tools/esp_reconnect_test.py --port COM3 --seconds 180 --log reconnect.log
```

汇总会打印：MCU 启动次数（>1 即视为重启循环）、恢复扫描次数与间隔、身份匹配次数、
断连原因、失败尝试、每次自动恢复的耗时。

## 7. 真机验收清单（ESP32-C3 + BLE 键盘）

前置：键盘已在 ESP 上完成一次配对（`bt scan` → `bt open <idx>`，或 App 连接），
`status` 显示 `auto=on` 且 `ble identity: ... bonded`。

| # | 场景 | 操作 | 期望 |
| --- | --- | --- | --- |
| 1 | 休眠 → 唤醒 | 静置键盘至休眠（或断开），按任意键 | 无需 App，串口出现 `identity match=yes` → `auto-recovery complete`；App 键盘页显示已连接 |
| 2 | 键盘关机再开 | 关闭电源 30 s 后开机 | 退避封顶仍每 15 s 扫描；开机后被捕获并恢复；不产生多次启动 |
| 3 | 短时离开范围 | 键盘拿到 >10 m 外再返回 | 期间只扫描不重启；返回后恢复 |
| 4 | ESP 重启 | `device_reboot` / 重新上电 | 启动横幅后直接 `auto-recovery armed` 并自动连接，无需 App |
| 5 | Wi-Fi 断开 | 关闭路由器或 `wifi_forget` | BLE 键盘保持连接/继续恢复；只有目标会话断开，Wi-Fi 恢复后自动重连 |
| 6 | 随机地址 | 若键盘使用 RPA：检查 `status` 的 bonded identity | 用 identity 地址匹配；无 bond 时明确提示需重新配对 |
| 7 | 手动断开 | App `kbd_disconnect` / 串口 `bt disconnect` | 立即断开且不再自动扫描；重启后仍 `auto=off` |
| 8 | 忘记键盘 | App `kbd_forget` / 串口 `bt forget` | 目标与自动意图清空，必须重新扫描配对 |
| 9 | 多轮快速断连 | 反复 10 次断开/唤醒 | 无卡键、无死锁、无非预期重启；`attempts/backoff` 正常 |
| 10 | 卡键 | 按住某键时让键盘断连 | 目标立即收到全零报告；重连后不重放旧按键 |

### 首次按键说明

BLE 键盘休眠时不再广播，ESP 无法捕获“唤醒它的那一次按键”。恢复成功后的第一次可传输
输入通常是**唤醒之后的下一键**。固件把首次恢复扫描延迟设为 1 s，尽量在键盘广播窗口内
完成连接，但无法保证把唤醒键本身送达目标。

### 实测记录

见 [`docs/verify-ble-reconnect.md`](verify-ble-reconnect.md)；本节只保留可复现的命令与判定标准。
