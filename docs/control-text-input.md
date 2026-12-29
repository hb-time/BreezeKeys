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
    "unicode": true,
    "max_chars": 128,
    "max_bytes": 384,
    "default_interval_ms": 30,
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
| `text` | string | 是 | UTF-8；1..128 个 Unicode 码位、≤384 字节；见 §4.3 |
| `interval_ms` | int | 否 | 松开当前键到按下下一个键的间隔，4..100，缺省 30 |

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
- BMP Unicode（含中文、全角标点）：`U+0080`..`U+FFFF`（排除 C1 控制字符、U+7F）；
- `\n`（Enter）、`\t`（Tab）、`\b`（Backspace，0x08）。

拒绝：`\r`（App 先把 CRLF 归一化为 LF）、其他 C0 控制字符、U+7F、
无效/过短 UTF-8、以及非 BMP 字符（emoji 等 `U+10000` 以上）。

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

### 4.4 中文/Unicode 注入（Windows / Linux 目标端）

ASCII 继续使用 §4.3 的 HID 键码；**非 ASCII 的 BMP 码位**通过 `KBD_REPORT` 的保留字节
标记传输（不新增 Wire Protocol 消息类型）：

```text
byte 0  modifier = 0
byte 1  0x02            # Unicode text marker（v1 保留字节）
byte 2  UTF-16LE 低字节 # U+4E2D -> 0x2D
byte 3  UTF-16LE 高字节 # U+4E2D -> 0x4E
byte 4..7  0
```

Unicode 按下后 20 ms 发送一个 `byte1=0x02、byte2..3=0` 的释放报告。

- **Windows 目标端**：code unit 用 `SendInput(KEYEVENTF_UNICODE)` 注入，不依赖主机
  输入法；中文/全角标点可逐字输入。
- **Linux 目标端**：`/dev/uinput` 只能重放当前 XKB 布局里的键码，非 ASCII 码位交给
  桌面助手，按以下顺序尝试：
  1. Wayland：`wtype -d 1`（virtual-keyboard 协议；`-d 0` 会被 wtype 拒绝）；
  2. X11：`xdotool type --clearmodifiers --delay 0`（XTEST + 临时 keysym 重映射）；
  3. 剪贴板回退：`wl-copy` / `xclip` / `xsel` 写入整段文本，再用目标端自己的虚拟键盘
     合成 Ctrl+V（适用于 GNOME Wayland 等不支持 wtype 的桌面）；
  4. 都不可用：日志提示一次并给出安装建议，不静默丢字。
- Linux 目标端会把连续的非 ASCII 码位合并成一段（最后字符后 130 ms 或 256 字节触发，
  后台线程执行，不阻塞 tokio 会话），并在普通按键、鼠标点击/滚轮之前等待该段完成
  （最多 1 s），保证文字不会晚于后续输入、也不会落进新聚焦窗口。桌面助手超过 5 s
  未返回会被终止，避免 `Drop` 永久阻塞。
- **必须使用支持该标记的新版目标端**；旧目标端会把保留字节清零，把 byte2..3
  当作 HID usage，发送中文时会输入错误键。ASCII 文本不受影响。
- Linux 剪贴板回退会覆盖当前剪贴板内容；终端里 Ctrl+V 是 quoted-insert 而非粘贴，
  终端/密码框等不接受合成 Ctrl+V 的窗口需要安装 `xdotool` 或 `wtype`。
- 目标端在 Unicode 按下前会先释放任何仍处于按下状态的普通键，避免 ASCII→中文切换时
  丢字。


## 5. 节流、时序与流控

- 每个字符：按下报告 `[modifier, 0, usage, 0…]` → 保持 **20 ms** → 全零报告
  `[0,0,0,0,0,0,0,0]` → 等待 `interval_ms` → 下一个字符。
- 默认 `interval_ms=30`，即约 20 字符/秒（`1/(0.020+0.030)`）；128 字符约 6.4 s。
换行/制表/退格之后额外保证至少 30 ms（`WH_TEXT_CONTROL_GAP_MS`），避免 Windows
在 Enter 后偶发丢失合成 Shift。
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
| P1 | 协议/主机单测 | **PASS**：`wh_core_tests` **333 checks / 0 failures**（新增 57 项：映射、UTF-8/中文、长度、间隔、20 ms 时序、换行/制表/退格后的 30 ms 间隔、abort、128 字符边界） |
| P2 | ESP 构建 | **PASS**：`pio run -e esp32c3` SUCCESS，`firmware.bin` 1,554,080 B，RAM 23.1%，Flash 84.7% |
| P3 | App 单测/构建 | **PASS**：CI run `51736847950`（`a5969fa`）Android job success（33 个 JVM 测试 + `:control:testDebugUnitTest` + `:control:assembleRelease`）；control 0.4.0 |
| P4 | 能力发现（新固件） | **PASS**：真机 0.10.0 + `text_input` 经 BLE GATT `get_state` 返回 `"text_input":{"supported":true,"max_chars":128,...}`，App 键盘页显示「远程文字输入」且可用 |
| P5 | 短文本真机 | **PASS**：farmer-3 的 control 0.3.0 发送 `Hello\nBreeze`，活动主机 `LIPO-DEV-MAC` 的 Notepad 内容逐字节一致（`Hello<CR><LF>Breeze`） |
| P6 | 长文本/流控 | **PASS**：App 发送 203 字符（200×`A` + `END`，2 块：128 + 75），Notepad 长度 203、前 200 全为 `A`、结尾 `END`，无丢失/乱序 |
| P7 | 中止 | **PASS**：128×`B` 注入中按「停止」，Notepad 停在 18 个 `B`，2 s 后仍为 18（无卡键、无继续输入） |
| P8 | 无主机 | **PASS**：停止活动主机的 target 后，`get_state` 为 `active_host=-1`；App/GATT 发 `text_input` 得到 `result ok` + `text_status error (no_host)`，Notepad 无任何字符 |
| P9 | 切换/断链 | **PASS（断链）**：128×`C` 注入中停止 target 进程；ESP 立即停止，事件 `text_status error (send_failed)`，Notepad 停在 5 个 `C` 且不再增长（无卡键）。切换到第二台在线主机的中途切换测试仍待补（当前只有一台在线主机） |
| P10 | 旧固件兼容 | **PASS**：真机 ESP32-C3 0.10.0（旧固件）经 GATT `get_state` 无 `text_input` 字段；直接发 `text_input` 返回 `{"ok":false,"error":"unknown_cmd"}`。App 因能力缺失隐藏输入卡 |
| P11 | 中文/Unicode | **PASS**：GATT 直发 `你好BreezeKeys中文测试`（16 个码位）Notepad 逐字一致；长文本 **300 个中文码位**（150×“你好”）分 3 块 128/128/44，每块 `done`，Notepad 逐字得到 300 字符；App control 0.4.0 在 farmer-3 上输入“你好”与 140 码位长文本也均正确 |
| P12 | Linux 目标端 Unicode | **PASS（剪贴板回退）** | 2026-12-27 真机：farmer-3（control 0.5.0）→ ESP32-C3 → 本机 Linux（Ubuntu GNOME Wayland）`wifihid-target`。ASCII `Hello BreezeKeys 123` 经 uinput 逐字节输入到 GTK Entry；中文 `你好` 经 `wl-copy` + 合成 Ctrl+V 逐字写入同一输入框，内容逐字节一致。`wtype` 在该桌面不可用（GNOME 不实现 virtual-keyboard 协议）；同时发现 `wtype -d 0` 会被 wtype 拒绝（`Invalid sleep time`），已在本 PR 中改为 `-d 1`。 |

说明：

- 2026-12-25 通过 COM3 烧入最新固件（`Wrote 1554080 bytes at 0x00020000`）；P4–P9 在
  farmer-3（Android 10 / EMUI，control 0.3.0）与活动主机 `LIPO-DEV-MAC`（192.168.2.204）
  上执行。文本读取用 Win32 `WM_GETTEXT`/`WM_SETTEXT`，避免测试脚本本地的
  `SendKeys`/剪贴板污染注入状态；target 放在后台 `-Wait` 作业中运行，防止测试脚本
  退出时被进程树清理。
- P1 在本机 WSL CMake 主机测试（**333 checks**）执行；P2 为 PlatformIO 构建；
  P3 由 GitHub Actions 的 Android job 执行；本机没有 JDK/Android SDK，所以未伪造
  本地 Gradle 结果。
- 真机验收中发现并修复了一个 Windows 合成输入时序问题：8 ms 持键 + modifier/key
  同一 `SendInput` 批次时，换行后的首个大写字母偶尔变小写。最终协议持键
  **20 ms**、默认间隔 **30 ms**、换行/制表/退格后再保证 30 ms，Windows 目标端把
  modifier 按下与字母按下拆成独立 `SendInput`。单/双行文本（`Hello\nBreeze`）、
  203 字符分块、停止均逐字节通过；高密度多行大写在 8 次压力测试中仍有 2 次丢失
  合成 Shift（详见 §9）。
- P8/P9 均已在真机上完成；P9 覆盖“注入中断链”，切换在线主机的路径仍待第二台主机。

## 9. 已知限制

### 9.1 Windows 合成 Shift

高密度多行大写（`AbC\nDeF\nGhi1\nJKL`）压力测试中，Windows 仍可能低概率把换行后的
首个大写字母变成小写（8 次测试 2 次）。ESP 串口确认报告为 `usage=0x0A, modifier=0x02`，
目标端将 modifier 与字母拆成独立 `SendInput`；丢失发生在 Windows 合成输入。已通过
20 ms 持键、30 ms 默认间隔、Enter 后额外 30 ms、拆分 modifier 按下缓解。

### 9.2 Notepad 的全角标点行为

Notepad 会把**紧跟在 ASCII 字母后的全角标点**丢掉：本机用 PowerShell `SendKeys`
直接输入 `A！` 同样只得到 `A`；单独输入 `！`、以及中文后的全角标点正常。中文验收
使用 `你好BreezeKeys中文测试` 逐字通过。其他编辑器不受此 Notepad 行为影响。

### 9.3 前台窗口与长文本

Windows 目标端使用 `SendInput`，字符只会进入**当前前台窗口**。长文本注入期间如果有其他窗口
抢占焦点，缺失的字符会进入那个窗口，Notepad 看起来像“丢字”。长文本验收时用焦点看护
（每 250 ms 将 Notepad 置前）复测：300 个中文码位逐字通过。长文本测试/实际使用时请保持
目标编辑器在前台。

### 9.4 Linux Unicode 依赖桌面助手

`uinput` 只能重放当前 XKB 布局的键码，Linux 目标端把非 ASCII 码位交给桌面助手：
Wayland 用 `wtype`，X11 用 `xdotool`（均需另装）；两者都不可用时回退到
`wl-copy`/`xclip`/`xsel` + 合成 Ctrl+V。剪贴板回退会覆盖剪贴板，且终端等窗口不把
Ctrl+V 当粘贴；这类窗口需要 `xdotool`/`wtype`。三个后端都没有时，目标端日志会提示
一次并跳过该字符，不会把 UTF-16 码位当成 HID usage 乱打。

> 2026-12-27 真机（Ubuntu GNOME Wayland）：GNOME 不实现 `zwp_virtual_keyboard_v1`，
> `wtype` 因此不可用；中文实际由 `wl-copy` + 合成 Ctrl+V 逐字注入并通过。同时发现
> 目标端给 wtype 传 `-d 0` 会被拒绝（`Invalid sleep time`），使该后端在支持
> virtual-keyboard 的合成器（如 sway）上也会失败；已改为 `-d 1`。
