# BreezeKeys Control GATT 协议 v1（`wifihid-ctrl`）

> 适用：Android 控制终端 `com.codingme.wifihid.control` ↔ ESP32-C3 固件 GATTS 控制服务。
> 本协议为 **Phase 8** 定义；控制 App 已按本协议实现真实 BLE GATT Client 与协议级模拟器（`MockEspTransport`），
> ESP 侧 GATTS 服务已实现（`esp/src/ctrl/wh_gatts.c`），并新增固件 OTA 命令（`ota_check/ota_start/ota_cancel/ota_status`，见 [`docs/ota.md`](ota.md)）。

## 1. GATT 服务定义

| 项 | 值 | 说明 |
|---|---|---|
| 广播名称 | `wifihid-ctrl` 或 `wifihid-ctrl-XXXX` | App 以名称前缀 `wifihid-ctrl` **或** 广播中包含服务 UUID 任一条件匹配 |
| Service UUID | `77696669-6869-6400-6374-726c00000001` | ASCII `"wifihid\0ctrl\0\0\0\1"`，便于在 nRF Connect / btsnoop 中识别 |
| Write 特征 | `77696669-6869-6400-6374-726c00000002` | 属性：Write（推荐 Write with Response）；App → ESP 命令帧 |
| Notify 特征 | `77696669-6869-6400-6374-726c00000003` | 属性：Notify；ESP → App 结果与异步事件 |
| CCCD | `00002902-0000-1000-8000-00805f9b34fb` | 写入 `0x0001` 开启 Notify |

**并发角色**：ESP32-C3 同时作为 GATTC（连 BOW BLE HID 键盘/触控板）与 GATTS（广播 `wifihid-ctrl` 供 Android 控制 App 连接）。C3 控制器 `CONFIG_BT_CTRL_BLE_MAX_ACT=6`，同时维持 1 个控制 App + 1 个键盘绰绰有余。建议 `CONFIG_BT_GATTS_ENABLE=y` 并保留 `CONFIG_BT_GATTC_ENABLE=y`。

**广播建议**：`ADV_IND` 包含 Flags、完整/缩短名称（`wifihid-ctrl` 或 `wifihid-ctrl-<4hex>`）、128-bit Service UUID `…0001`（放扫描响应亦可，名称必须在广播包或被 App 读取）。名称带短 ID 便于多设备区分（与设备 MAC 末 4 位一致为佳）。

## 2. 连接与 MTU 分片

1. App 连接后 `discoverServices()` → 校验 Write / Notify 特征存在 → `setCharacteristicNotification(notify, true)` → 写 CCCD `0x0001` → `requestMtu(247)`。
2. 有效单帧负载 `chunkSize = max(20, min(MTU − 3, 512))` 字节（ATT 头 3 B：opcode + handle）。MTU 247 时每片 **244 B**；未协商成功时按 MTU 23（每片 20 B）工作。
3. **帧格式**：`<UTF-8 JSON>\n`（`0x0A` 结束）。JSON 字符串内不会出现裸 `0x0A`（换行会被转义），因此换行符永远是帧边界；`\r` 被忽略。
4. 长帧（如 `host_pair`、含 64 位 PSK）拆成多个 ATT 写/通知，接收方按字节流缓存直到遇到 `\n` 才解析。单帧上限 16 KB；超限时丢弃直到下一个 `\n` 并继续接收下一帧。
5. 写操作串行：App 一次只发一个 ATT 写，收到 `onCharacteristicWrite` 后再发下一片（`RealBleTransport` 已实现队列、重试与 900 ms 回调兜底）。ESP 侧 Notify 也应按帧顺序发送，避免交叉。

## 3. 命令帧（App → ESP，写特征）

```json
{"id": 12, "cmd": "wifi_connect", "args": {"ssid": "LabNet-2.4", "password": "test-pass-1234"}}
```

- `id`：App 生成的递增整数（连接内唯一），响应必须原样带回；一次连接内 App 最多同时挂起若干命令，12 s 无响应按超时处理。
- `cmd`：命令名；`args`：命令参数对象（无参数命令可省略 `args`）。
- 所有耗时命令（扫描/连接/切换）必须**异步**：先立刻回 `result ok`，随后通过 `Notify` 推送 `*_status` / `*_item` / `state` 事件，不能阻塞 GATT 回调或主循环。

| 命令 | args | 成功 result data | 后续事件 / 说明 |
|---|---|---|---|
| `get_state` | — | 完整状态快照（§5） | App 在 BLE 连接/重连后自动调用 |
| `wifi_scan` | — | — | `wifi_scan_started` → N×`wifi_scan_item` → `wifi_scan_done`（2.4G，按信号强→弱或由 App 排序） |
| `wifi_connect` | `ssid` (str), `password` (str, 开放网络为空串) | — | `wifi_status`：`connecting` → `obtaining_ip` → `connected`（含 `ip`/`rssi`）或 `failed`（`reason`/`message`）；成功后 `state` |
| `wifi_forget` | — | — | 清除 NVS Wi-Fi 凭据并断开当前网络主机；`state`（`wifi.provisioned=false`） |
| `kbd_scan` | — | — | `kbd_scan_started` → N×`kbd_scan_item` → `kbd_scan_done`（同时输出 HID 与非 HID 候选，供界面标注）；若后台恢复扫描正在进行则排队，窗口结束后立即执行，不返回 busy |
| `kbd_connect` | `address` (str, `"C5:6C:8A:1F:20:9A"`), `name` (可选) | — | `kbd_status`：`connecting` → `connected`（`name`/`address`/`rssi`/`battery`）或 `failed`（`reason`: `timeout` / `not_hid` / `error`）；`state` |
| `kbd_disconnect` | — | — | 断开并取消自动恢复意图（NVS `bt_auto=false`）+ `kbd_status {phase:"disconnected"}` + `state` |
| `kbd_forget` | — | — | 清 NVS 键盘记录与自动恢复意图 + `kbd_status {phase:"disconnected"}` + `state` |
| `host_scan` | — | — | `host_scan_started` → N×`host_scan_item`（UDP 37652 去重）→ `host_scan_done` |
| `host_pair` | `host`, `port`, `psk`(64 hex), `name`(可选), `bus`(`virtual`/`usb`), `enc`(bool) | `{index, name, host, port}` | 已存在同 host:port 则更新 PSK、清除 `auth_failed`；表满（8 台）返回 `table_full`；`state` |
| `host_connect` | `index` (0–7) | — | `host_status`：`connecting` → `connected`（`rtt_ms`）或 `auth_failed`；`state` |
| `host_disconnect` | `index` | — | `host_status {phase:"disconnected"}`（释放键鼠、保持配对）；`state` |
| `host_delete` | `index` | — | 删除主机与 PSK；`state` |
| `use` | `index` | — | 要求目标在线且已配对：先释放旧主机键鼠→瞬时切换；`host_status {index, phase:"switching", name}` → 约 300 ms 内 `host_status {index, phase:"switched", name, rtt_ms}` + `state`（所有主机 `active` 仅目标为 true）。目标离线返回 `error:"offline"`；认证失效返回 `error:"auth_failed"` |
| `device_reboot` | — | — | 释放会话并 `esp_restart()`；BLE 断开，重启后 App 自动重连并 `get_state`（NVS 保留） |
| `factory_reset` | — | — | 释放会话、清空 NVS（Wi-Fi / 主机表+PSK / 键盘记录）并重启；重连后 `get_state` 返回 S1 空状态 |
| `ota_check` | `url`（可选，缺省用设备 `ota url`） | `ota_status` 快照 | 异步拉取/验签 manifest，完成后 `ota_status`（`available=true/false`）；不写 flash |
| `ota_start` | `url`（可选） | `ota_status` 快照 | `CHECKING→DOWNLOADING→VERIFYING→READY→REBOOTING` 的 `ota_status`，含真实 `bytes/total/percent`；GATT 禁止降级 |
| `ota_cancel` | — | `result ok` | 仅 `CHECKING/DOWNLOADING` 可取消，之后 `FAILED,error="cancelled"`；其他阶段 `not_cancellable` |
| `ota_status` | — | `ota_status` 快照 | 断线重连后查询真实升级状态 |
| `text_input` | `text`(str, ASCII, ≤128 字节), `interval_ms`(int, 4..100，缺省 12) | `{accepted, interval_ms}` | 逐字符注入当前活动主机；进度用 `text_status`；协议见 [`control-text-input.md`](control-text-input.md) |
| `text_stop` | 无 | 无 | 取消当前/排队文字并向旧主机补发全零报告；`text_status aborted` |

> `autoConnect` 是 App 侧本地字段（用于「配对并连接」后自动发 `host_connect`），**不会**发送给 ESP。

## 4. 响应与事件帧（ESP → App，Notify）

### 4.1 响应（带 `id`）

```json
{"id": 12, "event": "result", "ok": true}
{"id": 12, "event": "result", "ok": true, "data": {"index": 1, "name": "PC-Target", "host": "192.168.2.204", "port": 37650}}
{"id": 14, "event": "result", "ok": false, "error": "wrong_password", "message": "密码错误，请检查后重试"}
```

`error` 建议取值：`bad_args`、`bad_psk`、`table_full`、`not_found`、`offline`、`auth_failed`、`wrong_password`、`ap_not_found`、`timeout`、`not_hid`、`unknown_cmd`、`error`。`message` 直接用于界面提示（中文）。

### 4.2 异步事件（无 `id`）

| event | data | 说明 |
|---|---|---|
| `state` | 完整状态快照（§5） | 任一状态变更后推送；App 以快照覆盖本地状态（保留进行中的行内操作） |
| `wifi_scan_started` | `{}` | 清除旧列表并显示扫描中 |
| `wifi_scan_item` | `{ssid, rssi, secured}` | 追加/按 SSID 去重 |
| `wifi_scan_done` | `{count?}` | 扫描结束 |
| `wifi_status` | `{phase:"connecting"\|"obtaining_ip"\|"connected"\|"failed"\|"unprovisioned", ssid?, ip?, rssi?, reason?, message?}` | 配网分步进度；`reason` ∈ `wrong_password` / `ap_not_found` / `timeout` |
| `kbd_scan_started` | `{}` | |
| `kbd_scan_item` | `{name, address, rssi, is_hid}` | 地址大写 `AA:BB:CC:DD:EE:FF` |
| `kbd_scan_done` | `{}` | |
| `kbd_status` | `{phase:"connecting"\|"connected"\|"failed"\|"disconnected", name?, address?, rssi?, battery?, reason?, message?}` | `reason` ∈ `timeout` / `not_hid` / `error` |
| `text_status` | `{phase:"typing"\|"done"\|"aborted"\|"error", sent, total, remaining, reason?}` | 远程文字输入进度（每块一次，不逐字符）；`reason` 为 `user`/`host`/`link`/`no_host`/`send_failed` |
| `host_scan_started` | `{}` | |
| `host_scan_item` | `{name, host, port, bus, enc}` | UDP 37652 发现结果（与现有 `WHID-DISC/1` 字段对应） |
| `host_scan_done` | `{}` | |
| `host_status` | `{index, phase:"connecting"\|"connected"\|"auth_failed"\|"offline"\|"disconnected"\|"switching"\|"switched"\|"error", name?, rtt_ms?, message?}` | `switched` 表示切换完成；`auth_failed` 表示 PSK 已轮换需重新配对 |

### 4.3 状态快照（`get_state` result data / `state` event data）

```json
{
  "device": {
    "name": "wifihid-ctrl", "fw": "0.10.0-ctrl", "fw_build": "0.10.0",
    "hw": "esp32-c3-devkitm-1", "chip": "esp32c3", "partition": "ota_0",
    "slot_size": 1835008, "mac": "02:00:00:00:00:00",
    "ip": "192.168.2.244", "free_flash": 292912, "free_heap": 148512, "uptime": 3725,
    "ota": {"state": "IDLE", "current": "0.10.0", "version": null, "previous": null,
            "channel": null, "notes": null, "error": null, "message": null,
            "bytes": 0, "total": 0, "percent": 0, "attempt": 0, "available": false,
            "rollback": false, "pending_verify": false, "capable": true,
            "busy": false, "partition": "ota_0", "slot_size": 1835008}
  },
  "wifi": {"provisioned": true, "connected": true, "ssid": "LabNet-2.4", "ip": "192.168.2.244", "rssi": -55, "phase": "connected"},
  "keyboard": {"connected": true, "name": "B.O.W", "address": "C5:6C:8A:1F:20:9A", "rssi": -45, "battery": 86, "phase": "connected",
               "auto_reconnect": true,
               "reconnect": {"state": "connected", "target": "C5:6C:8A:1F:20:9A", "attempts": 0, "backoff_ms": 0,
                             "next_scan_in_ms": 0, "recovered": 2, "last_recovery_ms": 4200, "last_drop_reason": 19}},
  "active_host": 0,
  "hosts": [
    {"index": 0, "name": "BKL-AL20", "host": "192.168.2.125", "port": 37650, "bus": "virtual", "enc": true,
     "paired": true, "connected": true, "active": true, "rtt_ms": 27, "auth_failed": false},
    {"index": 1, "name": "PC-Target", "host": "192.168.2.204", "port": 37650, "bus": "virtual", "enc": true,
     "paired": true, "connected": true, "active": false, "rtt_ms": 30, "auth_failed": false}
  ]
}
```

字段约定：
- `device.ota` / `ota_status` 事件：`state` 为
  `IDLE/CHECKING/DOWNLOADING/VERIFYING/READY/REBOOTING/SELF_TEST/SUCCESS/FAILED/ROLLED_BACK`；
  `bytes`/`total`/`percent` 是设备真实下载进度；`available` 表示上次检查发现新版本；
  `rollback` 表示最近一次升级已回滚；`capable=false` 表示旧单分区设备需要 USB 迁移。
  完整状态机、manifest 与安全规则见 [`docs/ota.md`](ota.md)。
- `wifi.phase`：`unprovisioned` / `connecting` / `obtaining_ip` / `connected` / `failed`；`wifi.provisioned` 表示 NVS 中已有有效凭据（S2/S3 判定依据）。
- `keyboard.phase`：`disconnected` / `connecting` / `connected` / `failed`。
- `keyboard.auto_reconnect` 与 `keyboard.reconnect`：固件后台自动恢复状态，App 可忽略；
  `state` 为 `idle` / `waiting` / `scanning` / `connecting` / `connected`，`last_drop_reason`
  为 HCI/ATT 断连原因码（`0x13` 键盘主动休眠断开、`0x08` supervision timeout 等）。
  `kbd_status` 额外可能出现 `phase:"reconnecting"`（后台扫描中），旧版 App 会忽略该未知
  phase，四个既有 phase 语义不变。
- `hosts[]`：仅已配对主机（槽位 `index` 0–7，删除后槽位可复用）；`active` 仅在 `connected` 且当前接收输入时为 true；`enc=false` 表示明文会话；`rtt_ms` 来自最近 PING/PONG，离线可为 `null`。
- 未配对的发现结果不进 `hosts`，只在 `host_scan_item` 中推送；App 本地与已配对主机合并去重展示。


### 4.4 文字输入能力（新增，向后兼容）

`get_state`/`state` 根对象新增 `text_input`：

```json
{"text_input":{"supported":true,"max_chars":128,"default_interval_ms":12,"min_interval_ms":4,"max_interval_ms":100,"max_queue":2}}
```

旧固件没有该字段，App 视为不支持并隐藏入口；旧 App 忽略该字段。命令/事件细节见 [`control-text-input.md`](control-text-input.md)。

## 5. 时序示例

**首次配网（Flow A）**

```text
App                                         ESP32-C3
 |-- write {"id":2,"cmd":"wifi_scan"} ------->|
 |<-- notify result ok -----------------------|
 |<-- wifi_scan_started ----------------------|
 |<-- wifi_scan_item x N / wifi_scan_done ----|
 |-- write wifi_connect {ssid,password} ----->|
 |<-- result ok ------------------------------|
 |<-- wifi_status connecting -----------------|
 |<-- wifi_status obtaining_ip ---------------|
 |<-- wifi_status connected {ip,rssi} --------|
 |<-- state {snapshot S2} --------------------|
```

**快速切换（Flow D）**

```text
 |-- write {"id":23,"cmd":"use","args":{"index":1}} -->|
 |<-- result ok ---------------------------------------|
 |<-- host_status {index:1, phase:"switching"} --------|
 |<-- host_status {index:1, phase:"switched", rtt_ms} -|
 |<-- state {hosts[0].active=false, hosts[1].active=true} ->|
```

## 6. 安全与日志

- **第一版使用 Just Works 配对**（无 MITM 防护），仅建议在可信环境使用；后续升级为 LE Secure Connections + Bonding（控制服务加授权/加密要求，写入需加密链路）。
- App 侧 GATT 日志对 `password` 与 `psk` 做了脱敏（显示 `••••••`）；ESP 串口日志同样不应打印 Wi-Fi 密码或 PSK 明文。
- 主机 PSK 仍为协议层 32 字节 HMAC-SHA256 密钥（64 hex），与现有 `protocol-v1.md` 一致；`host_pair` 不改变主机侧协议。

## 7. ESP32-C3 固件实现（已完成，2026-12-23 真实 BLE 联调通过）

固件侧已按本规范实现 `wifihid-ctrl` GATTS 控制服务，与 BLE HID Host（GATTC）并发运行；`sdkconfig.defaults` 设置 `CONFIG_BT_GATTS_ENABLE=y`（保留 `CONFIG_BT_GATTC_ENABLE=y`、`CONFIG_BT_CTRL_BLE_MAX_ACT=6`、BTC 8192 / BTU 6144），重新生成的 `sdkconfig.esp32c3` 中 GATTS/GATTC 均已启用。固件体积：`firmware.bin` **1,328,992 B**，PlatformIO 统计 RAM **17.8%**（58,336 / 327,680 B）、Flash **65.4%**（1,328,590 / 2,031,616 B）。

**代码位置**

| 文件 | 职责 |
|---|---|
| `esp/src/ctrl/wh_gatts.c` / `.h` | Bluedroid GATTS 传输层：注册 Service/Write/Notify/CCCD、广播 `wifihid-ctrl-<MAC 末 4 位>`（广播包 = Flags + 完整名称，扫描响应 = 128-bit Service UUID）、CCCD 写处理、连接/断开/MTU/写事件、2 KB RX StreamBuffer、TX 任务（堆分配帧队列 depth 24，按 `MTU − 3` 分片 Notify，`ESP_GATTS_CONF_EVT` 限速 150 ms）。`wh_gatts.h` 提供 `init / connected / mtu / send_frame / read_byte`。 |
| `esp/src/wh_esp_main.c`（`BLE GATT control terminal` 段） | 控制协议层：`ctrl_task`（RX 按 `\n` 拆帧、cJSON 解析、`wifi_scan` / `host_scan` 阻塞扫描在控制任务执行）、`s_ctrl_cmd_q` 投递到主循环 `ctrl_poll()` 执行（主循环独占 `g_hosts` / `g_conns` / BT / Wi-Fi 状态）、`ctrl_tick()` 每 100 ms 检测 Wi-Fi/键盘状态并对比快照差异推送 `state`。串口控制台新增 `ctrl` 状态命令。 |
| `esp/src/CMakeLists.txt` | 加入 `ctrl/wh_gatts.c` 与 `ctrl` 头文件目录（cJSON 由 IDF 自动链接）。 |

**关键实现细节（真实联调得出）**

1. **GATTS 回调也会收到 GATTC 发起的链路**：ESP 作为 GATTC 主设备连接 BLE 键盘时，Bluedroid 会以 `link_role = 0`（master）触发 `ESP_GATTS_CONNECT_EVT`（例如 `conn_id=1`、键盘 BDA）。固件只接受 `link_role = 1`（slave，手机连入本 GATTS）且当前未占用控制链路时的连接；断开事件仅匹配 `s_conn_id`，避免键盘连接覆盖控制终端的 `conn_id`。
2. **Bluedroid `esp_ble_gatts_send_indicate` 的瞬时拥塞（ESP_FAIL）**：`L2CA_CheckIsCongest` 在 GATT 操作后可能短时间内返回 congested。TX 任务对每片 Notify 最多重试 2 s（10 ms 间隔），仍失败才丢弃整帧并打印 `sendable=`；不以 `ESP_GATTS_CONGEST_EVT` 作为唯一门控（该标志只在有数据排队时被重新评估）。TX 队列满时 `wh_gatts_send_frame` 最多等待 1.5 s，避免 `kbd_scan_done` 等关键事件被丢弃。
3. **快照差异推送去抖**：`ctrl_check_state()` 每 100 ms 构造“结构化快照”（不含 `uptime`、`free_heap` 与逐主机 `rtt_ms`）与上次发送内容比较；仅结构变化时推送完整 `state`。RTT 抖动不触发状态风暴，只有距上次状态 ≥ 4 s 且某在线主机 RTT 变化 ≥ 10 ms 时才补发一次快照。真实主机 RTT 由此稳定刷新且扫描/连接事件不会被 800 B 快照淹没。
4. **Wi-Fi 状态机**：`WIFI_EVENT_STA_CONNECTED` 置 `WIFI_ASSOC_BIT` → `wifi_status obtaining_ip`；`GOT_IP` → `connected`；`STA_DISCONNECTED` 记录 reason：`201/210/211/212` → `ap_not_found`，`15/202/204/14` → `wrong_password`，12 s 未获取 IP → `timeout`；`wifi_connect` 先保存 NVS 再 `wifi_apply`；`wifi_forget` 擦除 NVS 凭据、断开 STA 并释放全部主机会话。`provisioned` 取自 NVS 凭据。
5. **BLE 键盘分类**：IDF 5.4 的 `esp_hid_usage_from_appearance()` 恒返回 `GENERIC`，固件改用 BLE `appearance` 的 HID 类别（`0x03C0–0x03CF`，键盘 `0x03C1`、鼠标 `0x03C2` …）或 usage 为键盘/鼠标判定 `is_hid`；`bt_scan_slot_t` 增加 `rssi` / `is_hid`。`kbd_scan` 复用现有 `bt_start_scan`（独立任务 + 有界扫描），主循环在扫描结束后批量推送 `kbd_scan_item` 与 `kbd_scan_done`。`kbd_connect` 先用 bond 表解析 identity，再 `bt_connect_target`（`wh_link_arm` + `wh_link_begin_connect` + `bt_open_async`）；非 HID 候选回 `kbd_status failed (not_hid)`；10 s 未连上回 `kbd_status failed (timeout)`。原 15 s `bt_open` 重启看门狗已移除：挂起的 open 由 `wh_link` 的 45 s 超时放弃，迟到结果凭票据忽略；键盘休眠/断连后的后台恢复完全由 `wh_link` 状态机驱动（见 `docs/esp-ble-reconnect.md`）。
6. **主机操作**：`host_pair` 用 `wh_hosts_upsert` + `wh_hosts_pair`（按 host:port 更新已有槽位、保留其它主机），`host_connect` 复用 `session_connect_host` 并通过新增的 `g_last_host_connect_err` 区分 `authentication failed` → `host_status auth_failed` 与其它错误 → `host_status error`；`use` 仅在目标已连接时成功（否则 `offline` / `auth_failed`），先 `release_active_inputs()` 再 `wh_hosts_use` + `save_hosts`；`host_delete` 调 `wh_hosts_remove`；`device_reboot` / `factory_reset` 先回 `result ok` 并等待约 200 ms 让 Notify 发出，再 `esp_restart()` / `nvs_flash_erase()` + 重启。
7. **并发**：GATTS 回调（BTC 任务）只做拷贝/入队/响应；`ctrl_task`（栈 6144）只处理帧解析与 Wi-Fi/BLE 扫描（不触碰 `g_hosts`/`g_conns`）；`host_scan` 结果经 `s_ctrl_disc_q` 交给主循环 `wh_hosts_upsert` + 发事件；TX 任务栈 3072；发送的帧以堆分配 `gatts_tx_msg_t` 经队列传递（每帧 ≤ 2048 B）。

> 完整真实 BLE 联调记录见 [`verify-phase8.md`](verify-phase8.md) §9。

## 8. App 侧实现对照

| 协议内容 | Android 实现 |
|---|---|
| UUID / MTU / 分片 | `android/control/.../ble/BleGattProtocol.kt`（`ControlGatt` / `FrameCodec` / `FrameAssembler`） |
| 命令编码 / 通知解析 / 快照解析 | `CommandCodec` / `IncomingParser` / `StateCodec`（同文件） |
| 真实 BLE GATT 传输 | `ble/RealBleTransport.kt`：扫描过滤、连接、服务发现、CCCD、MTU、分片写队列、通知重组、0.5–5 s 退避自动重连 |
| 协议级模拟器 | `ble/MockEspTransport.kt`：与真机完全相同的 JSON 帧；内置故障注入（密码错误 / AP 不存在 / 超时 / 扫描为空 / 超时 / 非 HID / 发现为空 / PSK 轮换 / 模拟断线 4 s） |
| 状态机与业务动作 | `vm/ControlViewModel.kt`（`sendCommand` 12 s 超时、日志脱敏、配对结果/离线提示/恢复出厂事件） |
