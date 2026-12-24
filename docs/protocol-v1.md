# Wire Protocol v1 规范（TCP，Little-Endian）

本文件描述 `uhid_daemon` / Phase 3+ 的 `libuhidbridge.so` 与 Host Sender 之间使用的二进制协议。实现分布在：

- 服务端（权威实现）：`native/src/protocol.c`、`native/src/server.c`、`native/src/crypto.c`
- 独立探针（第二实现，用于交叉校验）：`tools/proto_probe.py`
- 发送端（Phase 4）：`sender/src/protocol.rs`（与本文逐字节一致）

## 1. 帧格式

```text
Offset  Size  Field
0       2     Magic     0x57 0x4B  ("WK")
2       1     Version   0x01
3       1     Type      见下表
4       2     Length    uint16 LE，Payload 字节数（必须等于该 Type 的固定长度）
6       N     Payload
```

- 所有消息长度固定；`Length` 与 `Type` 不匹配、未知 `Type`、错误的 Magic/Version 一律视为协议违规并立即断开（不尝试重同步）。
- 多字节整数均为小端序。
- 单条消息最大 38 字节（`AUTH_CHALLENGE`）。

## 2. 消息表

| Type | 名称 | 方向 | Payload 长度 | 说明 |
|---|---|---|---|---|
| `0x01` | `AUTH_CHALLENGE` | S→C | 32 | 32 字节 CSPRNG Nonce（`getrandom`，失败则拒接该连接） |
| `0x02` | `AUTH_RESPONSE` | C→S | 32 | `HMAC-SHA256(PSK, Nonce)` |
| `0x03` | `AUTH_RESULT` | S→C | 1 | `0x00`=OK，`0x01`=FAIL（随后服务端关闭连接） |
| `0x04` | `DEV_CONFIG` | C→S | 1 | Bit0=启用键盘，Bit1=启用鼠标；保留位必须为 0，否则断开 |
| `0x10` | `KBD_REPORT` | C→S | 8 | `[modifier_mask(1B), reserved(0x00), key1..key6(6B)]` |
| `0x11` | `KBD_LED` | S→C | 1 | 键盘 LED 掩码：Bit0 Num，Bit1 Caps，Bit2 Scroll，Bit3 Compose，Bit4 Kana；高 3 位恒 0 |
| `0x20` | `MOUSE_REPORT` | C→S | 7 | `buttons(1B), dx(int16 LE), dy(int16 LE), wheel(int8), hwheel(int8)` |
| `0xFE` | `PING` | C→S | 8 | uint64 LE 发送端毫秒时间戳，建议每 2 秒发出 |
| `0xFF` | `PONG` | S→C | 8 | 原样回显 `PING` 的 8 字节 |

### 2.1 鼠标报告（7 字节，packed）

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | `buttons` | uint8 | Bit0 左键，Bit1 右键，Bit2 中键，Bit3 后退，Bit4 前进；高 3 位建议置 0（描述符中为常量填充） |
| 1..2 | `dx` | int16 LE | -32767..32767（发送端钳位） |
| 3..4 | `dy` | int16 LE | -32767..32767（正值向下） |
| 5 | `wheel` | int8 | -127..127，垂直滚轮（Usage `0x38`） |
| 6 | `hwheel` | int8 | -127..127，横向滚动（Consumer Page `0x0C` Usage `0x0238` AC Pan） |

> **BLE 触控板/鼠标原始报告映射**：BOW 折叠键盘触控板以 `report_id=3, len=7` 发送 `[buttons, dx i16 LE, dy i16 LE, wheel i8, hwheel i8]`，布局与本协议 `MOUSE_REPORT` 一致，控制器（`wh_mouse_from_hid_input()`）直接透传；3/4/5 字节的 boot mouse 报告（`[buttons, x i8, y i8(, wheel(, pan))]`）会被归一化为上述 7 字节格式。

### 2.2 键盘报告（8 字节，boot 6KRO）

| 偏移 | 字段 | 说明 |
|---|---|---|
| 0 | `modifier_mask` | Bit0 LCtrl，Bit1 LShift，Bit2 LAlt，Bit3 LGUI，Bit4 RCtrl，Bit5 RShift，Bit6 RAlt，Bit7 RGUI |
| 1 | `reserved` | 固定 `0x00` |
| 2..7 | `key1..key6` | Usage Page `0x07`，范围 `0x00..0x65`，全状态报告（不是增量） |

## 2.3 可选加密传输（Phase 6，向后兼容 v1 明文）

v1 明文会话保持不变；客户端可以在 `AUTH_RESULT(0x00)` 之后选择协商加密记录层：

```text
C -> S  CRYPTO_REQUEST (0x05)  payload: [mode=0x01]         (ChaCha20-Poly1305)
S -> C  CRYPTO_ACCEPT  (0x06)  payload: [mode=0x01]         (最后一个明文帧)
之后双向全部使用加密记录（Type 0x7F, Version 0x81）：

Magic(0x57 0x4B) | Version(0x81) | Type(0x7F) | Length(u16 LE) |
Seq(u64 LE) | Ciphertext | Tag(16)
```

- `Length = 8 (Seq) + ciphertext_len + 16 (Tag)`；整条记录长度 = 6 + Length。`ciphertext_len` = 内层 v1 帧长度（6..38 字节）。
- **AAD** = 记录的前 14 字节（Magic..Seq 含）。
- **Nonce** = `0x00000000 || Seq(u64 LE)`（12 字节 IETF ChaCha20-Poly1305，计数器从 1 开始加密数据）。
- **明文** = 恰好一条完整 v1 帧（`PONG`、`KBD_LED`、`KBD_REPORT`、`MOUSE_REPORT`、`PING`、`DEV_CONFIG` 等），在记录层内原样复用 v1 帧格式。
- **会话密钥**（每个连接独立，PSK 不直接加密数据）：
  ```text
  PRK  = HMAC-SHA256(key = PSK, "wifihid/v1/session-key" || auth_nonce_32B)
  Kc2s = HMAC-SHA256(key = PRK, "c2s" || 0x01)     # 客户端 -> 服务端
  Ks2c = HMAC-SHA256(key = PRK, "s2c" || 0x01)     # 服务端 -> 客户端
  ```
  `auth_nonce` 为本连接的 `AUTH_CHALLENGE` 32 字节随机数；鉴权成功后服务端立即派生并清零 nonce，会话槽位释放时清零密钥。
- **序号**：每个方向各自从 0 开始、每条记录严格 +1（TCP 有序）。重放/乱序/缺号即协议违规。
- **拒绝规则**：加密会话中收到校验失败（Tag 错误/AAD 被改/方向密钥错误）的记录、序号不匹配的记录、任何明文 v1 帧（包括 0x81 版本以外的字节），或重复 `CRYPTO_REQUEST`、未知 mode，均视为协议违规：`protocol_errors++`，会话被关闭并执行“全零报告 → `UHID_DESTROY` → `close(fd)`”释放所有虚拟设备。客户端必须等待 `CRYPTO_ACCEPT` 之后才能发送第一条加密记录（不得与 `CRYPTO_REQUEST` 流水线发送）。
- **向后兼容**：不发送 `CRYPTO_REQUEST` 的客户端（旧版 Sender、`proto_probe.py`）继续使用 v1 明文；`CRYPTO_REQUEST/ACCEPT` 之外的明文帧格式、超时、接管、心跳规则完全不变。`PING`/`PONG` 在加密会话中同样走加密记录（回显时间戳不变）。
- **URI 协商**：App 二维码 URI 追加 `&enc=1` 表示请求加密；Sender 也可用全局 `--encrypt` 强制开启。加密模式下所有命令（`ping/type/mouse/test/hold/capture`）透明工作。

## 2.4 LAN 发现（Phase 7，UDP 明文广播，不含密钥）

硬件控制器（ESP32-C3：BLE 键盘 → Wi-Fi HID 桥）需要知道局域网内哪些设备已启动桥接服务。服务端在 TCP 监听之外可选地绑定 **UDP 37652**（绑定失败只记警告，不影响桥接；同一台机器同时运行多个服务端时只有第一个响应发现）：

```text
控制器 -> 255.255.255.255:37652 或子网广播 / 指定 IP
    "WHID-DISC/1\n"
服务端 -> 请求的源 UDP 端口
    "WHID-DISC/1 name=<name> port=<tcp_port> bus=<virtual|usb> proto=1 enc=1\n"
```

- `name`：设备显示名，仅保留 `[A-Za-z0-9._-]`，空格转 `-`（App 传 `Build.MODEL`，如 `BKL-AL20`；`uhid_daemon --name` 可指定；默认主机名）。
- `port`：当前 TCP 监听端口（App 默认 `37650`，可能被改）。
- `bus`：`virtual`（BUS_VIRTUAL 0x06）或 `usb`（BUS_USB 0x03）。
- `proto=1`：Wire Protocol v1；`enc=1`：服务端支持 `CRYPTO_REQUEST/ACCEPT`（Phase 6），控制器可协商 ChaCha20-Poly1305 记录层。
- **安全**：发现请求/应答无鉴权、**绝不包含 PSK 或任何密钥材料**；回复只暴露设备名、端口、总线类型与加密能力。真正的输入会话仍必须通过 HMAC-SHA256 挑战-应答；新控制器首次使用需由用户把二维码 URI 里的 64 位 hex PSK 通过串口 `pair <idx> <psk>` 写入。
- 实现：`native/src/server.c` 的 `discovery_open()` / `discovery_handle()`（与 TCP 共用 `poll` 事件循环，非阻塞 `SOCK_DGRAM`）；控制器侧 `esp/src/core/wh_disc.c` 解析并维护最多 8 个目标（按 `ip+port` 去重，保留已配对 PSK）。Android App 在 `KeepAliveService` 持有 `MulticastLock` 以在息屏/后台时仍能接收发现广播。

## 3. 会话状态机（服务端）

```text
            accept()                AUTH_RESPONSE 校验通过
  [FREE] ───────────▶ [AUTH_WAIT] ─────────────────────────▶ [ACTIVE]
                         │  ▲ 3s 超时 / 非 AUTH_RESPONSE 帧      │
                         │  └──────────────▶ 关闭 ◀────────────┤
                         │                                     │ 对端 EOF / recv 错误
                         │ AUTH_RESPONSE 错误                   │ 心跳超时 (>5s 无 PING)
                         ▼                                     │ 协议违规 / 保留位
                 AUTH_RESULT(FAIL) → 关闭                      │ DEV_CONFIG 应用失败
                                                               │ 加密记录校验/序号失败
                                                               │ 设备写失败 / 服务停止
                                                               ▼
                                                    释放设备 → 关闭套接字
```

可选状态迁移：`ACTIVE (明文)` --`CRYPTO_REQUEST(1)`--> 发送 `CRYPTO_ACCEPT(1)`（明文）--> `ACTIVE (加密记录层)`；此后明文帧或任何记录校验失败直接进入“释放设备 → 关闭套接字”。

规则：

1. **连接建立**：`accept4(SOCK_NONBLOCK|SOCK_CLOEXEC)`，立即 `setsockopt(TCP_NODELAY=1)`。监听套接字同样设置 `TCP_NODELAY`。最多 8 个并发连接，超出直接拒绝。
2. **鉴权窗口（`AUTH_WAIT`，3 秒）**：
   - 连接后服务端立即发送 `AUTH_CHALLENGE(32B nonce)`；
   - 此阶段只接受 `AUTH_RESPONSE`；收到任何其它消息（包括 `KBD_REPORT`、`DEV_CONFIG`、`PING`）立即断开且不回包；
   - 3 秒内未完成鉴权则断开（`auth_timeouts++`）；
   - `AUTH_RESPONSE` 与期望值做**常量时间比较**；不匹配时回 `AUTH_RESULT(0x01)` 后关闭（`auth_fail++`）；
   - 匹配时回 `AUTH_RESULT(0x00)`（`auth_ok++`），进入 `ACTIVE`。
3. **接管策略（自 Phase 2 起已实现）**：新连接**鉴权通过时**，若已有活动会话，则先对旧会话执行完整释放流程（全零 → `UHID_DESTROY` → `close`）并关闭旧套接字（`takeovers++`），然后新会话成为唯一活动会话，配置从 `0` 开始（不继承旧会话的 `DEV_CONFIG`）。
4. **活动会话（`ACTIVE`）**：
   - `DEV_CONFIG`：可重复发送。按位差量开关设备：不再需要的设备先发全零报告并销毁；新需要的设备重新 `open("/dev/uhid")` + `UHID_CREATE2`。任何一步失败都会释放全部设备并断开。
   - `KBD_REPORT`：仅当键盘设备已启用时写入 `/dev/uhid`；否则丢弃并计入 `dropped_reports`（**不会**因收到键盘报告而自动创建键盘）。
   - `MOUSE_REPORT`：同上，仅当鼠标设备已启用时写入。
   - `PING`：立即（同一次可读事件内，不等待下一轮）回 `PONG` 原样 8 字节，并把会话心跳截止时间重置为 `now + 5s`。
   - 其它任何类型（`AUTH_*`、`KBD_LED`、`PONG` 等）视为协议违规并断开。
   - 单条流中可一次收到多帧（流水线），解析器逐帧处理；一帧可跨任意多个 TCP 分段。
5. **心跳超时**：`ACTIVE` 会话超过 **5 秒**未收到 `PING` → 断开并释放设备（`heartbeat_timeouts++`）。
6. **协议违规**：非法 Magic/Version/Type、`Length` 与类型不符、保留位非 0 → 立即断开并释放设备（`protocol_errors++`）。
7. **服务端 `KBD_LED` 转发**：键盘 reader 线程收到内核 `UHID_OUTPUT` 后，把 LED 掩码（`data[0] & 0x1F`）交给事件循环；若存在活动会话且键盘已启用，发送 `KBD_LED` 帧。该通知不影响心跳截止时间（只有 `PING` 会续期）。

## 4. 统一释放顺序（防卡键铁律）

任何会结束会话或关闭设备的事件（EOF、套接字错误、协议违规、心跳超时、接管、`DEV_CONFIG` 关闭、设备写失败、服务停止）都走同一个函数：

```text
1. 对每个即将关闭的设备写全零输入报告
     键盘 UHID_INPUT2: 8 字节全 0
     鼠标 UHID_INPUT2: 7 字节全 0
2. 事件循环等待 15ms（同时内核 reader 线程继续消费 uhid 事件队列）
3. 逐设备：UHID_DESTROY → 唤醒 reader 线程 poll 并 join → close(fd)
4. 关闭客户端套接字，清空该连接槽位与状态
```

实现位置：`native/src/server.c` 的 `disable_devices()` / `drop_active()`，设备层 `native/src/uhid_device.c` 的 `uhid_device_send_neutral()` / `uhid_device_close()`。

## 5. 超时与限制汇总

| 项 | 值 | 说明 |
|---|---|---|
| 鉴权超时 | 3000 ms | 从发送 `AUTH_CHALLENGE` 到收到有效 `AUTH_RESPONSE` |
| 心跳超时 | 5000 ms | 活动会话无 `PING`；发送端应每 2 秒 `PING` 一次 |
| 发送失败后的关闭刷写超时 | 300 ms | 仅 `AUTH_RESULT(FAIL)` 后等待对端退出再关闭 |
| 释放结算间隔 | 15 ms | 全零报告与 `UHID_DESTROY` 之间 |
| 最大并发连接 | 8 | 超出直接 `close` |
| 单连接待发缓冲 | 4096 B | 对端长期不读导致溢出时断开 |
| 事件循环 poll 上限 | 100 ms | 用于检查截止时间 |
| 最大帧长 | 38 B（6+32） | 未知/超长一律拒绝 |

## 6. 安全模型

- **鉴权**：`HMAC-SHA256(PSK, Nonce)`，PSK 为 32 字节随机密钥，Nonce 每连接 32 字节由 `getrandom()` 生成；Nonce 一次性使用，鉴权后立即清零。
- **实现**：SHA-256 / HMAC-SHA256 为自包含 C11 实现，已用 RFC 4231 Test Case 1/2/3/6/7 验证；比较为常量时间。
- **可选加密（Phase 6）**：默认 v1 明文会话不加密；开启后（URI `enc=1` 或发送端 `--encrypt`）在鉴权成功后切换到 **ChaCha20-Poly1305** 记录层，密钥由 PSK 与每连接 `AUTH_CHALLENGE` 随机数经 HMAC-SHA256 派生（`c2s`/`s2c` 分离），AAD 覆盖记录头（含 64 位序号），严格递增序号防重放/乱序。加密模式下窃听者只能看到长度与方向；重放、篡改、方向密钥错误、明文注入均被拒绝并触发全零释放。
- **不提供**：客户端身份区分（持有同一 PSK 的任意客户端可连接并接管）、前向保密（PSK 泄露即可解密历史抓包，因为密钥由 PSK+公开 nonce 派生）、明文模式下的内容机密性。
- **威胁边界**：明文模式仅适用于可信局域网；公共 Wi-Fi / 不可信网络请开启会话加密（`enc=1`）。
- **不泄露**：PSK 不出现在命令行参数（守护进程只接受 `--psk-file`）、不出现在日志；`uhid_daemon` 结束与 `uhid_server_destroy` 时清零 PSK 副本；每连接密钥在会话槽位释放时清零；发送端在方言/任务结束时清零本地 PSK 与密钥。
- **发现泄漏面（Phase 7）**：UDP 37652 应答仅含显示名、TCP 端口、总线与加密能力，不含 PSK；局域网内任意主机可探测到桥接服务存在。

## 7. 带外控制（不属于 v1 帧）

PC 目标端 -> ESP 的「切换到上一台/下一台」意图走独立的 UDP 37653，载荷为 44 字节
HMAC-SHA256 签名的 WS 数据报，定义见 [	arget-to-esp.md](target-to-esp.md)。
该通道不新增任何 v1 消息类型，因此旧手机桥接 App、旧 ESP 固件和旧 Rust sender
都不会因为未知帧而断开。ESP 只接受来自当前活动、已配对主机 IP 的合法意图。
