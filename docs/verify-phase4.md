# Phase 4 验证手册：跨平台 Host Sender（Rust + tokio）

## 1. 目标与验收标准

在 PC 侧实现 Rust 发送端 `wifihid-sender`：解析手机 App 二维码中的连接 URI / 32 字节 PSK，完成 HMAC-SHA256 鉴权与 PING/PONG 心跳（RTT 统计），提供脚本化测试命令，并实现系统级物理键鼠捕获（Windows：低级键盘钩子 + Raw Input；Linux：evdev），鼠标位移按 100Hz 合并、按键掩码变化立即 Flush。

| 验收项 | 标准 |
|---|---|
| 连接 URI / PSK | 解析 `wifihid://host:port/?psk=<64hex>&bus=virtual\|usb` 或 `--host/--port` + `--psk-hex/--psk-file`；PSK 不打印、不在 Debug 输出中出现，用完清零 |
| 鉴权与心跳 | `AUTH_CHALLENGE(32B)` → `HMAC-SHA256(PSK, nonce)` → `AUTH_RESULT(0)`；每 2 秒 `PING`，`PONG` 回显时间戳计算 RTT（1ms 分辨率），统计 min/avg/max/last；6 秒无 PONG 判定链路失效 |
| 鼠标 100Hz 合并 | 高频相对位移（dx/dy/wheel/hwheel）累加并在固定节拍（`--mouse-hz` 60..125，默认 100）合并发包；`buttons` 任何变化立即 Flush：先以旧按键状态发出累积位移，再单独发出零位移的新按键报告；空闲节拍不发包；dx/dy 钳位 ±32767、wheel/hwheel 钳位 ±127 |
| HID 报告构造 | 键盘 8 字节 boot 6KRO（modifier + reserved 0 + 6 usages，最多 6 键同时按下）；鼠标 7 字节小端 packed |
| 物理键位映射 | Windows VK / 硬件扫描码（PS/2 Set 1）→ HID Usage Page 0x07；IME 占用时（`VK_PROCESSKEY 0xE5`）自动回退到硬件扫描码，保证中文输入法物理键盘候选条正常；Linux evdev `KEY_*` → HID usage；ASCII（US 布局）→ (modifier, usage) 用于 `type` |
| 实体键鼠控制安卓 | `capture` 捕获 Windows 系统级键盘/鼠标并经 Wi-Fi 转发；中文输入法候选条随物理按键更新 |
| 快速甩动鼠标 | Raw Input 相对位移，无屏幕边缘钳位；合并器把突发位移批处理为单个 tick 报告，总位移守恒（手机 `getevent` 校验） |
| 断连释放 | 强杀发送端：服务端立即释放设备（0 卡键）；发送端冻结（停止 PING）：服务端在最后一个 PING 之后 5 秒心跳超时，释放全部按键并销毁设备；发送端正常退出前主动发全零报告 + `DEV_CONFIG=0` |
| 跨平台 | Windows 完整实现并经真机验证；Linux evdev 后端已针对 `x86_64-unknown-linux-gnu` 类型检查通过（本机无 Linux 环境，运行时未实测）；macOS 返回明确的不支持提示（`type/mouse/test/ping` 等脚本命令仍可用） |

## 2. 工程结构与实现

```text
sender/
├─ Cargo.toml                  # tokio 1.40+ / hmac+sha2 / clap 4 / windows-sys 0.59 / libc(linux)
├─ src/
│  ├─ main.rs                  # CLI（ping/type/mouse/test/hold/capture）与会话主循环
│  ├─ uri.rs                   # URI、PSK hex/文件解析（Drop 时清零 PSK）
│  ├─ protocol.rs              # Wire Protocol v1 帧编解码 + 流式解析器（第二实现）
│  ├─ client.rs                # tokio TCP 客户端：读写任务、鉴权握手、心跳、RttStats
│  ├─ hid.rs                   # 8B 键盘 / 7B 鼠标报告、钳位、DEV_CONFIG 位
│  ├─ coalescer.rs             # 100Hz 鼠标合并状态机（纯逻辑，单元测试覆盖）
│  ├─ keymap.rs                # VK/扫描码/evdev/ASCII → HID Usage + KeyboardState(6KRO)
│  └─ capture/
│     ├─ mod.rs                # InputEvent / CaptureOptions / CaptureSession
│     ├─ windows.rs            # WH_KEYBOARD_LL + Raw Input(WM_INPUT, RIDEV_INPUTSINK)
│     └─ linux.rs              # evdev poll() 读取键盘/鼠标（root 或 input 组）
└─ target/release/wifihid-sender.exe   # ~1.4 MB

tools/verify/
├─ win_inject.ps1              # Windows SendInput 测试注入器（键盘扫描码/相对鼠标/按键/滚轮/突发）
└─ phase4.ps1                  # Phase 4 全自动验证脚本
```

### 2.1 发送路径

```text
物理键鼠 ──(Windows LL 键盘钩子 / Raw Input 鼠标)──▶ capture 线程 ──InputEvent──▶ tokio 主循环
                                                                       │
        键盘：KeyboardState(6KRO) ──状态变化──▶ KBD_REPORT(8B) ────────┤
        鼠标位移/滚轮：MouseCoalescer.accumulate ──10ms 节拍──▶ MOUSE_REPORT(7B)
        鼠标按键：MouseCoalescer.set_buttons ──立即──▶ [旧按键状态的累积位移] + [新按键零位移报告]
                                                                       ▼
                                     Sender(out_tx 无界队列) ──▶ writer task ──TCP(TCP_NODELAY=1)──▶ 手机 UserService
```

- **读者任务**把服务器帧解析为 `ServerEvent::{Pong, Led, Closed, ...}`；`KBD_LED` 打印为 `[led] keyboard remote LED mask=0x02 [CapsLock]`。
- **心跳任务**每 2 秒入队 `PING`；主循环处理 `PONG` 计算 `now_ms - echoed_ts`，6 秒无 PONG 主动结束并释放。
- **退出释放顺序**：停止 OS 捕获线程 → `MouseCoalescer::release()`（先发累积位移、再发零按键）→ `MOUSE_REPORT` 全零 7B → `KBD_REPORT` 全零 8B → `DEV_CONFIG(0)`（服务端全零释放并销毁设备）→ 关闭写方向。即使进程被强杀，服务端也会在 EOF/RST 或 5 秒心跳超时后完成全零 → `UHID_DESTROY` → `close`。

### 2.2 鼠标合并器语义（`coalescer.rs`）

| 事件 | 行为 |
|---|---|
| `accumulate(dx, dy, wheel, hwheel)` | 累加到 64 位累加器；四个分量全 0 时忽略；标记 dirty |
| `tick()`（每 10ms） | 仅当 dirty 时返回一个报告并清空累加器；空闲 tick 返回 `None`（静止鼠标零流量） |
| `set_buttons(mask)`（掩码变化） | 若 dirty：先返回 `take_report()`（旧按键 + 累积位移）；再返回 `{buttons: new_mask, dx/dy/wheel/hwheel: 0}`；若掩码未变返回空 |
| 钳位 | `dx/dy → [-32767, 32767]`，`wheel/hwheel → [-127, 127]`（报告生成时饱和） |
| `release()` | dirty 时先发累积位移；若仍有按键按下再发零按键报告 |

单元测试覆盖：累积与空闲静默、int16/int8 饱和、滚轮合并、无位移的按键变更只发一包、带位移的按键变更顺序（位移用旧掩码 → 按键零位移）、快速按下/释放不被吞并、相同掩码空操作、保留位屏蔽、`release()` 顺序、静止鼠标不产生报告。

### 2.3 键位映射（`keymap.rs`）

- **Windows**：`vk_scan_to_action(vk, scan, extended)`：先判修饰键（左/右 Shift、Ctrl、Alt、Win → 8 位修饰掩码），再按 VK 查表（字母、数字、F1..F12、编辑/导航、OEM 标点、数字键盘、CapsLock/NumLock/ScrollLock/Application）；`VK_PROCESSKEY (0xE5)` 时改用硬件扫描码表；VK 无映射时同样回退扫描码。测试遍历全部 VK/扫描码，确保输出 usage 均落在 `<linux/uhid.h>` 键盘描述符声明的 `0x00..0x65` 范围内（F13..F24、小键盘逗号、媒体键等超出范围的键不转发）。
- **Linux**：`evdev_to_action(KEY_*)` 映射到相同 HID usage（字母、数字、符号、F1..F12、导航、小键盘、修饰键）；鼠标 `BTN_LEFT..BTN_EXTRA` 与 `REL_X/REL_Y/REL_WHEEL/REL_HWHEEL` 在 `capture/linux.rs` 中处理。
- **IME**：Windows 低层钩子的 `KBDLLHOOKSTRUCT` 含 VK、硬件扫描码与 `LLKHF_EXTENDED`；当中文输入法把按键转成 `VK_PROCESSKEY` 时，扫描码仍可确定物理键，手机收到的 HID usage 与真实 USB 键盘一致，输入法候选条正常更新。
- **6KRO**：`KeyboardState` 最多同时保存 6 个非修饰 usage；第 7 个键在槽位释放前被丢弃并打印 `[capture] 6KRO limit` 警告；重复按下（自动重复）不产生新报告。

### 2.4 Windows 捕获细节（`capture/windows.rs`）

- **键盘**：独立线程安装 `WH_KEYBOARD_LL` 钩子并跑消息循环；`LLKHF_INJECTED` 事件默认丢弃（`--allow-injected` 时接收，用于自动化测试）；`WM_KEYDOWN/WM_SYSKEYDOWN` → down，`WM_KEYUP/WM_SYSKEYUP` → up。
- **鼠标**：同线程用 `RegisterClassExW` + `CreateWindowExW(HWND_MESSAGE)` 创建消息专用窗口，`RegisterRawInputDevices(UsagePage 0x01, Usage 0x02, RIDEV_INPUTSINK)`；`WM_INPUT` 中 `GetRawInputData(RID_INPUT)` 取 `RAWMOUSE`：`lLastX/lLastY` 为相对位移（`MOUSE_MOVE_ABSOLUTE` 设备如数位板/远程桌面不转发）；`usButtonFlags` 处理左/右/中/后退(XBUTTON1)/前进(XBUTTON2) 与 `RI_MOUSE_WHEEL`/`RI_MOUSE_HWHEEL`（±120 为一格，余量累积）；`usButtonFlags` 在同一个包里同时出现 DOWN/UP 时 DOWN 优先处理。
- **线程通信**：钩子/窗口过程只做查表与 `tokio::sync::mpsc::UnboundedSender::send`（非阻塞）。停止时 `PostThreadMessageW(tid, WM_QUIT, 0, 0)`，线程退出前 `UnhookWindowsHookEx`、移除 Raw Input 注册、销毁窗口并反注册类。
- **指针速度**：Raw Input 给出的是鼠标计数（不受 Windows 指针加速/速度设置影响），默认 1:1 转发；`--mouse-scale` 可整体缩放。

## 3. 构建与单元测试

```powershell
cd D:\Project\CodingMe\breezekeys\sender
cargo test              # 37 项单元测试
cargo build --release   # sender\target\release\wifihid-sender.exe
cargo check --target x86_64-unknown-linux-gnu   # 可选：Linux 后端类型检查（需 rustup target add）
```

- 工具链：Rust 1.95（`rustc 1.95.0`，`x86_64-pc-windows-msvc`）；本机 `~/.cargo/config.toml` 已配置 rsproxy 稀疏镜像。
- 单元测试覆盖：`protocol`（精确线格式、逐字节/批量解析、8 类畸形帧）、`uri`（往返、默认 bus、无斜杠 URI、非法输入、PSK 文件 hex/raw、Debug 输出不泄露 PSK）、`hid`（报告布局、小端、按钮位屏蔽、钳位、DEV_CONFIG）、`coalescer`（见 2.2）、`keymap`（VK/扫描码/IME 回退/扩展键/ASCII/evdev/usage 范围、6KRO 状态机）、`client::RttStats`、CLI 辅助（square 分段、LED 文本）。

## 4. CLI 用法

全局连接参数（放在子命令前后均可）：

```text
--uri <URI>       手机 App 二维码中的 URI：wifihid://192.168.2.125:37650/?psk=<64 hex>&bus=virtual
--host <IP> --port <PORT> --psk-hex <HEX> | --psk-file <PATH>   （不使用 --uri 时的替代方式）
```

| 子命令 | 作用 |
|---|---|
| `ping [--count N] [--interval-ms MS]` | 鉴权后连续 PING，逐条打印 RTT 与汇总（不启用任何虚拟设备） |
| `type --text "<ASCII>" [--settle-ms 800] [--hold-ms 25] [--gap-ms 25]` | 启用键盘（`DEV_CONFIG=1`）并按 US 布局逐字符发送（支持大小写、数字、符号、空格、换行） |
| `mouse [--side 80] [--step-px 20] [--step-ms 10] [--drag] [--click] [--settle-ms 600]` | 启用鼠标（`DEV_CONFIG=2`）画正方形，可选拖拽/左键点击 |
| `test [--settle-ms 800] [--pings 5]` | 端到端脚本：`DEV_CONFIG=3` → 打字 `ok` → 80px 鼠标正方形 → PINGs → 优雅释放 |
| `hold [--seconds 10] [--config 3]` | 保持会话并每秒 PING，每 2 秒打印 RTT 统计（保活/延迟测量） |
| `capture [--no-keyboard] [--no-mouse] [--mouse-hz 100] [--mouse-scale 1.0] [--duration SEC] [--allow-injected] [--trace]` | 系统级捕获键鼠并转发；`--trace` 打印每个 HID 报告（十六进制） |

`capture` 运行示例：

```powershell
$exe = "D:\Project\CodingMe\breezekeys\sender\target\release\wifihid-sender.exe"
$uri = "wifihid://192.168.2.125:37650/?psk=<从 App 界面复制的 64 位 hex>&bus=virtual"

& $exe --uri $uri test --settle-ms 1600 --pings 5          # 先做一次脚本验证
& $exe --uri $uri capture --mouse-hz 100 --trace           # 用实体键鼠控制手机；Ctrl+C 退出
& $exe --uri $uri capture --no-mouse --duration 30         # 只转发键盘 30 秒
& $exe --uri $uri capture --no-keyboard --no-mouse         # 报错：nothing to capture
```

`capture` 运行期输出：每 5 秒一行 `[capture] t=..s kbd_reports=.. mouse_reports=.. coalesced_moves=.. buttons=0x.. rtt: ...`；退出时输出 `[capture] stopped (reason): ...` 汇总。`[led] remote keyboard LED mask=0x02 [CapsLock]` 表示手机侧 CapsLock 状态经 `KBD_LED` 回传。

## 5. 手工验证步骤与预期信号

前置：按 `docs/verify-phase3.md` 启动 Shizuku 与 App 中的桥接服务（App 界面显示“运行中”与二维码），PC 与手机同一 Wi-Fi。

### 5.1 鉴权与延迟

```powershell
& $exe --uri $uri ping --count 6 --interval-ms 200
```

期望（手机屏幕点亮、状态正常时）：

```text
[sender] connecting to 192.168.2.125:37650 (TCP_NODELAY=1) ...
[sender] authenticated (HMAC-SHA256, 32-byte PSK, bus=virtual)
[ping] #1  rtt=4.0 ms
...
[ping] 6 samples: n=6 last=4.0ms avg=5.0ms min=4.0ms max=6.0ms
```

> RTT 分辨率为 1 ms（协议时间戳为毫秒）。本机实测正常态 2~10 ms；在 Settings/搜狗输入法前台或长时间空闲后偶发 30~200 ms 尖峰（见第 6 节已知现象与 Phase 5 加固项）。

### 5.2 脚本化打字 + 鼠标 + PING

手机上打开“设置 → 搜索”并聚焦输入框（清空），然后在手机上确认输入法为英文 QWERTY 模式（本机搜狗：点键盘右下“中/英”切到“英”）。首次接入虚拟键盘时 EMUI+搜狗 可能吞/重复最早按键，先预热一次：

```powershell
& $exe --uri $uri type --text x --settle-ms 1600     # 预热，随后清空搜索框
& $exe --uri $uri test --settle-ms 1600 --pings 5
```

期望：`[test] typed "ok"`、`[test] mouse square 80 px sent`、`PING/PONG: n=7 ...`、`[test] PASS: ...`；`uiautomator dump` 中 Settings 搜索框 `EditText == "ok"`（截图 `tools\verify\.runtime\phase4_test_ok.png`）；手机 App 界面统计“键盘报告/鼠标报告”递增。

```powershell
$adb -s <device>:5555 shell "uiautomator dump /sdcard/p4.xml"; $adb -s <device>:5555 pull /sdcard/p4.xml .
# 在 p4.xml 中搜索 android.widget.EditText 的 text 属性应为 ok
```

### 5.3 系统捕获：键盘（含中文输入法候选条）

```powershell
& $exe --uri $uri capture --no-mouse --allow-injected --duration 12 --trace
```

另一终端（或在 capture 运行期间）注入“nihao”的 US 扫描码（或直接使用实体键盘输入）：

```powershell
& "D:\Project\CodingMe\breezekeys\tools\verify\win_inject.ps1" -Scan "31,17,23,1E,18"
```

期望 `--trace` 输出（Usage 顺序 n=0x11, i=0x0c, h=0x0b, a=0x04, o=0x12）：

```text
[trace] kbd usage 0x11 down -> 00 00 11 00 00 00 00 00
[trace] kbd usage 0x11 up -> 00 00 00 00 00 00 00 00
... (10 条)
[capture] stopped (ok): kbd_reports=10 ...
```

手机端（英文 QWERTY 模式，设置搜索框聚焦）：`EditText == "nihao"`，搜狗候选栏显示 `¹ nihao  ² Nicholas  ³ inhale`（截图 `tools\verify\.runtime\phase4_capture_ime.png`）。
切到中文 9 键模式（点“中/英”）再次注入 `nihao`：候选栏显示中文候选（`扭扭捏捏…/拿你号` 等，见截图 `tools\verify\.runtime\phase4_capture_cn_candidates.png`），说明物理按键经 HID usage 正确到达中文输入法。

> 使用真实键盘时不需要 `--allow-injected`；`--allow-injected` 仅用于让 SendInput 合成的按键通过钩子的 `LLKHF_INJECTED` 过滤，便于自动化验证。

### 5.4 系统捕获：鼠标（Raw Input + 合并器）

```powershell
# 手机端先开事件记录（可选）
adb -s <device>:5555 shell "rm -f /data/local/tmp/ge.txt; (timeout 14 getevent -lt > /data/local/tmp/ge.txt 2>&1 &)"
& $exe --uri $uri capture --no-keyboard --allow-injected --duration 10 --trace
```

在 capture 运行期间用实体鼠标移动/点击，或注入（另一终端）：

```powershell
$inj = "D:\Project\CodingMe\breezekeys\tools\verify\win_inject.ps1"
& $inj -MouseMove "120,0";  Start-Sleep -Milliseconds 120     # 正方形四边
& $inj -MouseMove "0,120";  Start-Sleep -Milliseconds 120
& $inj -MouseMove "-120,0"; Start-Sleep -Milliseconds 120
& $inj -MouseMove "0,-120"; Start-Sleep -Milliseconds 250
& $inj -Burst "50,-30" -BurstCount 40                         # 紧循环突发：40 次（500,-300 总量外推为 2000,-1200）
Start-Sleep -Milliseconds 250
& $inj -MouseMove "-2000,1200"                                # 把净位移拉回 0
& $inj -ButtonDown left; Start-Sleep -Milliseconds 45; & $inj -ButtonUp left
& $inj -Wheel 1; & $inj -WheelH 1
& $inj -ButtonDown back; & $inj -ButtonUp back
& $inj -ButtonDown forward; & $inj -ButtonUp forward
```

期望 `--trace`（节选）：

```text
[trace] mouse tick -> 00 78 00 00 00 00 00          # dx=+120
[trace] mouse tick -> 00 00 00 78 00 00 00          # dy=+120
[trace] mouse tick -> 00 88 ff 00 00 00 00          # dx=-120
[trace] mouse tick -> 00 00 00 88 ff 00 00          # dy=-120
[trace] mouse tick -> 00 32 00 e2 ff 00 00          # 突发中被单独捕获的一步 dx=+50 dy=-30
[trace] mouse tick -> 00 9e 07 6e fb 00 00          # 合并后的 39 步：dx=+1950, dy=-1170（同一 tick 一包）
[trace] mouse tick -> 00 30 f8 b0 04 00 00          # dx=-2000, dy=+1200
[trace] mouse button -> 01 00 00 00 00 00 00        # 左键按下：立即 Flush（零位移）
[trace] mouse button -> 00 00 00 00 00 00 00        # 左键释放
[trace] mouse tick -> 00 00 00 00 00 01 00          # wheel=+1
[trace] mouse tick -> 00 00 00 00 00 00 01          # hwheel=+1
[trace] mouse button -> 08 00 00 00 00 00 00        # 后退键
[trace] mouse button -> 00 00 00 00 00 00 00
[trace] mouse button -> 10 00 00 00 00 00 00        # 前进键
[trace] mouse button -> 00 00 00 00 00 00 00
[capture] stopped (ok): kbd_reports=0 mouse_reports=15 button_changes=6 coalesced_moves=7 wheel_events=2 ...
```

手机端 `getevent -lt`（`/dev/input/event7`，即 `Shizuku Virtual Mouse`）核对（脚本自动解析）：

```text
REL_X 事件 5 次、REL_Y 事件 5 次，净和均为 0（120-120 + 2000-2000；120-120 -1200+1200）
REL_WHEEL +1、REL_HWHEEL +1
BTN_MOUSE DOWN/UP、BTN_SIDE DOWN/UP、BTN_EXTRA DOWN/UP（顺序一致）
```

说明：40 次紧循环 `SendInput` 位移由 Windows Raw Input 与发送端合并器共同批处理——实测到达发送端时先被系统合并为 `(50,-30)` + `(1950,-1170)` 两段，第二段在一个 10 ms tick 内作为单个 7 字节报告发出；手机端总位移守恒、无丢步。若需要肉眼观察指针轨迹，可在手机上开启开发者选项“指针位置”（`settings put system pointer_location 1`）。

### 5.5 断连与 5 秒释放验证

**强杀发送端（按键按住时）**：

```powershell
# 终端 A：只捕获键盘
& $exe --uri $uri capture --no-mouse --allow-injected --duration 40 --trace
# 终端 B：注入并按住 'a'（scan 1E）
& $inj -KeyDown 1E
adb -s <device>:5555 shell "dumpsys input | grep -E 'Shizuku Virtual|KeyDowns: [1-9]'"    # 期望 KeyDowns: 1 keys currently down
# 直接强杀 wifihid-sender.exe 进程后：
adb -s <device>:5555 shell "dumpsys input | grep -c -F 'Shizuku Virtual'"                  # 期望 0（约 1 秒内释放）
& $inj -KeyUp 1E
```

**冻结发送端（模拟断网：TCP 仍连接但不再有 PING）**：

```powershell
& $exe --uri $uri capture --no-mouse --allow-injected --duration 60 &
# 注入 -KeyDown 1E，确认 KeyDowns: 1 后冻结进程：
$p = Get-Process wifihid-sender
[ProcCtl]::Suspend($p.Id)     # ntdll NtSuspendProcess；或使用 Sysinternals pssuspend -nobanner <pid>
# 等待约 6 秒后：
adb -s <device>:5555 shell "dumpsys input | grep -c -F 'Shizuku Virtual'"                  # 期望 0
# 结束发送端并释放本机按键
Stop-Process -Id $p.Id -Force; & $inj -KeyUp 1E
```

期望：冻结后 3~5 秒内手机端虚拟设备消失（服务端以“最后一次 PING + 5 秒”为超时；发送端每 2 秒一次心跳，所以从冻结时刻算起为 3~5 秒），App 界面“心跳超时”计数 +1；无卡键。

**发送端正常退出**：按 Ctrl+C 或到达 `--duration`，日志显示 `releasing inputs...` 与 `stopped (ok)`；服务端日志/App 统计显示断开，虚拟设备为 0。

### 5.6 自动脚本

```powershell
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase4.ps1 -Serial <device>:5555 -SkipBuild
```

脚本步骤：`cargo test` + `cargo build --release`（未加 `-SkipBuild` 时）→ 唤醒/打开 App，必要时点“启动服务”，从界面读取 URI → `ping` → Settings 搜索框预热后 `test`（断言 EditText == `ok`）→ `type "Ab-1"`（断言 EditText == `Ab-1`）→ `capture` 键盘注入 `nihao`（断言 EditText == `nihao`，汇总 `kbd_reports=10`）→ `capture` 鼠标（`getevent` 校验 REL 计数/滚轮/BTN_MOUSE/BTN_SIDE/BTN_EXTRA，汇总断言 `button_changes>=6`、`wheel_events>=2`、存在合并后的突发 tick 报告 `dx>=1000, dy<=-600`）→ 按住 `a` 强杀发送端并断言 2.5 秒内设备清零 → 按住 `a` 冻结发送端并断言心跳超时后设备清零 → 回 App 点“停止服务”并断言服务进程退出、端口关闭。

说明：
- 脚本用 `SendInput` 注入键鼠（`--allow-injected`），因此无需人在电脑前操作；测试期间若有真实鼠标/键盘活动也会被一并转发（真实物理捕获路径与注入路径相同，仅多了 `LLKHF_INJECTED` 过滤差异）。
- 脚本中的 EditText 断言要求手机输入法处于英文 QWERTY 模式（中文 9 键模式下搜狗把组字串显示在自身候选栏，EditText 保持占位符）；中文候选条由 5.3 的手工步骤与截图验证。
- 预期结尾：`[verify] PHASE 4 PASS: Rust Host Sender verified against the app-hosted bridge on <device>:5555`。

## 6. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `authentication failed (AUTH_RESULT=0x01); wrong PSK or stale QR code?` | App 重启过桥接服务（PSK 已轮换）或 URI 复制错误/被截断 | 从 App 当前界面重新复制完整 URI（`wifihid://...?psk=<64 hex>&bus=...`） |
| `cannot connect to 192.168.x.x:37650` / 超时 | 手机桥接服务未运行、手机与 PC 不同网段、AP 隔离、端口被改 | App 点“启动服务”确认“运行中”；`ping` 手机 IP；确认同一 Wi-Fi；检查端口设置 |
| `timed out waiting for AUTH_CHALLENGE` / 连接后立即被关闭 | 连到了非本协议的端口，或旧版 `uhid_daemon` 占用了端口且 PSK 不同 | 关闭 `adb shell` 中残留的 `uhid_daemon`；用 App 显示的端口 |
| `sender ping` 偶发 30~200 ms RTT 尖峰 | 本机 EMUI 设备在 Settings/输入法前台或长时间空闲后 Wi-Fi 省电/系统调度导致；协议 RTT 为 1 ms 分辨率 | 确认手机屏幕点亮时通常 2~10 ms；Phase 5 将在 `KeepAliveService` 中增加高性能 WifiLock 与 partial WakeLock 进行加固 |
| `capture` 提示 `no readable keyboard/mouse event devices under /dev/input`（Linux） | 当前用户无权读取 `/dev/input/event*` | 以 root 运行或把用户加入 `input` 组后重新登录 |
| `capture` 提示 `SetWindowsHookExW(WH_KEYBOARD_LL) failed` / Raw Input 注册失败 | 安全软件拦截全局钩子；或已在运行另一个捕获工具 | 关闭冲突软件；确认非远程会话/服务会话（需要交互式桌面） |
| 实体键盘能打字但手机无反应 / 只有部分键 | 焦点在手机软键盘而非输入框；超出 0x00..0x65 的键（媒体键、F13+、小键盘逗号）不转发；6KRO 超限 | 点一下手机上的输入框；查看 `--trace` 是否有对应 usage；同时按下的非修饰键 ≤6 个 |
| `capture` 期间按键“重复”或首字符丢失 | EMUI + 搜狗输入法首次接入虚拟键盘时重建输入视图（Phase 1 起已知） | 先接入预热一次；或在 App 已运行桥接服务的情况下再启动 `capture` |
| 手机输入法候选条显示英文单词而不是中文 | 搜狗处于英文模式（右下角“英”高亮） | 点“中/英”切到中文（9 键）后再输入；英文模式下候选栏仍会随物理键盘更新（nihao/Nicholas/inhale） |
| 鼠标移动到屏幕边缘后不再继续移动 | 本方案使用相对位移；手机指针到屏幕边缘后钳位属于 Android 指针行为（不会丢失计数，反方向移动立即恢复） | 正常现象；若需要更高灵敏度可调 `--mouse-scale` 或手机“指针速度”设置 |
| 滚轮方向与预期相反 | HID Wheel / AC Pan 正方向定义与宿主驱动差异 | 当前映射：Windows wheel `+120` → `wheel=+1`，`HWHEEL +120` → `hwheel=+1`；可在 `capture/windows.rs` 中取反后重新编译 |
| 冻结发送端后 3.x 秒就释放了（不足 5 秒） | 心跳每 2 秒一次，服务端超时从“最后一次 PING”起算 5 秒 | 正常；`phase4.ps1` 会给出 WARN 并记录实际时间，整个窗口始终 ≤ 5 秒（从最后 PING 起） |
| `--allow-injected` 没加时注入的键鼠不生效 | 钩子默认丢弃 `LLKHF_INJECTED` 事件以防自动化回环 | 自动化测试加 `--allow-injected`；真实硬件输入不需要 |
| `cargo` 下载依赖慢/失败 | 网络到 crates.io 不稳定 | 本机 `~/.cargo/config.toml` 已指向 rsproxy 稀疏镜像；也可用 `cargo build --release --offline`（依赖已缓存） |

## 7. 真机实测记录（2026-12-22）

环境：Windows 11 x64（Rust 1.95，`x86_64-pc-windows-msvc`）作为 Host Sender；HUAWEI BKL-AL20（Android 10 / API 29）运行 Shizuku UserService 桥接（`192.168.2.125:37650`）；同一 Wi-Fi。

| 项目 | 结果 | 证据 |
|---|---|---|
| 单元测试 `cargo test` | 通过 | `37 passed; 0 failed`（protocol 5、uri 5、hid 4、coalescer 10、keymap 10、client 1、main 2） |
| Release 构建 | 通过 | `sender\target\release\wifihid-sender.exe` 1,435,648 字节（`-C opt-level=3, lto=thin`） |
| Linux 后端类型检查 | 通过 | `cargo check --target x86_64-unknown-linux-gnu` 无错误无警告（未在 Linux 上运行） |
| URI 解析与鉴权（`ping`） | 通过 | 使用 App 界面 URI：`[sender] authenticated (HMAC-SHA256, 32-byte PSK, bus=virtual)`；6 次 PING `rtt=4.0,6.0,6.0,5.0,5.0,4.0 ms`，汇总 `avg=5.0ms min=4.0ms max=6.0ms`（另一次 8 次 `min=2.0 avg=4.3 max=8.0`） |
| 脚本 `test`（打字 ok + 鼠标 80px + PING） | 通过 | `[test] typed "ok"`、`mouse square 80 px sent`、`PING/PONG: n=7 last=3.0ms avg=3.1ms min=2.0ms max=4.0ms`、`[test] PASS`；Settings 搜索框 `EditText == "ok"`（截图 `tools\verify\.runtime\phase4_test_ok.png`） |
| `type` 大小写与符号 | 通过 | `--text "Ab-1"` → `EditText == "Ab-1"` |
| `capture` 键盘（LL 钩子） | 通过 | 注入扫描码 `31,17,23,1E,18` → trace：`usage 0x11/0x0c/0x0b/0x04/0x12` 各 down/up，`kbd_reports=10`；`EditText == "nihao"`；英文模式候选栏截图 `phase4_capture_ime.png`（`¹ nihao  ² Nicholas  ³ inhale`） |
| 中文输入法候选条 | 通过 | 切换搜狗中文 9 键后经 `capture` 注入 `nihao`：候选栏显示中文候选（扭扭捏捏…/拿你号，截图 `phase4_capture_cn_candidates.png`）；发送端仅发出 5 次按键（10 个报告） |
| `capture` 鼠标（Raw Input） | 通过 | 正方形 4 边 + 紧循环突发 40×`(50,-30)` + 纠正 `(-2000,+1200)` + 左键点击 + 滚轮 +1 + 横向滚轮 +1 + 后退 + 前进：汇总 `mouse_reports=15 button_changes=6 wheel_events=2 coalesced_moves=7`；trace 含 `mouse tick -> 00 9e 07 6e fb 00 00`（39 步合并为 dx=1950, dy=-1170 的单包）与全部按键立即报告；手机 `getevent -lt`（`/dev/input/event7`）`REL_X/REL_Y` 各 5 次、净和 0/0，`REL_WHEEL=1`、`REL_HWHEEL=1`，`BTN_MOUSE/BTN_SIDE/BTN_EXTRA` 各 DOWN/UP 顺序一致 |
| 鼠标合并器饱和与边界 | 通过（单元测试） | `coalescer::tests::saturates_int16_and_int8_ranges`（32767/-32767、127/-127）、`button_change_flushes_pending_motion_first_with_old_buttons`、`rapid_click_press_release_never_swallowed`、`still_mouse_does_not_keep_producing_reports` |
| 真实主机鼠标活动被捕获 | 观察到 | 其中一次运行期间主机上有真实鼠标移动/点击：`coalesced_moves=213 mouse_reports=169 button_changes=10`（trace 中为连续小幅 dx/dy 与左键 down/up），与注入事件一同被转发到手机；说明真实硬件输入路径工作正常 |
| 按住 `a` 强杀发送端 | 通过 | 杀前 `dumpsys input`：`Shizuku Virtual Keyboard` 设备存在且 `KeyDowns: 1 keys currently down`；`Stop-Process -Force` 后 0.9 秒内 `Shizuku Virtual` 设备数 0、无按键按下 |
| 按住 `a` 冻结发送端（心跳超时） | 通过 | 冻结前 `KeyDowns: 1`；`NtSuspendProcess` 后 3.5 秒（自冻结时刻；距最后一次 PING 约 5 秒）设备数 0、按键释放；App 界面“心跳超时”计数 +1（实测 1） |
| `phase4.ps1 -Serial <device>:5555 -SkipBuild` | 通过 | 全部检查 PASS，结尾 `[verify] PHASE 4 PASS: Rust Host Sender verified against the app-hosted bridge on <device>:5555` |

**实测注意点**

1. **RTT 尖峰**：多数测量为 2~10 ms；在 Settings/搜狗输入法前台或手机闲置一段时间后出现 30~200 ms 的偶发尖峰（`ping`/`hold`/`capture` 均可见，与发送端无关）。已在诊断中确认手机 `mWakefulness` 状态与 Wi-Fi 省电相关；计划在 Phase 5 为 `KeepAliveService` 增加 `WIFI_MODE_FULL_LOW_LATENCY` WifiLock 与 `PARTIAL_WAKE_LOCK` 并重新测量。
2. **心跳超时计时**：发送端每 2 秒 PING；冻结后释放时间为 3~5 秒（取决于冻结发生在心跳周期的哪个位置），始终满足“最后 PING 后 5 秒内释放”。
3. **中文候选条**：搜狗 9 键模式用物理按键组字时会在候选栏显示重复字母的组字串（输入法自身行为），发送端只发出 5 个按键（trace 已核对）；QWERTY 英文模式下 `EditText` 直接显示 `nihao`。

## 8. 本阶段硬性约束核对

| 红线 | Phase 4 落实 |
|---|---|
| 禁止跨进程传按键 | 发送端直接通过 TCP 与 UserService 进程内的 Native 服务通信，无 Binder/ADB 参与 |
| 禁止 Java/Kotlin 手拼 `uhid_event` | 发送端仅构造 8B 键盘 / 7B 鼠标 wire 报告（`hid.rs`），`uhid_event` 仍只在 `native/src/uhid_device.c` 中构造 |
| 双 `/dev/uhid` 独立开关 | `capture --no-keyboard` / `--no-mouse` 只置位对应 `DEV_CONFIG` 位；`test` 为 0x03；退出时 `DEV_CONFIG=0` |
| 强制消费内核回包 | 发送端 reader 任务持续解析 `PONG`/`KBD_LED` 并以 `[led]` 打印；`capture` 主循环 6 秒无 PONG 判定链路失效 |
| 防卡键强制复位 | 发送端正常退出：合并器 `release()` → 零报告 → `DEV_CONFIG=0` → 关闭；被强杀：服务端 EOF/RST 立即全零释放；被冻结：服务端 5 秒心跳超时全零释放（真机验证 0 卡键） |
| `TCP_NODELAY=1` | `TcpStream::set_nodelay(true)`（连接后立即设置） |
| HMAC-SHA256 鉴权 | `hmac::Hmac<Sha256>(PSK=32B, nonce=32B)` 挑战-应答，`AUTH_RESULT` 校验；PSK 不打印并在 Drop 时清零 |
| 鼠标 60~125Hz 合并 + 按键即时 Flush | `coalescer.rs` 100Hz 合并（`--mouse-hz` 可调 60..125）；`set_buttons` 先以旧按键状态 Flush 累积位移，再发零位移新按键报告；10 项单元测试 + 真机 trace/getevent 验证 |
