# BreezeKeys 控制端文字输入协议（`text_input`，v1）

> 状态：协议定义完成并已实现固件可移植核心、ESP 控制命令、控制端 UI 管道和主机测试；
> 真机联调受 USB 串口/目标主机状态影响，见 §8。
>
> 适用：Android 控制终端 `com.codingme.wifihid.control` → ESP32-C3 的 `wifihid-ctrl`
> GATT 控制服务。目的：让 App 通过 BLE 把字符输入到板子，由 ESP 以 HID 键盘报告
> 注入当前活动主机，不需要手机本身具备 HID/输入法权限。

## 1. 目标与非目标

**目标**

- App 提供一个文本输入框；输入的字符经 BLE GATT 发给 ESP，ESP 按 HID boot 键盘
  协议逐字符注入**当前活动、已连接**的主机。
- 输入管道有明确的分片、限长、节流、完成/中止事件；断链、切换主机、OTA、控制链路
  断开时立即中止并释放按键。
- 向后兼容：不改 Wire Protocol v1，不改现有 GATT 命令/事件；旧固件返回
  `unknown_cmd`，旧 App 忽略新增能力字段。

**非目标**

- 不支持 Unicode/中文/emoji/输入法候选：HID 键盘只发键码，中文需要主机侧 IME，
  无法由 ESP 可靠完成。非 ASCII 字符整段拒绝，不做部分注入。
- 不支持 Ctrl/Alt/GUI 组合键、鼠标、媒体键；这些留给后续独立命令。
- 不把 App 变成系统级键盘，也不绕过 Android 的 HID 限制。

## 2. 传输与帧

沿用 [`control-gatt.md`](control-gatt.md) 的既有约定：

- 命令是 `<UTF-8 JSON>\n` 帧，App → ESP 写特征 `...0002`；响应/事件经 Notify `...0003`。
- 一条命令一个 JSON 帧；`text` 字符串内的换行必须 JSON 转义（`\n`），不能直接出现
  0x0A 原始字节。
- 大文本由 App 自行切成 ≤ `max_chars`（默认 128）的块，**一次只发一块**，收到
  `text_status phase=done` 后再发下一块（见 §5 流控）。

## 3. 能力发现（`get_state` 快照新增字段）

在 `get_state` 结果 / `state` 事件快照的**根对象**新增（不影响旧字段）：

```json
{
  "text_input": {
    "supported": true,
    "max_chars": 128,
    "default_interval_ms": 12,
    "min_interval_ms": 4,
    "max_interval_ms": 100,
    "max_queue": 2
  }
}
```

- 旧固件没有该字段；App 必须把缺失视为**不支持**，隐藏/禁用输入入口，而不是猜测。
- 该对象是静态能力，不包含逐字符进度，因此不会造成 `state` 事件风暴。

## 4. 命令

### 4.1 `text_input`（App → ESP）

```json
{"id": 21, "cmd": "text_input", "args": {"text": "Hello\n", "interval_ms": 12}}
```

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `text` | string | 是 | 要注入的字符；允许的字节集合见 §4.3；长度 1..128 字节 |
| `interval_ms` | int | 否 | 松开当前键到按下下一个键的间隔，4..100，缺省 12 |

成功响应（只表示**已接收并排队**，不代表已经打完）：

```json
{"id": 21, "event": "result", "ok": true, "data": {"accepted": 12, "interval_ms": 12}}
```

失败响应：

```json
{"id": 21, "event": "result", "ok": false, "error": "text_unsupported",
 "message": "位置 3 的字符 U+00E9 不支持（仅 ASCII）"}
```

| error | 触发条件 |
| --- | --- |
| `text_empty` | `text` 缺失或为空串 |
| `text_too_long` | 超过 `max_chars` 字节 |
| `text_unsupported` | 含不允许的字符（首字节非 ASCII 或控制字符），`message` 带位置与码点 |
| `text_bad_interval` | `interval_ms` 不在 4..100 |
| `text_busy` | 上一块仍在注入或排队；App 应等待 `done` 后重试 |
| `no_host` | 没有活动在线主机（作为异步 `text_status error` 发出，见 §6） |

### 4.2 `text_stop`（App → ESP）

```json
{"id": 22, "cmd": "text_stop"}
```

立即取消当前块和排队块、向旧主机补发全零键盘报告，并发出 `text_status aborted`
（`reason="user"`）。无论是否有输入在进行都返回 ok。

### 4.3 允许的字符与 HID 映射

允许：

- 可打印 ASCII：`0x20`..`0x7E`；
- `\n`（Enter）、`\t`（Tab）、`\b`（Backspace，0x08）。

拒绝：`\r`（App 先把 CRLF 归一化为 LF）、`0x00`..`0x07`、`0x0B`..`0x1F`、`0x7F`、
任何非 ASCII UTF-8 字节。

映射为 US 布局的 HID boot 键盘用法（左 Shift 0x02）：

| 字符 | usage | 修饰 |
| --- | --- | --- |
| `a`..`z` | 0x04..0x1D | 无 |
| `A`..`Z` | 0x04..0x1D | LShift |
| `1`..`9`、`0` | 0x1E..0x26、0x27 | 无 |
| `\n` / `\t` / `\b` / 空格 | 0x28 / 0x2B / 0x2A / 0x2C | 无 |

标点与符号（`+Shift` 表示同时按左 Shift）：

```text
! 1E+Shift    " 1F+Shift    # 20+Shift    $ 21+Shift    % 22+Shift    & 23+Shift
' 34          ( 26+Shift    ) 27+Shift    * 25+Shift    + 2E+Shift    , 36
- 2D          . 37          / 38
: 33+Shift    ; 33          < 36+Shift    = 2E          > 37+Shift    ? 38+Shift
@ 1F+Shift    [ 2F          \ 31          ] 30          ^ 23+Shift    _ 2D+Shift
` 35          { 2F+Shift    | 31+Shift    } 30+Shift    ~ 35+Shift
```


实现会逐字符校验；主机若使用非 US 布局，符号会按该布局解释，这是 HID 键盘的固有限制。

## 5. 节流、时序与流控

- 每个字符：按下报告 `[modifier, 0, usage, 0…]` → 保持 **8 ms** → 全零报告
  `[0,0,0,0,0,0,0,0]` → 等待 `interval_ms` → 下一个字符。
- 默认 `interval_ms=12`，即约 50 字符/秒（`1/(0.008+0.012)`）；128 字符约 2.6 s。
- ESP 主循环 1 ms tick，按单调时钟调度；不在 GATT/回调里阻塞。
- 队列：最多 2 块（`max_queue`）；App 一次只发一块并等待 `done`，正常不会触发
  `text_busy`。超时/重试由 App 负责。

## 6. 异步事件 `text_status`

```json
{"event":"text_status","data":{"phase":"typing","sent":0,"total":12,"remaining":12}}
{"event":"text_status","data":{"phase":"done","sent":12,"total":12,"remaining":0}}
{"event":"text_status","data":{"phase":"aborted","sent":5,"total":12,"remaining":7,"reason":"user"}}
{"event":"text_status","data":{"phase":"error","sent":0,"total":12,"reason":"no_host"}}
```

| phase | 时机 | reason |
| --- | --- | --- |
| `typing` | 第一块被接受、即将发第一个键（每块一次，不逐字符发送） | 无 |
| `done` | 最后一个键已松开 | 无 |
| `aborted` | `text_stop`、主机切换/断开、控制 GATT 断开、OTA/重启 | `user` / `host` / `link` / `ota` |
| `error` | 开始时没有活动在线主机，或发送报告失败 | `no_host` / `send_failed` |

`remaining = total - sent` 由 `total`/`sent` 推导，保留字段便于 App 直接显示。

## 7. 安全与生命周期

- 只注入**当前活动且已连接**的主机；没有活动主机时拒绝，绝不缓存到以后发送。
- 每个字符结束都发全零报告；中止/切换/断链/OTA 前同样释放，避免卡键。
- 切换主机（`use`、贴边意图、主机断开）发生在注入中途时，先取消文字注入再切换。
- BLE 控制链路断开：ESP 在下一个主循环周期取消注入并释放按键（App 也会清空本地队列）。
- 不把文本内容写入串口日志/NVS/控制端日志；只记录字符数量、阶段和错误码。
- 控制 GATT 与现有命令同一信任级别；文本不离开局域网，也不回显到 App。

## 8. 验收矩阵

| # | 项目 | 结果 / 证据 |
| --- | --- | --- |
| P1 | 协议/主机单测 | **PASS**：`wh_core_tests` **314 checks / 0 failures**（新增 38 项：映射、允许字符、长度、间隔、8 ms 时序、abort、128 字符边界） |
| P2 | ESP 构建 | **PASS**：`pio run -e esp32c3` SUCCESS，`firmware.bin` 1,553,280 B，RAM 23.0%，Flash 84.6% |
| P3 | App 单测/构建 | **PASS**：CI run `51665066571` Android job success（`:control:testDebugUnitTest` + `:control:assembleRelease`）；`control-release.apk` 4,274,528 B；control 0.3.0 |
| P4 | 能力发现（新固件） | **BLOCKED**：新固件尚未烧到设备（USB/COM3 不在，见下） |
| P5 | 短文本真机 | **BLOCKED**：同上 |
| P6 | 长文本/流控 | **BLOCKED**：同上 |
| P7 | 中止 | **BLOCKED**：同上 |
| P8 | 无主机 | **BLOCKED**：同上 |
| P9 | 切换/断链 | **BLOCKED**：同上 |
| P10 | 旧固件兼容 | **PASS**：真机 ESP32-C3 0.10.0（旧固件）经 GATT `get_state` 无 `text_input` 字段；直接发 `text_input` 返回 `{"ok":false,"error":"unknown_cmd"}`。App 因能力缺失隐藏输入卡 |

说明：

- P1/P2 在本机执行（WSL CMake 主机测试 + PlatformIO 构建），输出见提交说明；
- P3 由 GitHub Actions 的 Android job 执行并成功；本机没有 JDK/Android SDK，所以未伪造本地 Gradle 结果；
- P4..P9 需要先把新固件烧到 ESP32-C3，并让至少一台主机处于活动且已连接。当前设备仍在
  运行 2026-12-24 烧录的 0.10.0（无 `text_input`），USB 串口只剩 `COM6`/`COM8`；
- USB 恢复后的步骤：`cd esp && pio run -e esp32c3 -t upload --upload-port COM3`，再用
  App 键盘页的「远程文字输入」发 `Hello\n`，同时在活动主机记事本与 ESP 串口
  （`[ctrl] text_input queued/done`）核对。
