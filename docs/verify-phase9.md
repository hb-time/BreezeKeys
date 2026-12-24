# Phase 9 — Windows / Linux 桌面目标端（系统托盘 + 配对二维码 + 驱动）

> 目标（用户原话要点）：为 **Windows** 与 **Linux** 做「软件 + 键盘驱动」桌面目标端：显示**系统托盘**（方便确认是否已连接等状态），支持**二维码配对**（展示 `wifihid://…` 配对 URI 供控制终端/手机扫码），并把桌面目标（Windows 驱动 / Linux 驱动）与**现有 Android App** 集齐；Android 端本阶段**沿用现有 `com.codingme.wifihid` App**，后续再优化。
>
> 交付形态：
> - **Windows 可执行文件 `wifihid-target.exe`（推荐，双击即用）**：GUI 子系统（无控制台黑窗），启动后直接驻留系统托盘；首次运行自动生成并持久化 PSK（`%LOCALAPPDATA%\WiFiHID\pc_target.psk`），再次双击不会重复启动服务，而是唤出已运行实例的配对二维码窗口；日志写入 `%LOCALAPPDATA%\WiFiHID\wifihid-target.log`。
> - **通用 `wifihid-sender.exe serve`**：CLI 方式（带 `--psk-hex/--psk-file`），同样启动托盘；`--no-tray` 退化为纯控制台，`--qr` 在控制台打印二维码。Linux 端使用该入口（`wifihid-target` 在 Linux 上也能编译：同样的托盘/服务逻辑，但需要图形会话的 session D-Bus，无 `--no-tray` 参数，headless 请用 `wifihid-sender serve --no-tray`）。
>
> 驱动：**Windows** 托盘 + GDI 配对二维码窗口 + `SendInput` 注入；**Linux** 纯 Rust D-Bus StatusNotifierItem / dbusmenu 托盘 + `/dev/uinput` 虚拟键鼠驱动。
>
> 验证环境：Windows 11 x64（本机 200% DPI，WLAN `192.168.2.204`）/ WSL2 Debian 13（内核 6.6.87.2，Rust 1.98）/ ESP32-C3 实体板（`192.168.2.244`）；2026-12-23。

> 命名：产品现名 **BreezeKeys**；本记录写于更名前，截图/历史日志中的“WiFiHID”为当时名称；技术标识 `wifihid` 未变。

## 1. 交付物

| 交付物 | 位置 | 说明 |
|---|---|---|
| 共享目标状态 / 托盘抽象 / 二维码 / 图标 | `sender/src/target/{mod,qr,icon}.rs` | `TargetStatus`、`SessionInfo`、`TargetShared`（会话生命周期、watch 关闭信号、LAN 地址修正、托盘 tooltip）、`TargetUi` trait、`start_platform_ui()`；`qrcode` 生成 QR 矩阵（终端半块字符 / SVG / GDI 绘制）、纯代码托盘图标（HB 橙色圆角底 + 白色键盘 + 炭黑按键 + 橙色/绿色状态点） |
| Windows 托盘 + 二维码窗口 | `sender/src/target/win_tray.rs` | 纯 `windows-sys` 0.59（无 GUI 框架）：`Shell_NotifyIconW` 托盘、`TrackPopupMenuEx` 右键菜单、GDI 绘制二维码窗口、剪贴板复制、DPI 感知 |
| Linux 托盘 | `sender/src/target/linux_tray.rs` | 纯 Rust `zbus` 4（`tokio` feature，不依赖 GTK/Qt）：`org.kde.StatusNotifierItem` + `com.canonical.dbusmenu`，向 `org.kde.StatusNotifierWatcher` 注册；`Status` 恒为 `Active`、`Menu` 按规范导出为对象路径 `o`；品牌原图 `IconPixmap`（6 档）+ 安装后的 `IconName`；菜单状态行/二维码/复制 URI/打开状态日志/退出；状态变化发 `NewTitle/NewIcon/NewToolTip/NewStatus/LayoutUpdated` |
| Linux 虚拟键鼠驱动 | `sender/src/uinput.rs` + `keymap.rs::usage_to_evdev` | `/dev/uinput` 虚拟键盘+鼠标设备（`BreezeKeys Virtual Input`），按键差分 EV_KEY、500 ms/33 ms typematic 重复泵、125 Hz（8 ms）指针平滑泵、按键/滚轮即时；Drop 释放全部按键/按钮并 `UI_DEV_DESTROY` |
| 目标端服务端改造 | `sender/src/receiver.rs`、`src/main.rs` | `serve` 增加 `--no-tray` / `--qr`；`TargetShared` 实时更新；接受连接时用 `stream.local_addr()` 修正配对 LAN IP；会话并发处理（不再阻塞 accept/退出）；Ctrl+C 与托盘「退出」优雅关闭 |
| 双击托盘可执行文件（Windows / Linux） | `sender/src/bin/wifihid-target.rs`（`[[bin]] wifihid-target`，`src/lib.rs` 共享库） | Windows：`#![windows_subsystem = "windows"]`（PE subsystem=2，无控制台窗口）；Linux：同源码，`dup2` 重定向 stdout/stderr。零参数启动：默认名称 `COMPUTERNAME`/`HOSTNAME`、端口 37650、状态目录 `%LOCALAPPDATA%\WiFiHID` 或 `$XDG_STATE_HOME/wifihid`（默认 `~/.local/state/wifihid`）；首次生成 `<state>/pc_target.psk`，之后复用同一 PSK（URI 稳定）；日志 `<state>/wifihid-target.log`；**单实例**——Windows 命名互斥量 `Local\WiFiHID-Target-Tray-v1` + `PostMessage(WM_APP+3)`，Linux 抽象 UNIX 套接字 `wifihid-target-tray-v1-<uid>` + `open-qr` 请求，重复启动都退出 0 并打开既有实例二维码；致命错误弹窗（Windows `MessageBoxW`，Linux `zenity/kdialog/xmessage`）；`--console`（Linux）改为终端日志；Windows 产物 **955,904 B** |
| Linux 桌面安装包 | `packaging/linux/{install.sh,uninstall.sh,wifihid-target.desktop.in,wifihid-target.png,60-uinput-wifihid.rules}` | `install.sh` 安装 `~/.local/bin/wifihid-target`、应用菜单 `.desktop`（绝对 `Exec`/`TryExec`）、hicolor 512×512 PNG 图标；可选 `--autostart`（`~/.config/autostart`）、`--shortcut`（桌面启动器 + `gio` trusted）；root/sudo 时装 `/etc/udev/rules.d/60-uinput-wifihid.rules` 并把用户加入 `input` 组（`--no-udev` 跳过）。`uninstall.sh` 移除上述文件，默认保留 PSK/日志，`--purge` 一并删除 |
| Debian 安装包 | `packaging/linux/build-deb.sh` + `packaging/linux/deb/` | 生成 `dist/breezekeys-target_<version>_<arch>.deb`：`/usr/bin/wifihid-target`、`/usr/share/applications/breezekeys-target.desktop`（应用菜单启动器）、hicolor 图标、`/etc/udev/rules.d/60-uinput-wifihid.rules`（conffile）、`/usr/share/doc/…`；`postinst` 加载 `uinput` + 重载 udev + 把 `SUDO_USER`/`PKEXEC_UID` 加入 `input` 组；`--version v0.9.0-rc.3` 规范化为 `0.9.0~rc.3`；CI/Release 均构建该包 |
| 单元 / 集成测试 | `sender/src/**` 内单测、`sender/tests/linux_tray.rs`、`sender/tests/linux_uinput.rs` | Windows 53 个单测（51 库 + 2 CLI）；Linux 65 个单测（63 库 + 2 CLI，含品牌图标/状态点、菜单布局/`AboutToShow`、图标主题解析与 `--no-inject` 计数）+ `linux_uinput` 2 项 + `linux_tray` 1 项（私有 D-Bus 真实进程；`input` 组即可，无需 root） |
| 自动验证脚本 | `tools/verify/phase9_win.ps1`、`tools/verify/DecodeQr.java`、`tools/verify/phase9_linux.sh`、`tools/verify/phase9_linux_desktop.sh` | Windows：22 项 PASS（`wifihid-target.exe` GUI 子系统/`--help` 早期退出/PSK 自动生成与复用/单实例唤出 QR/托盘窗口与图标矩形/二维码窗口截图/ZXing 解码/剪贴板/本地客户端鉴权/托盘状态/退出清理 + CLI `serve` 托盘）；Linux：WSL root 一键跑全部测试 + release 构建；Linux 桌面安装包 + `.deb`：85 项 PASS（语法/安装文件/desktop-file-validate/`--help`/日志落盘/PSK/单实例/SIGTERM+SIGINT/PSK 复用/卸载/`--purge`/deb control+conffiles+payload+非 root postinst） |
| 证据截图 | `tools/verify/.runtime/p9_win_qr_window.png` | Windows 托盘「显示配对二维码」真实窗口（`PrintWindow` 960×1400，200% DPI 原生渲染）；ZXing 3.5.3 解码结果与目标 URI 完全一致 |
| 构建产物（本机） | `sender/target/release/wifihid-target.exe`（**955,904 B**，双击托盘 exe）、`sender/target/release/wifihid-sender.exe`（**1,868,800 B**，CLI + `serve`）；WSL `release/wifihid-sender`（**3,971,888 B**）、`release/wifihid-target`（**3,319,656 B**） | `cargo build --release`（产物在 `.gitignore` 内，按 §3 命令可重建） |

新增 Rust 依赖：`qrcode 0.14`（`default-features = false`，纯 Rust 编码）、`if-addrs 0.13`（跨平台枚举本机 IPv4）、`zbus 4`（仅 Linux，`default-features = false, features = ["tokio"]`）、dev-dependency `futures-util 0.3`。

## 2. 功能与交互

### 2.1 托盘状态（Windows / Linux 一致）

| 状态 | 图标 | Tooltip / Title | Linux 菜单首行 |
|---|---|---|---|
| 等待连接（监听中；已有配对密钥时为「已配对 · 等待连接」） | 橙色状态点（`#FF8000`） | `BreezeKeys <name> · 监听 <ip>:<port> · 已配对 · 等待连接（右键可查看二维码）`（从未配对时 `… · 等待连接 · 右键显示配对二维码`） | `状态：已配对 · 等待连接 · 监听 <ip>:<port>` |
| 已连接（明文/加密、待配置/键盘/鼠标/键盘+鼠标） | 绿色状态点（`#10B981`） | `BreezeKeys <name> · 已连接 <peer> · ChaCha20 加密 · 键盘+鼠标`（多个会话追加 `等N个会话`；未协商加密时显示 `明文（未加密）`） | `状态：已连接 <peer> · ChaCha20 加密 · 键盘+鼠标`（多会话追加 `等N个会话`） |

- 状态由 `receiver.rs` 的会话生命周期直接驱动：`session_begin`（TCP 接入）→ `session_update(encrypted)`（`CRYPTO_ACCEPT` 后切到 ChaCha20-Poly1305）→ `session_update(kbd/mouse)`（`DEV_CONFIG`）→ 每 ~2 s 统计 `session_counters`（仅计数，不改变 tooltip 文本，避免无效刷新）→ `session_end`（断开原因写入 `last_event`）。
- `TargetStatus.sessions` 支持**多会话**（ESP32-C3 + 手机/本地客户端同时在线）；`psk_fingerprint` 只显示 `00010203…1e1f` 掩码。

### 2.2 配对二维码

- 二维码载荷固定为：
  `wifihid://<LAN-IP>:<port>/?psk=<64 hex>&bus=virtual&enc=1`
  与 `HostUri` / ESP `host_pair` / 控制 App 扫码/粘贴解析的 URI 完全一致（`target::qr::pairing_uri()`）。
- **Windows**：托盘双击 / 右键「显示配对二维码」/ `WM_APP+3` 打开 GDI 窗口：橙色顶条 + 标题「用 BreezeKeys 控制终端扫描二维码配对」+ 3 模块静区 QR + 自动换行的完整 URI（每行 48 字符）+ 提示；左键点击窗口复制 URI；右键托盘菜单「复制配对 URI」/「退出」。`WM_APP+4` 复制 URI，`WM_APP+5` 退出（供脚本/自动化调用，与菜单/双击/点击走同一处理函数）。
- **Linux**：SNI 左键 `Activate` / 菜单「显示配对二维码」→ 控制台打印终端半块字符二维码 + 完整 URI，写入 `$XDG_RUNTIME_DIR/wifihid-pairing-qr-<pid>.svg`（无 `XDG_RUNTIME_DIR` 用临时目录）并用 `xdg-open`（回退 `gio open`）打开；中键 `SecondaryActivate` / 菜单「复制配对 URI」→ 控制台打印 URI 并尝试 `wl-copy` / `xclip -selection clipboard` / `xsel --clipboard --input`；菜单「退出」→ 关闭目标端。
- 配对 URI 的 LAN IP 选择：`if-addrs` 枚举本机 IPv4 并按评分选网卡——命中 `vethernet/hyper-v/wsl/vmware/virtualbox/vbox/tun/tap/wireguard/tailscale/zerotier/docker/loopback/bluetooth/npcap` 关键词扣 50 分，`/30`、`/31`、`/32` 点对点链路（典型 VPN/TUN）扣 30 分，链路本地扣 100 分，RFC1918 加 20 分，`192.168/16` 再加 10 分、`10/8` 加 5 分。**并在每次接受 TCP 会话时用 `TcpStream::local_addr()` 的真实可达地址修正 IP 并重建 URI**；Windows 二维码窗口若已打开会自动刷新。

### 2.3 双击托盘程序 `wifihid-target`（Windows / Linux 推荐入口）

**Windows**：直接双击 `sender\target\release\wifihid-target.exe`（或放桌面快捷方式）即可，无需任何参数。
**Linux**：`packaging/linux/install.sh` 把同一程序装到 `~/.local/bin/` 并注册应用菜单项（§5.3），从菜单点「BreezeKeys 目标端」即可（等价于双击 `.desktop`）。

```text
wifihid-target [--port 37650] [--name <显示名>] [--psk-hex <64hex>]
               [--psk-file <path>] [--state-dir <dir>] [--log-file <path>]
               [--console] [--no-smooth] [-h|--help]
```

- 进程类型：Windows 为 `#![windows_subsystem = "windows"]`（PE subsystem=2，双击无控制台黑窗），`stdout/stderr` 由 `SetStdHandle` 重定向到日志文件；Linux 由 `dup2` 把 fd 1/2 指到同一日志文件（`.desktop` 启动没有终端，`println!` 同样落盘）。两平台 `println!` 全部进日志，`--console`（仅 Linux）改为打印到终端。
- 状态目录默认 `%LOCALAPPDATA%\WiFiHID`（Windows）/ `$XDG_STATE_HOME/wifihid` 或 `~/.local/state/wifihid`（Linux），`--state-dir` 可改：
  - `pc_target.psk`：首次运行**自动生成** 32 字节随机 PSK（64 hex）并保存，之后每次启动复用同一文件（配对 URI/二维码稳定，已配对的手机/ESP 无需重新配对）；删除该文件即轮换 PSK。
  - `wifihid-target.log`：追加写日志（`--- wifihid-target start (pid …, unix …) ---` 分界，含 URI、托盘状态变更、会话/鉴权/退出记录）。
- 名称默认 `COMPUTERNAME`/`HOSTNAME`（清理为字母数字/-/_/. 组成），端口默认 `37650`；`--psk-hex/--psk-file` 可显式指定 PSK（不写 `pc_target.psk`）。
- **单实例**：Windows 命名互斥量 `Local\WiFiHID-Target-Tray-v1` → `PostMessage(WM_APP_OPEN_QR)`；Linux 抽象 UNIX 套接字 `wifihid-target-tray-v1-<uid>` → 后来的进程写入 `open-qr`，已有实例的监听线程调用 `linux_tray::open_qr`（写 SVG + `xdg-open`）。两平台第二次启动都以退出码 0 结束并打开已运行实例的配对二维码（日志只保留首次启动条目）。
- 致命启动错误（端口被占用、托盘/D-Bus 失败）：Windows `MessageBoxW`，Linux 有图形会话时 `zenity`/`kdialog`/`xmessage`（无显示则仅写日志），退出码 1。
- 生命周期：常驻直到托盘退出（Windows 右键「退出」/ `WM_APP+5`；Linux 菜单「退出」）或 Linux 的 `SIGTERM`/`SIGINT`（托盘离开 + 接收循环停止 + uinput 设备销毁）；启动即注册托盘图标（橙色点=等待连接，绿色点=已连接）。

### 2.4 `serve` 命令行（`wifihid-sender.exe` 通用入口 / Linux 入口）

```text
wifihid-sender [--psk-hex <64hex> | --psk-file <file>] serve
  [--port 37650] [--name <显示名>] [--no-smooth] [--psk-out pc_target.psk]
  [--no-tray] [--qr]
```

- 未给 `--psk-hex/--psk-file` 时生成新的 32 字节随机 PSK 并写入 `--psk-out`（默认当前目录 `pc_target.psk`，与 Phase 7 行为一致）。
- `--no-tray`：纯控制台目标（仍支持 Wi-Fi/串口/UDP 发现 + TCP 服务）；`--qr`：启动时在控制台打印终端二维码（可与/不与托盘同用）。
- 退出：Windows 托盘菜单「退出」/ hook / Ctrl+C；Linux 托盘菜单「退出」/ Ctrl+C。退出会停止接收循环并释放已注入的按键（进程退出时 Tokio 丢弃会话任务，Windows `Injector::drop` 发送全键释放，Linux `Injector::drop` 释放键/按钮并销毁 uinput 设备）。
- 诊断钩子（Windows，仅用于自动化）：`WifiHidTargetWnd` 窗口类的隐藏托盘窗口标题 `BreezeKeys Tray <name>`；QR 窗口标题 `BreezeKeys 配对二维码 — <name>`。
- `src/lib.rs` 导出全部模块，`main.rs`（CLI）与 `bin/wifihid-target.rs`（托盘 exe）共用同一套 `receiver::run` / `target::*` 代码。

## 3. 构建与测试命令

```powershell
# Windows（PowerShell，本机 Rust 1.95 stable x86_64-pc-windows-msvc）
cd D:\Project\CodingMe\breezekeys\sender
cargo test                      # 53 个单测全部通过（51 库 + 2 CLI；Linux 为 61 个，多 uinput/linux_tray 平台单测）
cargo build --release           # target\release\wifihid-target.exe（955,904 B）+ wifihid-sender.exe（1,868,800 B）
.\tools\verify\phase9_win.ps1   # 22 PASS / 0 FAIL（托盘 exe：GUI 子系统/--help 早退/PSK 持久化/单实例唤出 QR/托盘/剪贴板/本地客户端/退出/复用 PSK + CLI serve）
```

```bash
# Linux（WSL2 Debian 13，Rust 1.98；集成测试需 root 以打开 /dev/uinput 与读 /dev/input/event*）
wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux.sh
# 等价手动步骤：
cd /mnt/d/Project/CodingMe/breezekeys/sender
export CARGO_HOME=~/.cargo RUSTUP_HOME=~/.rustup CARGO_TARGET_DIR=~/wifihid-target PATH=~/.cargo/bin:$PATH
cargo test                      # 62 单测（60 库 + 2 CLI）+ linux_tray 1 + linux_uinput 2 全部通过（root）
cargo build --release           # ~/wifihid-target/release/wifihid-sender（3,971,888 B）+ wifihid-target（3,319,656 B）
# 桌面安装包（install.sh/uninstall.sh/.desktop/单实例/日志落盘；--no-udev 不需要 root）：
wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux_desktop.sh
```

非 root 用户直接 `cargo test` 时：`linux_uinput_injects_real_keyboard_and_mouse_events` 打印 `SKIP ... needs root` 并返回（单测仍全部执行），而 `preflight_probe_reports_uinput_access` 会正常运行并断言探测错误带有 udev / `usermod -aG input` 修复提示；这是 WSL 默认用户 `<user>` 无法打开 `/dev/uinput`（`crw------- root root`）的限制，在真实 Linux 桌面按 §5.1 配置 udev 规则后普通用户可正常运行目标端。

启动探测（`receiver::run()` 里的 `preflight_input()`）：目标端在开始监听前只检查 `/dev/uinput` 是否可写（不创建设备，避免每次启动都在 input 树里注册并销毁一个幽灵键鼠）。不可写时直接退出并在托盘状态/日志/`zenity` 对话框中给出修复命令——否则表现是“握手成功（`authenticated`）后立刻断开”，控制器只会报 `connection closed by host during handshake`。

## 4. Windows 桌面目标端验证

### 4.1 运行方式

```powershell
# 推荐：直接双击，或用命令行无窗口启动（默认端口 37650、名称 COMPUTERNAME、状态目录 %LOCALAPPDATA%\WiFiHID）
D:\Project\CodingMe\breezekeys\sender\target\release\wifihid-target.exe
# 可选参数：--port 37650 --name PC-Target --psk-hex <64hex> --psk-file <path> --state-dir <dir> --log-file <path> --no-smooth
# 查看日志：
notepad "$env:LOCALAPPDATA\WiFiHID\wifihid-target.log"

# 等价 CLI 方式（带控制台，可 --no-tray / --qr）：
cd D:\Project\CodingMe\breezekeys\sender
.\target\release\wifihid-sender.exe --psk-file .\pc_target.psk serve --name PC-Target --port 37650
.\target\release\wifihid-sender.exe --psk-file .\pc_target.psk serve --no-tray --qr
```

- 托盘图标：橙色点 = 等待连接；绿色点 = 已连接。鼠标悬停显示 tooltip（名称/监听地址/会话数/加密/键鼠配置）；**双击**或**右键 →「显示配对二维码」**打开二维码窗口；**右键 →「复制配对 URI」**；**右键 →「退出」**。
- 首次运行若弹出 Windows 防火墙提示需允许「专用网络」入站（TCP 37650、UDP 37652），与 Phase 7 相同；本机已存在 `wifihid-target`/`wifihid-sender` 的 Program 放行规则。若本机防火墙有 Block 规则优先生效，首次被拦时在该提示里点「允许访问」。

### 4.2 自动验证结果（`tools/verify/phase9_win.ps1`，2026-12-23）

```text
== Part A: wifihid-target.exe (double-click tray exe) ==
PASS TRAY_EXE_GUI_SUBSYSTEM PE subsystem=2 (2=WINDOWS_GUI, no console window)
PASS CLI_EXE_CONSOLE_SUBSYSTEM PE subsystem=3 (3=WINDOWS_CUI)
PASS TRAY_WINDOW pid=372356 hwnd=0x1F0B30
PASS PSK_AUTO_GENERATED file=…\tools\verify\.runtime\p9_tray_state\pc_target.psk len=64
PASS TRAY_ICON_GETRECT hr=0x00000000 rect=2326,1798,2390,1894
PASS TARGET_LISTENING uri=wifihid://192.168.2.204:37650/?psk=dbec08d8…08cc&bus=virtual&enc=1
PASS URI_MATCHES_PSK_FILE host part=wifihid://192.168.2.204:37650/
PASS SINGLE_INSTANCE_OPENS_QR second pid=384472 exited=True code=0 qrVisible=True start_log_entries=1->1
PASS QR_WINDOW_VISIBLE title=BreezeKeys 配对二维码 — PC-Target
PASS QR_WINDOW_CAPTURE png=…\tools\verify\.runtime\p9_win_qr_window.png size=960x1400 nonblack_samples=20382
PASS QR_DECODE_MATCHES_URI decoded=wifihid://192.168.2.204:37650/?psk=dbec08d8…08cc&bus=virtual&enc=1
PASS CLIPBOARD_URI_MATCHES clipboard=wifihid://192.168.2.204:37650/?psk=dbec08d8…08cc&bus=virtual&enc=1
PASS CLIENT_URI_AUTH [sender] authenticated (HMAC-SHA256, 32-byte PSK, bus=virtual, transport=ChaCha20-Poly1305 encrypted records)
PASS TRAY_STATUS_CONNECTED log shows connected + ChaCha20 + keyboard+mouse
PASS TRAY_STATUS_AFTER_CLIENT_LEFT tray published a new status after session end
PASS QUIT_CLEAN_EXIT exited=True
PASS TRAY_REMOVED tray window gone
PASS PSK_REUSED_SAME_URI reused psk=True uri_matches_first_run=True
PASS SECOND_RUN_QUIT exited=True
== Part B: wifihid-sender.exe serve (CLI mode keeps tray) ==
PASS CLI_SERVE_TRAY_AND_LISTEN tray hr=0x00000000
PASS CLI_SERVE_QUIT exited=True
== Part C: wifihid-target.exe --help (early-exit CLI contract) ==
PASS TRAY_EXE_HELP_EXITS_0 exit=0 usage=True state_dir_flag=True
SUMMARY pass=22 fail=0
```

验证细节：

| 项目 | 实测证据 |
|---|---|
| 无控制台可执行文件 | 解析 PE 可选头 Subsystem：`wifihid-target.exe` = **2 (`IMAGE_SUBSYSTEM_WINDOWS_GUI`)**，`wifihid-sender.exe` = 3 (`WINDOWS_CUI`)；`Start-Process wifihid-target.exe` 后进程常驻且无控制台窗口 |
| PSK 持久化 | 首次零参数启动生成 `p9_tray_state\pc_target.psk`（64 hex）；日志 `generated new 32-byte PSK`，URI 中 `psk=` 与文件内容一致（`URI_MATCHES_PSK_FILE`）；再次启动日志 `reusing saved PSK`，文件内容不变且 URI 与首次一致（`PSK_REUSED_SAME_URI reused psk=True uri_matches_first_run=True`） |
| 托盘图标注册 | `Shell_NotifyIconGetRect({cbSize,hWnd=托盘窗口,uID=1})` 返回 `HRESULT 0x00000000`，rect `2326,1798,2390,1894`（200% DPI）；启动日志含 `[target] tray ready · double-click the tray icon …`；退出后托盘窗口消失（`TRAY_REMOVED`） |
| 单实例 | 第二次以相同 `--state-dir` 启动：新进程 `exited=True code=0`，既有托盘实例的 QR 窗口弹出（`qrVisible=True`），日志里 `wifihid-target start` 条数 `1->1`（未启动第二个服务） |
| DPI 感知 | 目标端启动日志 `[tray] DPI scale 2.00x, tray icon 32px`；`SetProcessDPIAware()` + `GetDeviceCaps(LOGPIXELSX)` 计算缩放，QR 窗口物理尺寸 **960×1400**，文字/QR 模块原生渲染清晰（修复前为非 DPI 感知，被系统位图缩放且 `PrintWindow` 只得到左上 480×700） |
| 二维码窗口截图 | `PrintWindow(hwnd, hdc, PW_RENDERFULLCONTENT=2)` 抓取整窗 960×1400，非黑采样 20,382 个（满幅渲染）；截图存 `tools/verify/.runtime/p9_win_qr_window.png` |
| 二维码可解码 | 用 **ZXing core 3.5.3**（Android 工程 Gradle 缓存内的 `core-3.5.3.jar`）+ JDK 17 运行 `tools/verify/DecodeQr.java`（自实现 `LuminanceSource`，不依赖 javase/bufferedimage 扩展）解码截图为 `QR_CODE`，文本与日志中的目标 URI **逐字符相等**（含 LAN IP `192.168.2.204`、端口 `37650`、64 位 PSK、`bus=virtual&enc=1`） |
| 剪贴板 | `WM_APP+4`（托盘菜单「复制配对 URI」同一处理函数）后 `Get-Clipboard -Raw` == 期望 URI |
| 本地客户端验证解码后的 URI | 使用**解码得到的 URI** 运行 `wifihid-sender --uri <uri> hold --seconds 2 --config 3 --ping-ms 400`：`[sender] authenticated (HMAC-SHA256, 32-byte PSK, bus=virtual, transport=ChaCha20-Poly1305 encrypted records)`；目标端日志出现会话状态迁移（见 §7） |
| 托盘状态更新 | 目标端日志（UTF-8）由 `[tray] status:` 输出 tooltip 变化：`未监听·启动中` → `监听 192.168.2.204:37650·等待配对` → `已连接 …·明文（未加密）·待配置` → `已连接 …·ChaCha20 加密·待配置` → `已连接 …·ChaCha20 加密·键盘+鼠标`（多会话时追加 `等2个会话`）→ 会话结束后的新状态行 |
| 退出 | 发送退出消息后在 5 s 内退出（`exited=True`），日志含 `[pc] shutdown requested; stopping target`（修复前有活跃会话时退出会被阻塞，见 §8 #3） |
| CLI `serve` 保持托盘 | Part B：`wifihid-sender.exe --psk-hex … serve` 仍注册托盘（`hr=0x00000000`）、监听并可通过托盘退出 |
| `--help` 早期退出 | Part C：`wifihid-target.exe --help` 退出码 0、stdout 含 `Usage: wifihid-target` 与 `--state-dir`；参数解析发生在日志重定向/单实例/托盘启动之前，因此不创建服务（`--bogus` 退出码 1） |

> 说明：本机当前会话为非交互桌面（`CopyFromScreen` 截屏全黑），因此无法直接截取任务栏托盘区域的真实像素或点击资源管理器右键菜单；托盘图标存在性由 `Shell_NotifyIconGetRect` 证实，状态由 tray 日志与 Linux 集成测试的 SNI 属性/信号断言双重验证，图标像素颜色由单元测试 `target::icon::tests::icon_has_tile_keyboard_and_status_dot` 验证（橙 `#FF8000` / 绿 `#10B981` 徽章，尺寸 16/22/32/48/64 均非空）。右键菜单/双击/点击与 hook 共用 `open_qr_window` / `copy_text_to_clipboard` / `quit_ui` 处理函数。

## 5. Linux 桌面目标端验证

### 5.1 运行方式与权限

```bash
cd breezekeys/sender
cargo build --release

# 推荐：安装为桌面程序（应用菜单项 + 图标；root/sudo 时装 /dev/uinput 规则）
bash ../packaging/linux/install.sh                    # 普通用户：会用 sudo 装 udev 规则/加 input 组
bash ../packaging/linux/install.sh --no-udev          # 只装用户级文件
bash ../packaging/linux/install.sh --autostart --shortcut   # 额外：登录自启 + 桌面启动器
# 之后从应用菜单点「BreezeKeys 目标端」（或 ~/.local/bin/wifihid-target）即可；
# 日志/PSK：~/.local/state/wifihid/{wifihid-target.log,pc_target.psk}；重复启动只会打开已有实例的二维码
# 卸载：bash ../packaging/linux/uninstall.sh            # 保留 PSK/日志
#       bash ../packaging/linux/uninstall.sh --purge    # 连 PSK/日志一起删（需重新配对）

# Debian/Ubuntu 包（应用菜单启动器 + 托盘图标 + /dev/uinput 规则；
# postinst 加载 uinput、重载 udev，并把执行 sudo apt 的用户加入 input 组）
bash ../packaging/linux/build-deb.sh --version v0.9.0-rc.3    # dist/breezekeys-target_0.9.0~rc.3_<arch>.deb
sudo apt install ../dist/breezekeys-target_0.9.0~rc.3_amd64.deb
# 重新登录（或 newgrp input）后启动；apt remove 保留 PSK/日志，apt purge 删 udev 规则

# 手动 / 开发者方式（CLI 入口，带控制台/终端二维码）
# 一次性：允许普通用户/input 组访问 /dev/uinput（install.sh 已自动处理）
echo 'KERNEL=="uinput", SUBSYSTEM=="misc", MODE="0660", GROUP="input"' | sudo tee /etc/udev/rules.d/60-uinput-wifihid.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
sudo modprobe uinput
sudo usermod -aG input "$USER"   # 重新登录生效
# 首次自动生成 pc_target.psk；之后 --psk-file pc_target.psk 复用（或用 --psk-hex <64hex>）
./target/release/wifihid-sender serve --name Linux-Target --port 37650
# 无桌面/无会话总线环境：控制台模式 + 终端二维码
./target/release/wifihid-sender --psk-file pc_target.psk serve --no-tray --qr
```

- 需要图形会话的 session D-Bus（`DBUS_SESSION_BUS_ADDRESS`）与 StatusNotifierWatcher 宿主：KDE Plasma 原生支持；GNOME 需安装 AppIndicator/KStatusNotifierItem 扩展；Xfce/Cinnamon 等需对应插件。没有 watcher 时程序不崩溃：打印 `WARN: StatusNotifierWatcher unavailable`，对象仍以 `org.kde.StatusNotifierItem-<pid>-1` 导出（可用 `busctl --user introspect` 查看）。
- 托盘交互：GNOME/AppIndicator 下左键单击等待双击超时后打开菜单、**双击**触发 `Activate` = 显示配对二维码；KDE Plasma 左键单击即 `Activate`；中键（`SecondaryActivate`）= 复制 URI（`wl-copy` → `xclip` → `xsel`，都不可用时在 stderr 提示并已把 URI 打印到 stdout）；菜单 = 状态行（禁用）、「显示配对二维码」、「复制配对 URI」、「打开状态/日志」、「退出」。图标为品牌原图（橙底懒猴 + HB 气球 + Wi-Fi）+ 右下角白环状态点（橙=等待配对，绿=已连接）。
- 虚拟设备 `BreezeKeys Virtual Input`（vendor `0x1209`、product `0x0001`、BUS_USB）：EV_KEY（键盘全部 0x04..0x65 usage + 修饰键 + 鼠标 BTN_LEFT/RIGHT/MIDDLE/SIDE/EXTRA）+ EV_REL（REL_X/REL_Y/REL_WHEEL/REL_HWHEEL）+ EV_SYN；不声明 `EV_REP`，长按由 500 ms/33 ms 软件重复泵以 `EV_KEY value=2` 发送；每个会话独立创建、会话结束/进程退出即 `UI_DEV_DESTROY`。
- 已知按键映射细节：USB HID usage `0x32`（Keyboard Non-US `#` and `~`，ISO 键盘）在既有 US evdev 表中无对应项，`usage_to_evdev` 回退为 `KEY_BACKSLASH (43)`（与 `0x31` 共用，属有意别名）；其余 0x04..0x65 与 0xE0..0xE7 全部唯一映射。

### 5.2 自动化验证结果（WSL2 root，`tools/verify/phase9_linux.sh`，2026-12-23）

```text
== cargo test (61 unit tests = 59 lib + 2 CLI, plus linux_tray + linux_uinput) ==
running 59 tests            # lib（含 51 项原单测 + target/qr/icon/linux_tray/uinput 单测）
test result: ok. 59 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out
running 2 tests             # wifihid-sender CLI（main.rs）
test result: ok. 2 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out
     Running tests/linux_tray.rs
[test] registered with watcher as org.kde.StatusNotifierItem-37151-1
[test] waiting state verified: title="BreezeKeys WSL-Target · 等待配对" status=Passive pixmaps=3 menu ids=[5, 1, 2, 3, 4]
[test] connected status line: 状态：已连接 192.168.2.204:47628 · ChaCha20 加密 · 键盘+鼠标
[test] uinput device: event0 (key caps words=5)
[test] disconnect handled: status=Passive, icon restored, signals=[… NewStatus(connected) … NewStatus(waiting for pairing) …]
[test] QR SVG verified: 45 modules, matrix equals QR encode of URI (117 bytes)
[test] menu events verified: copy URI + show QR (SVG recreated)
[test] quit from tray menu: target exited cleanly (exit status: 0)
test result: ok. 1 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 4.05s
     Running tests/linux_uinput.rs
[test] keyboard evdev events (10 total): [(1, 30, 1), (0, 0, 0), (1, 30, 0), (0, 0, 0), (1, 42, 1), (1, 30, 1), (0, 0, 0), (1, 42, 0), (1, 30, 0), (0, 0, 0)]
[test] REL_X=[11, 5, 13, 6, 3, 1, 1, -11, -16, -7, -3, -2, -1] REL_Y=[11, 16, 7, 3, 2, 1, -11, -5, -13, -6, -3, -1, -1] sum_abs=160
[test] uinput loopback OK: keyboard (incl. Shift+a→A) and mouse (REL + BTN_LEFT click) verified on real evdev node
test result: ok. 1 passed; 0 failed; 0 ignored; 0 measured
== cargo build --release ==
-rwxr-xr-x 2 root root 3971888 ~/wifihid-target/release/wifihid-sender
-rwxr-xr-x 2 root root 3319656 ~/wifihid-target/release/wifihid-target
PASS linux target verification (log: …/tools/verify/.runtime/p9_linux_verify.log)
```

#### 5.2.1 `tests/linux_tray.rs`（真实目标进程 + 私有 D-Bus + Mock Watcher）

测试启动 `dbus-daemon --session --print-address=1 --nofork`（临时地址，不污染真实会话总线）与 mock `org.kde.StatusNotifierWatcher`（记录 `RegisterStatusNotifierItem` 的服务名），以 `DBUS_SESSION_BUS_ADDRESS` 指向私有总线启动真实 `wifihid-sender serve --no-smooth`，再作为 D-Bus 客户端断言：

| 项目 | 实测结果 |
|---|---|
| Watcher 注册 | mock watcher 收到 `org.kde.StatusNotifierItem-<目标进程 pid>-1`（日志 `[tray] StatusNotifierItem registered …`） |
| 等待状态 SNI 属性 | `Category=ApplicationStatus`、`Id=wifihid-target`、`Status=Active`、`Menu=/MenuBar`（对象路径 `o`）、`ItemIsMenu=false`、`Title="BreezeKeys WSL-Target · 已配对 · 等待连接"`、`IconPixmap` 6 档（16/22/24/32/48/64，ARGB32-BE 网络字节序，长度 `w*h*4`）、`ToolTip=(iconName="", 6 pixmaps, title, "…<port>…")` |
| 等待状态菜单 | `/MenuBar` `GetLayout(0,-1,[])` revision=5：子项 id `[5(status),1(显示配对二维码),2(复制配对 URI),6(打开状态/日志),3(separator),4(退出)]`；status 行 `状态：已配对 · 等待连接 · 监听 <LAN IP>:<port>`；`recursion_depth=0` 不返回子项；`GetGroupProperties([4],["label"])` 正确按属性名过滤；`AboutToShow` 返回 `(b)` |
| 真实客户端 `hold` 接入 | 使用打印出的配对 URI 运行真实 `wifihid-sender --uri <uri> hold --seconds 3 --config 3 --ping-ms 250`；菜单 status 行变为 `状态：已连接 <peer>:<port> · ChaCha20 加密 · 键盘+鼠标`；SNI `Status="Active"`、`Title` 含「已连接」、`ToolTip` 含「已连接」「ChaCha20」 |
| 图标切换 | 等待图标含橙色 `#FF8000` → ARGB 字节 `FF FF 80 00`；连接图标含绿色 `#10B981` → `FF 10 B9 81`；断开后 `IconPixmap` 完全恢复为等待图标 |
| 信号 | 连接过程收到 `NewToolTip`、`LayoutUpdated(5..9,0)`、`NewTitle`、`NewIcon`、`NewStatus(connected)`；断开过程收到 `LayoutUpdated(…,0)`、`NewTitle`、`NewIcon`、`NewToolTip`、`NewStatus(waiting for pairing)` |
| uinput 设备生命周期 | 连接期间 `/sys/class/input/event0/device/name == "BreezeKeys Virtual Input"`，`capabilities/key` 5 个 word；`hold` 结束后设备节点消失 |
| 二维码（SNI `Activate`） | stdout 打印 `[tray] pairing URI: <uri>` 与终端二维码；写入 `$XDG_RUNTIME_DIR/wifihid-pairing-qr-<pid>.svg`；测试解析 SVG `<path d="M…h…v…z">` 为模块矩阵（45×45，module=8px，quiet=4），与 `qrcode::QrCode::new(uri)` 的矩阵**逐模块相等** |
| 菜单 Event | `Event(2,"clicked")`（复制 URI）→ stdout 打印 URI，WSL 无剪贴板工具时 stderr 提示 `no clipboard tool`；删除 SVG 后 `Event(1,"clicked")`（显示二维码）→ SVG 重新生成；`Event(4,"clicked")`（退出）→ 日志 `[tray] quit requested from tray menu`，目标进程以退出码 0 结束 |

#### 5.2.2 `tests/linux_uinput.rs`（真实 `/dev/uinput` → `/dev/input/event*` 回读）

以真实 `wifihid-sender serve --no-tray`（默认平滑开）+ 真实 `type`/`mouse` 客户端测试；测试线程在 `/sys/class/input/event*/device/name` 出现 `BreezeKeys Virtual Input` 时打开 `/dev/input/eventN` 非阻塞读取 24 字节 `input_event`，直至会话结束：

| 项目 | 实测事件（type, code, value）与结论 |
|---|---|
| 键盘 `type --text "aA"`（settle 700 ms，hold 30 ms，gap 30 ms） | 10 个事件：`(1,30,1) (0,0,0) (1,30,0) (0,0,0) (1,42,1) (1,30,1) (0,0,0) (1,42,0) (1,30,0) (0,0,0)` → KEY_A(30) 按下/抬起；Shift(42)+KEY_A 组合按下；随后 Shift、KEY_A 依次抬起，**每个报告后带 EV_SYN(0,0,0)**；会话结束设备销毁 |
| 鼠标 `mouse --side 40 --step-px 20 --step-ms 10 --click`（默认平滑泵） | 53 个事件：`REL_X=[11,5,13,6,3,1,1,-11,-16,-7,-3,-2,-1]`、`REL_Y=[11,16,7,3,2,1,-11,-5,-13,-6,-3,-1,-1]`（20 px 步进被 8 ms/55% 泵拆成多段脉冲，`sum_abs=160` = 正方形周长 4×40）；随后 `BTN_LEFT(272) 按下`、`(2,1,-1)` 剩余位移、`BTN_LEFT 抬起` → 按键/滚轮即时、位移平滑、点击完整；设备销毁 |
| 单元测试（fake `EventWriter`） | `hid_usage_to_evdev_table`（0x04..0x65 / 0xE0..0xE7 全覆盖，0x32 别名例外）、`keyboard_report_emits_diff_events_with_sync`、`mouse_report_emits_buttons_motion_and_wheel`、`releases_are_emitted_on_release_and_drop`、`typematic_repeat_fires_after_delay_and_stops_on_release`（500 ms 延迟后 ~650 ms 内 2–8 次 `(EV_KEY,14,2)` 重复，释放后 0 次） |

### 5.3 Linux 桌面安装包验证（`packaging/linux` + `tools/verify/phase9_linux_desktop.sh`，2026-12-23）

Linux 与 Windows 现在都能「双击即用」：`wifihid-target` 在 Linux 上也把日志写进状态目录、用单实例避免重复起服务，并由 `.desktop` 启动器从应用菜单/桌面打开。脚本依赖 `dbus-daemon`（私有会话总线）、`dpkg-deb` 与 `desktop-file-utils`（`desktop-file-validate`）；本机（三者均已安装、非 root 走 `--no-inject`）为 **98 PASS / 0 FAIL**（含 §5.4 的 `.deb` 与 §5.6 的降级/图标断言）。

| 安装路径 | 内容 / 行为 |
|---|---|
| `~/.local/bin/wifihid-target` | release 二进制（`install -m 755`，与 `cargo build --release` 产物字节相同） |
| `~/.local/share/applications/wifihid-target.desktop` | 应用菜单项：`Type=Application`、`Exec="/home/<user>/.local/bin/wifihid-target"`、`TryExec=<绝对路径>`、`Icon=wifihid-target`、`Terminal=false`、`StartupWMClass=wifihid-target`、`Categories=Utility;`、中英 `Name/Comment` |
| `~/.local/share/icons/hicolor/512x512/apps/wifihid-target.png` | 512×512 BreezeKeys 品牌原图（启动器 `Icon=wifihid-target`；源文件 `design/logo/breezekeys-mark.png`）；`gtk-update-icon-cache` / `update-desktop-database` 尽力刷新缓存 |
| `~/.local/share/icons/hicolor/<16..256>x<..>/apps/breezekeys-target[-connected].png` | `install.sh` 调用已安装二进制的 `--dump-icons` 生成的 16 个托盘主题图标（品牌原图 + 橙/绿状态点），供 SNI `IconName` 使用 |
| `~/.config/autostart/wifihid-target.desktop` | 仅 `--autostart`：登录后自动启动（与菜单项同内容，`X-GNOME-Autostart-enabled=true`） |
| `~/Desktop/wifihid-target.desktop` | 仅 `--shortcut`：桌面启动器（755 + `gio set metadata::trusted true`，GNOME 需 trusted 才允许点击） |
| `/etc/udev/rules.d/60-uinput-wifihid.rules` | 默认（root/sudo 时）：`MODE="0660", GROUP="input"`，随后 `usermod -aG input <user>` 并提示重新登录；`--no-udev` 跳过，非 root 且无 sudo 时打印手动命令 |

- 设计要点：`.desktop` 的 `Exec`/`TryExec` 用安装时的**绝对路径**（不依赖图形会话的 `PATH`，也避开 `%h` 等非标准字段）；`uninstall.sh` 默认只删程序/菜单/图标/自启/桌面文件，**保留** `~/.local/state/wifihid`（PSK + 日志），`--purge` 才删除并提示需要重新配对；`--keep-udev` 保留 udev 规则。安装脚本与卸载脚本都只做幂等文件操作，`bash -n` 语法检查通过。
- 验证脚本使用**假 HOME**（`tools/verify/.runtime/p9_linux_desktop/home`）、`--no-udev`、私有 `dbus-daemon` 与测试端口 37651，因此不触碰 `/etc`、真实会话总线或 37650：

```text
== install.sh ==
[install] …/home/.local/bin/wifihid-target
[install] …/home/.local/share/icons/hicolor/512x512/apps/wifihid-target.png
[install] …/home/.local/share/applications/wifihid-target.desktop
[check] desktop-file-validate: OK
[install] …/home/.config/autostart/wifihid-target.desktop
[install] …/home/Desktop/wifihid-target.desktop
PASS install.sh exited 0
PASS binary installed+executable (.local/bin/wifihid-target)
PASS installed binary is byte-identical to release build
PASS Exec is the absolute installed path
PASS TryExec is the absolute installed path
PASS Type/Icon/Name/Terminal/Categories keys present
PASS PNG icon installed
PASS --autostart entry installed (same content as menu entry)
PASS --shortcut desktop launcher installed (trusted/executable)
PASS desktop-file-validate: no errors
PASS desktop-file-validate: autostart entry valid
== CLI ==
PASS --help prints usage and exits 0
PASS --bogus exits 1 (fatal path)
== first launch ==
PASS private dbus-daemon up
PASS log redirected to $XDG_STATE_HOME/wifihid/wifihid-target.log and listening
PASS tray item exported (private bus has no watcher -> documented WARN path)
PASS auto-generated pc_target.psk (64 hex)
PASS pairing URI embeds the persisted PSK
PASS pairing URI declares bus=virtual&enc=1
== single instance ==
PASS second launch exited 0 (no second server)
PASS second launch reported the running instance
PASS first instance opened the pairing QR on request
PASS pairing QR SVG written for the running instance (8655 B)
PASS no second start marker in the log (single instance)
PASS exactly one wifihid-target process
PASS exactly one TCP listener on :37651
== SIGTERM ==
PASS SIGTERM: process ended within 10s
PASS SIGTERM exit code 0
PASS graceful shutdown logged (signal -> receiver stop)
== restart (PSK reuse) + SIGINT ==
PASS restart reuses the saved PSK
PASS restart advertises the same pairing URI
PASS SIGINT: process ended within 10s
PASS SIGINT exit code 0 + log line
PASS second run appended to the same log file
== installed tree ==
./.local/bin/wifihid-target
./.local/share/applications/wifihid-target.desktop
./.local/share/icons/hicolor/512x512/apps/wifihid-target.png
./.local/state/wifihid/{pc_target.psk,wifihid-target.log}
./.config/autostart/wifihid-target.desktop
./Desktop/wifihid-target.desktop
== uninstall.sh (keep state) ==
PASS removed: .local/bin/wifihid-target …（菜单/图标/自启/桌面同样移除）
PASS state dir kept (PSK + log survive uninstall)
== reinstall + uninstall.sh --purge ==
PASS state dir (PSK + logs) removed by --purge
PASS no wifihid-target process left

PASS linux desktop packaging verification (49 PASS / 0 FAIL)
```

- 单实例与日志的关键断言来自真实进程：第二次启动 `timeout 10 wifihid-target --port 37651` 退出码 0，stderr 打印 `another instance is already running; asked it to show the pairing QR`；随后首次实例日志出现 `[target] activation request from another launch; showing pairing QR` 与 `[tray] pairing URI: <URI>`，并在 `$XDG_RUNTIME_DIR` 生成 8.6 KB 的 `wifihid-pairing-qr-<pid>.svg`；日志中 `--- wifihid-target start` 始终只有 1 条，`pgrep -x wifihid-target` 为 1，`ss -ltn` 在 `:37651` 只有 1 个监听。
- 日志落盘由 `dup2(fd, 1)` / `dup2(fd, 2)` 完成：`--help` 与 `--bogus` 这类启动早期输出仍走终端（重定向发生在 `run_app` 解析参数之后），服务/托盘输出全部进 `wifihid-target.log`；`--console` 可切回终端调试。

### 5.4 Debian 安装包（`packaging/linux/build-deb.sh` + `packaging/linux/deb/`，2026-12-23）

`build-deb.sh` 把 release 二进制、应用菜单启动器、hicolor 图标、udev 规则和文档打成标准
`dpkg-deb` 包，供 `sudo apt install ./breezekeys-target_<ver>_<arch>.deb` 使用：

| 包内路径 | 说明 |
|---|---|
| `/usr/bin/wifihid-target` | 0755 release 二进制（与 `cargo build --release` 产物相同） |
| `/usr/share/applications/breezekeys-target.desktop` | 应用菜单启动器：`Exec=wifihid-target`、`TryExec=wifihid-target`、`Icon=wifihid-target`、`Terminal=false`、`Categories=Utility;`；`desktop-file-validate` 无错误 |
| `/usr/share/icons/hicolor/512x512/apps/wifihid-target.png` | 托盘/启动器图标（与 Windows 同一套 BreezeKeys 视觉） |
| `/etc/udev/rules.d/60-uinput-wifihid.rules` | **conffile**：`MODE="0660", GROUP="input"`；升级保留用户改动，`purge` 时删除并重载 udev |
| `/usr/share/doc/breezekeys-target/` | `copyright`、上游 `LICENSE`、`README.Debian`、`changelog.gz`、`CHANGELOG.md` |
| `DEBIAN/postinst` | root 分支：`modprobe uinput` → `udevadm control --reload-rules && udevadm trigger` → `usermod -aG input "$SUDO_USER"`（`PKEXEC_UID` 同理）并提示重新登录；非 root 分支只打印提示、退出 0（可被测试直接执行）；刷新 `update-desktop-database` / `gtk-update-icon-cache` |
| `DEBIAN/postrm` | 删除时刷新桌面/图标缓存；`purge` 时再次重载 udev |
| `DEBIAN/control` | `Package: breezekeys-target`、`Depends: libc6 (>= 2.39), libgcc-s1 (>= 4.2)`（由 `dpkg-shlibdeps` 从二进制推导，缺失该工具时退回无版本号依赖）、`Recommends: wl-clipboard \| xclip \| xsel, dbus`、`Section: utils`、`Installed-Size`、`Homepage` |
| `/usr/share/icons/hicolor/<16..256>x<..>/apps/breezekeys-target[-connected].png` | 构建时用暂存二进制 `--dump-icons` 生成的 16 个托盘主题图标（`Installed-Size` 约 4 MB） |
| `/usr/share/icons/hicolor/<16..256>x<..>/apps/breezekeys-target[-connected].png` | 构建时用暂存二进制 `--dump-icons` 生成的 16 个托盘主题图标；`installed-size` 约 4 MB |

- 版本规范化：`--version v0.9.0-rc.3` → deb `0.9.0~rc.3`（`~` 让 rc 排在正式版之前）；
  缺省取 `sender/Cargo.toml` 的 `version`；`--binary/--out/--no-build` 支持 CI 复用已构建产物。
- 与 `install.sh` 的分工：`install.sh` 是**用户级**安装（`~/.local`，无需 root，适合手动装）；
  `.deb` 是**系统级**安装（`/usr`，`sudo apt` 安装后 `postinst` 自动处理 `/dev/uinput` 权限与
  `input` 组），两者生成同样的菜单项/图标/单实例行为。两者都可卸载。
- 验证（`tools/verify/phase9_linux_desktop.sh`，非 root 可用）：`bash -n`/`sh -n`、`dpkg-deb -e`
  取 control 并逐字段断言、`conffiles` 含 udev 规则、`dpkg-deb -c` 路径与 0755 权限、`dpkg-deb -x`
  后包内二进制 `--help`、包内启动器 `desktop-file-validate`、非 root `postinst configure` 退出 0；
  流程合计 **98 PASS / 0 FAIL**（安装/单实例/信号/卸载/`--purge`/`.deb`/降级/图标像素断言）。
- `/dev/uinput` 不可写时目标端不再“握手成功后立刻断开”，而是启动即退出并给出修复命令；
  无权限环境下可用 `wifihid-target --console --no-inject` 只验证协议/托盘（报文计数、不注入）。

### 5.5 GNOME AppIndicator 右键菜单与品牌图标修复（2026-12-23）

真实环境：**Ubuntu GNOME 50.1 / Wayland**，`ubuntu-appindicators@ubuntu.com`（ACTIVE，watcher 由 gnome-shell 持有）。

| 现象 | 根因（扩展源码 / 日志证据） | 修复 |
|---|---|---|
| 右键托盘图标**没有任何菜单** | `org.kde.StatusNotifierItem.Menu` 被导出为 **`s`（字符串）**；扩展 XML 声明为 **`o`（对象路径）**。gnome-shell 日志：`Received property Menu with type s does not match expected type o in the expected interface` / `Trying to set property Menu of type s … expected interface the type is o`。`_proxy.Menu` 因此为空 → `_updateMenu()` 不创建 `DBusMenu.Client` → 从不调用 `GetLayout`（`dbus-monitor` 只看到 `GetAll` / 属性 `Get`，没有 `/MenuBar` 调用） | `Menu` 改为 `OwnedObjectPath`（签名 `o`，值 `/MenuBar`）；重启后 `dbus-monitor` 立即出现 gnome-shell → `/MenuBar` 的 `GetLayout` / `AboutToShow` / `GetGroupProperties` |
| 面板图标是**通用占位图**（`image-loading-symbolic`），不是品牌图 | 等待配对时 `Status=Passive`；扩展 `IndicatorStatusIcon._updateStatus()` 把 `visible = status !== PASSIVE`，`AppIndicatorsIconActor._updateIcon()` 也在 PASSIVE 时直接返回 → 图标沿用初始化时的 `fallbackIconName` | `Status` 恒为 `Active`（状态由图标状态点 / tooltip / 菜单状态行表达）；图标改为品牌原图渲染 |
| 菜单打开时不刷新动态状态 | `AboutToShow` 返回 `ai`（空数组），扩展按规范只接受 `(b)` / `()`；`NewStatus` 还带了字符串参数 | `AboutToShow → true`（签名 `b`），`NewStatus` 无参 |
| 菜单首行状态在菜单已构建后不再变化（用户复验：已连接却仍显示旧状态） | GNOME 的 `DBusMenu.Client._doLayoutUpdate()` 只对**新建**菜单项拉取 label；收到 `LayoutUpdated` 时只重读 `type/children-display`，已存在项的 label 不刷新（`_requestProperties` 仅在 `!newMenuItem` 分支调用） | 状态行文本变化时额外发送 dbusmenu 规范信号 **`ItemsPropertiesUpdated`**（item 5 的 `label/enabled/visible`）；实测重启后捕获 3 次 `ItemsPropertiesUpdated(5)`，携带 `状态：已连接 192.168.2.244:… · 明文 · 待配置`，随后继续更新为 ChaCha20/键盘+鼠标 |
| 已配对后空闲时菜单仍显示「等待配对」（用户反馈：实际已配对） | 「等待配对」描述的是“还没配对”，但配对是一次性动作；ESP 断线重连的空隙里就显示成未配对，看起来像配对丢失 | 文案改为 **「已配对 · 等待连接」**（从未配对时「等待连接」）；`TargetStatus.paired` 由「复用了保存的 PSK / 显式给 key」或「本次至少一次 `AUTH_OK`」置位，`receiver` 在鉴权成功后调用 `set_paired(true)` |
| 图标不是 BreezeKeys 品牌 | 旧图标是程序绘制“橙块+键盘”（`docs/assets/breezekeys-tray-icon-legacy-waiting-48.png`），与启动器 `design/logo/breezekeys-mark.png` 不一致 | `icon.rs` 内嵌该 PNG（`png` crate 解码、面积平均缩放、圆角遮罩、白环+橙/绿状态点），导出 16/22/24/32/48/64 六档 `IconPixmap`；`--dump-icons` 生成同像素的 `hicolor` 主题图标，`IconName` 在已安装时优先使用。前后对照（图标级）：`…-legacy-waiting-48.png` → `…-icon-waiting-48.png`，连接态 `…-legacy-connected-48.png` → `…-icon-connected-48.png` |

实测证据（本机真实会话，ESP32-C3 同时在线）：

```text
# 修复后的 SNI 属性（busctl --user introspect …）
.Status   property s  "Active"
.Menu     property o  "/MenuBar"
.IconName property s  "breezekeys-target-connected"   ← 主题图标已安装
IconPixmap sizes = [(16,16,1024),(22,22,1936),(24,24,2304),(32,32,4096),(48,48,9216),(64,64,16384)]
menu revision = 11 root children = [5, 1, 2, 6, 3, 4]
  item 5: label='状态：已连接 192.168.2.244:59609 · ChaCha20 加密 · 键盘+鼠标' enabled=False
  item 1: label='显示配对二维码'
  item 2: label='复制配对 URI'
  item 6: label='打开状态/日志（监听地址、连接、错误）'
  item 3: type=separator
  item 4: label='退出'
AboutToShow reply = (True,)          ← 签名 (b)

# gnome-shell 在注册后立即读取菜单（dbus-monitor --session）
method call sender=:1.25 -> destination=:1.200 path=/MenuBar; interface=com.canonical.dbusmenu; member=GetLayout
method call … member=AboutToShow
method call … member=GetLayout
method call … member=GetGroupProperties
```

图标渲染（`--dump-icons` 产物，48 px）：橙底原图 + 右下白环；等待=橙点、连接=绿点。启动器 `wifihid-target.png`（512 px）保持同一原图。

**真实 GNOME 菜单截图（用户用 Print 键截取，菜单保持打开）**：`docs/assets/breezekeys-tray-gnome-menu.png` —— 首行只读状态为「已连接 192.168.2.244:60593 · ChaCha20 加密 · 键盘+鼠标」，随后是「显示配对二维码」「复制配对 URI」「打开状态/日志（监听地址、连接、错误）」、分隔线与「退出」，与上面的 `GetLayout` 结构逐项一致。

> **KDE 未验证（用户决定跳过）**：本机未安装 KDE Plasma（安装 `plasma-desktop`/`plasma-workspace`/`kwin-x11` + Xvfb 需要 root，本轮按用户要求不做），**没有真实 KDE 面板右键/点击/截图**。作为替代，`Menu` 类型（`o`，KDE 的 XML 同样如此声明）、`AboutToShow`（`b`）、`IconPixmap`/`IconName`、`Menu`/`ItemIsMenu`、菜单 item `type=standard/separator` 均按 KDE StatusNotifierItem + dbusmenu 规范导出，并由 `tests/linux_tray.rs`（Mock `StatusNotifierWatcher` + 真实 D-Bus 客户端）逐项断言；若后续需要 KDE 实机结论，按 §10 的 KDE 步骤执行即可。

### 5.6 降级体验与状态指示实测（2026-12-23 补测）

| 场景 | 实测结果 |
|---|---|
| **无会话总线**（`DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/<不存在的 socket>`，旧实现会直接退出） | `[target] WARN: system tray unavailable (connect to session D-Bus: …); continuing without a tray`；随后继续 `listening on 0.0.0.0:37664`。**默认（日志）模式只写 `[target] tray unavailable: pairing endpoint <ip>:<port>` + 提示，不写 URI/PSK**；只有 `--console` 才在终端打印完整 `pairing URI (no tray): wifihid://…psk=<hex>` 与终端二维码（终端输出不落日志）。验收脚本 9 项 PASS |
| **有总线但无 StatusNotifierWatcher**（GNOME 扩展被禁用/未安装、无托盘宿主） | `[tray] WARN: StatusNotifierWatcher unavailable … tray item exported as org.kde.StatusNotifierItem-<pid>-1`；对象仍导出，直接查询可见 `Status=Active`、`Menu=/MenuBar(o)`、6 档 `IconPixmap`、菜单 6 项（`[5,1,2,6,3,4]`），`Event` 动作照常执行 |
| **连续点击（同一菜单项）** | `Event(1)`「显示配对二维码」连续 3 次：三次都执行、重写**同一** `wifihid-pairing-qr-<pid>.svg`（不会生成新文件/多窗口），目标端随后仍能响应 `GetLayout`（`tests/linux_tray.rs` 新增断言） |
| **安装后图标解析** | 真实安装环境 `Gtk.IconTheme.lookup_icon("breezekeys-target", 22)` → `/usr/share/icons/hicolor/22x22/apps/breezekeys-target.png`；`lookup_icon("breezekeys-target-connected", 32)` → `…/32x32/apps/breezekeys-target-connected.png`；`/usr/share/icons/hicolor/icon-theme.cache` 存在（postinst/`gtk-update-icon-cache` 刷新） |
| **图标状态切换（同一实例，真实 SNI 属性）** | 空闲：`Title=BreezeKeys PC · 已配对 · 等待连接`、`IconName=breezekeys-target`、橙色点；本地客户端 `hold` 接入时：`Title=… 已连接`、`IconName=breezekeys-target-connected`、绿色点，并收到 `NewTitle`/`NewIcon`/`NewStatus`；会话结束后恢复橙色点与「已配对 · 等待连接」（线上 pixmap 解码图：`docs/assets/breezekeys-tray-live-waiting-64.png` / `…-connected-64.png`） |

> 说明：真实 GNOME 菜单截图已由用户提供（`docs/assets/breezekeys-tray-gnome-menu.png`）；状态点的“橙→绿→橙”证据来自线上 `IconPixmap` 解码与 `IconName` 切换（仓库内留存）：
> `docs/assets/breezekeys-tray-live-waiting-64.png`（橙点）、
> `docs/assets/breezekeys-tray-live-connected-64.png`（绿点）、
> `docs/assets/breezekeys-tray-icon-waiting-48.png` / `…-connected-48.png`（`--dump-icons` 主题图标）、
> `docs/assets/breezekeys-tray-icon-waiting-22.png`（GNOME 面板 22 px 尺寸）。
> 面板像素截图受 Wayland 权限限制（`org.gnome.Shell.Screenshot` 返回 `AccessDenied`；`xdg-desktop-portal` 拒绝为后台进程弹授权框：`Only the focused app is allowed to show a system access dialog`；本机也无 `gnome-screenshot`/`grim`）。GNOME 面板上的菜单与两项动作由**用户本人**点击确认，并以 `dbus-monitor` 的 `Event(1)`/`Event(6)` 与应用日志交叉验证。

**Windows 不回归**：Linux 的「已配对 · 等待连接」文案走新增的 `TargetStatus::linux_tooltip()`；共用 `tooltip()`（Windows 托盘使用）保持原文「等待配对（右键显示二维码）」，`win_tray.rs`、Windows 图标与 Android/ESP 代码本轮未改动（但 Windows UI 未在本机复跑，见 §9）。

## 6. 真实 ESP32-C3 联调（Windows 目标端）

ESP32-C3 实体板（`192.168.2.244`，固件 Phase 8 的 `firmware.bin` 1,328,992 B，NVS 主机槽位 [1] = `PC-Target 192.168.2.204:37650`，PSK 与 PC 目标一致）与桌面目标联调；通过串口助手发送 `use 1` 触发 ESP 切换到 PC 目标（此前活动主机为 [0] BKL-AL20 手机桥接）。

Windows 目标端日志（`[pc]` + `[tray]` 同文件，UTF-8）：

```text
[pc] target PC-Target · PSK 00010203…1e1f · URI wifihid://192.168.2.204:37650/?psk=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f&bus=virtual&enc=1
[tray] DPI scale 2.00x, tray icon 32px
[tray] status: BreezeKeys PC-Target · 未监听 · 启动中…
[tray] Windows system tray icon active (right-click for pairing QR / URI)
[pc] wifihid PC target listening on 0.0.0.0:37650 (Wire Protocol v1, plaintext + ChaCha20-Poly1305)
[tray] status: BreezeKeys PC-Target · 监听 192.168.2.204:37650 · 等待配对（右键显示二维码）
[pc] client 192.168.2.244:52677 connected
[tray] status: BreezeKeys PC-Target · 已连接 192.168.2.244:52677 · 明文（未加密） · 待配置
[pc] client 192.168.2.244:52677 authenticated (HMAC-SHA256, 32-byte PSK)
[pc] client 192.168.2.244:52677 switched to encrypted transport (ChaCha20-Poly1305)
[tray] status: BreezeKeys PC-Target · 已连接 192.168.2.244:52677 · ChaCha20 加密 · 待配置
[pc] DEV_CONFIG keyboard=on mouse=on
[tray] status: BreezeKeys PC-Target · 已连接 192.168.2.244:52677 · ChaCha20 加密 · 键盘+鼠标
[tray] pairing URI copied to clipboard
[pc] client 192.168.2.204:53892 connected
[tray] status: BreezeKeys PC-Target · 已连接 192.168.2.244:52677 · ChaCha20 加密 · 键盘+鼠标 等2个会话
[pc] client 192.168.2.204:53892 authenticated (HMAC-SHA256, 32-byte PSK)
[pc] client 192.168.2.204:53892 switched to encrypted transport (ChaCha20-Poly1305)
[pc] DEV_CONFIG keyboard=on mouse=on
[pc] DEV_CONFIG keyboard=off mouse=off
[pc] session 192.168.2.204:53892 ended: "connection closed by peer" (pings=6, kbd_reports=1, mouse_reports=1)
[tray] status: BreezeKeys PC-Target · 已连接 192.168.2.244:52677 · ChaCha20 加密 · 键盘+鼠标
[pc] shutdown requested; stopping target
```

ESP 串口侧对应输出：

```text
[use] active host -> [1] PC-Target (connecting...)
[host] connected to [1] PC-Target (192.168.2.204:37650), transport=ChaCha20-Poly1305 encrypted records, DEV_CONFIG keyboard=on mouse=on
```

结论：

- 真实 ESP32-C3 用 NVS 中的 `PC-Target` 槽位（与二维码 URI 相同的 LAN IP/端口/PSK）连接桌面目标端，完成 HMAC-SHA256 鉴权、升级 ChaCha20-Poly1305 加密记录层、`DEV_CONFIG keyboard=on mouse=on`；托盘状态日志完整反映 `等待配对 → 明文待配置 → 加密待配置 → 加密键盘+鼠标 → 等2个会话 → 单会话` 的每次变化。
- 用**从二维码截图解码出的 URI** 启动本地 `wifihid-sender` 客户端（`hold`）：目标端日志显示第二个会话 `192.168.2.204:53892` 同样完成鉴权/加密/配置，tooltip 出现 `等2个会话`，客户端正常退出后回到单会话。
- 串口 `disconnect 1` 后 ESP 自动重连到新端口（旧会话日志 `session 192.168.2.244:52679 ended: "远程主机强迫关闭了一个现有的连接。 (os error 10054)"`，新会话 `192.168.2.244:54221` 立即建立并保持单会话 tooltip），说明断线重连与托盘计数更新正常。
- 联调结束后已通过串口 `use 0` 将 ESP 活动主机恢复为 `[0] BKL-AL20`（`connected … plaintext v1, DEV_CONFIG keyboard=on mouse=on`，RTT 83 ms），手机控制 App 数据已清除并回到桌面（见 §10）。
- 独立托盘 exe `wifihid-target.exe` 复测：ESP 活动主机为 `[1] PC-Target` 时自动重连到新启动的托盘 exe（`192.168.2.244:61959`，同样完成鉴权/加密/`DEV_CONFIG`），本地 `hold` 客户端接入出现 `等2个会话`、结束回到单会话，日志见 `tools/verify/.runtime/p9_target_esp_link.log`（§9 #9）。

## 7. 设计要点（实现位置）

- `target/mod.rs`：`TargetShared` 用 `Mutex<TargetStatus>` 保存状态；关闭信号改用 `tokio::sync::watch::Sender<bool>`（`send_replace(true)`，任意时刻可被接收循环和 Linux 托盘循环同时观察；原先 `Notify::notify_one()` 只唤醒一个等待者，且托盘未成为等待者时退出信号会丢失）；`TargetUi::refresh` 被 receiver 任意线程调用，各平台实现必须非阻塞（Windows：`PostMessageW(WM_APP_REFRESH)`；Linux：`watch::Sender::send`）。
- `target/win_tray.rs`：单个 UI 线程拥有全部 HWND/HICON/菜单；`WindowState` 通过 `GWLP_USERDATA` 挂到窗口；图标由 `CreateDIBSection`（BGRA8）+ 1bpp 掩码 → `CreateIconIndirect` 生成；`PrintWindow` 兼容由 WM_PAINT 全量重绘保证；`WM_NULL` 在 `TrackPopupMenuEx` 后清理菜单模态循环。
- `target/linux_tray.rs`：`zbus::connection::Builder::session()?.name(…).serve_at("/StatusNotifierItem", SniItem).serve_at("/MenuBar", MenuIface)?.build().await`；`#[zbus::interface]` 导出方法/属性（属性 `emits_changed_signal = "false"`，改为手动发 SNI 规范命名的 `NewTitle/NewToolTip/NewIcon/NewStatus` 与 `LayoutUpdated`）；`dbusmenu` 返回 `(revision, (id, a{sv}, av))`，子项用 `OwnedValue` 变体递归编码；`xdg-open` 子进程 `wait()` 放在后台线程，避免阻塞 D-Bus 处理；剪贴板同样在后台线程执行。
- `uinput.rs`：`Injector::with_writer(Box<dyn EventWriter + Send>, smooth)` 便于无设备单测；重复泵与平滑泵线程 8 ms 轮询；`Drop` 先 `stop=true` 并 join 两个泵线程，再发全键/全按钮释放 + EV_SYN，最后释放 `out` 触发 `UI_DEV_DESTROY`；`open()` 对 `/dev/uinput` 打不开时给出 root/udev 规则提示；`keyboard()` 对 8 字节全状态报告做按下/抬起差分（修饰键位图 0xE0..0xE7 + 6 键槽），重复对象为最新按下的非修饰键；`mouse()` 7 字节协议报告（buttons/dx/dy/wheel/hwheel）。
- `receiver.rs`：`handle_connection` 包裹 `session_begin/session_end`（记录断开原因）；`run()` 用 `tokio::spawn` 并发服务每个会话，使 `select!` 始终能观察 `shutdown_requested()`；接受连接时 `stream.local_addr()` 调 `update_lan_ip`。
- `main.rs`：`serve` 分支构造初始 `TargetStatus`（`sanitize_name`、`local_ipv4`、`initial_status`），启动平台 UI（失败仅告警并继续控制台模式），`--qr` 打印终端二维码，Ctrl+C 触发 `request_shutdown()`。
- `bin/wifihid-target.rs`：零参数托盘入口与 CLI 共用同一库。Windows：命名互斥量 `Local\WiFiHID-Target-Tray-v1`（`CreateMutexW` + `GetLastError()==ERROR_ALREADY_EXISTS`），第二个进程用 `EnumWindows` + 类名/标题匹配找到托盘窗口后 `PostMessageW(WM_APP_OPEN_QR)` 并退出 0；日志用 `SetStdHandle` 指向 `<state>/wifihid-target.log`。Linux：`SocketAddr::from_abstract_name("wifihid-target-tray-v1-<uid>")` + `UnixListener::bind_addr` 抽象套接字，已有实例存在时连接写入 `open-qr` 后退出 0；`spawn_activation_listener` 线程收到请求调用 `linux_tray::open_qr`；`redirect_stdio_to_log` 用 `libc::dup2` 把 fd 1/2 指到日志文件（`--console` 时跳过）；`tokio::signal::unix` 监听 `SIGTERM/SIGINT` → `request_shutdown()` → 等接收循环结束后离开托盘、销毁 uinput。参数错误/致命错误前（`--help`、未知选项）尚未重定向，仍打印到终端。
- `packaging/linux/install.sh`：纯 `install`/`printf` 文件操作；`.desktop` 由 `wifihid-target.desktop.in` 的 `@EXEC@`/`@TRYEXEC@` 占位符替换成安装后的绝对路径（`Exec` 加引号、`TryExec` 不加）；udev/`usermod` 只在 root 或带 tty 的 sudo 下执行，否则打印手动命令；`--shortcut` 用 `gio set metadata::trusted true` 让 GNOME 允许点击；`uninstall.sh` 默认保留状态目录，`--purge`/`--keep-udev` 控制额外删除。

## 8. 本轮发现并修复的问题

| # | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | 配对 URI 的 IP 变成 `172.19.0.1`（ESP/手机不可达），而不是 WLAN `192.168.2.204` | 旧 `local_ipv4()` 用 UDP connect `8.8.8.8:80` 取路由源地址；本机默认路由被 VPN/TUN 适配器（SSRDOG `172.19.0.1/30`）抢占 | 改用 `if-addrs` 枚举 + 评分（虚拟网卡关键词、`/30+` 点对点、链路本地降权；RFC1918/192.168 加权），并加 `TargetShared::update_lan_ip` 在 TCP 会话接入时用 `local_addr()` 精修 URI、刷新信号/二维码；单测 `lan_ipv4_scoring_prefers_wifi_over_vpn_and_wsl` |
| 2 | 以隐藏窗口（`Start-Process -WindowStyle Hidden`）启动目标端时，配对二维码窗口创建成功但 `IsWindowVisible == false`（不可见） | 进程 `STARTUPINFO.wShowWindow = SW_HIDE` 覆盖进程内**第一次** `ShowWindow` 的 `nCmdShow`；原代码创建时带 `WS_VISIBLE` 后第一次 `ShowWindow(SW_SHOWNORMAL)` 被强制隐藏 | 创建时不带 `WS_VISIBLE`；`ShowWindow(SW_SHOWNORMAL)` 后检查 `IsWindowVisible`，为 0 再调用一次 `ShowWindow`（第二次使用显式 nCmdShow） |
| 3 | 有活跃 ESP 会话时，从托盘「退出」/ hook 退出后进程不退出、托盘图标已消失（半退出状态） | `receiver::run` 的 `tokio::select!` 在 accept 分支内**内联 `await handle_connection(...)`**，长会话期间永远回不到 `select!` 去轮询 `shutdown_requested()` | accept 后 `tokio::spawn` 并发处理会话；实测退出后 1.5 s 内 `exited=True` 且日志含 `shutdown requested; stopping target` |
| 4 | 二维码窗口里 URI 单行被左右裁剪（只看到中间一段 PSK） | GDI `DrawTextW(DT_WORDBREAK)` 只在空格处换行，`wifihid://…` 无空格 | `wrap_uri()` 按 48 字符插入 `\r\n` 折成 3 行居中显示 |
| 5 | 200% DPI 下 QR 窗口被系统位图放大；`PrintWindow` 截图只有左上 480×700 有效、其余黑 | 进程 DPI 不感知，Windows 虚拟化坐标；GDI 按逻辑像素作画，而 `GetWindowRect` 返回物理像素 | 托盘线程起始调用 `SetProcessDPIAware()`，用 `GetDeviceCaps(LOGPIXELSX)/96` 求 `scale`，窗口尺寸/字体/条纹/QR/文本矩形全部按 `px(scale, …)` 缩放；托盘图标按 `GetSystemMetrics(SM_CXSMICON)` 渲染（本机 32 px）；截图满幅 960×1400 |
| 6 | Linux `usage_to_evdev(0x32)` 为 `None`，不满足「描述符范围 0x04..0x65 全覆盖」 | 既有 `evdev_to_action` 是 US 布局表，没有映射 ISO 专有 usage `0x32`（Non-US `#`/`~`） | `usage_to_evdev` 对 `0x32` 回退 `KEY_BACKSLASH(43)` 并注明有意别名；单测验证其余 usage 映射唯一 |
| 7 | 二维码/URI 在窗口或菜单刷新时可能显示旧 LAN IP | 初始启发式可能与真实可达地址不同 | 见 #1：会话接入时更新 `TargetShared`，Windows `update_tray` 检测 URI 变化后重建 `QrRender` 并 `InvalidateRect`；Linux 通过 `watch` 收到新状态发 `NewTitle/NewToolTip`/`LayoutUpdated` |
| 8 | 小问题：`let mut result = Ok(())` 警告、Linux-only `to_bgra/usage_to_scan` 死代码警告、Linux tray 首次赋值 `last` 警告 | 跨平台条件编译导致 | 改为延迟初始化 `let result: Result<()>;`、`#[cfg_attr(not(windows), allow(dead_code))]`、`let mut last = Some(initial)`；两平台 `cargo check/test` 0 警告 |
| 9 | 拆出双击托盘 exe 后，日志文件偶发出现半行交错（`[tray] status:` 与 `[pc] session … error` 粘在同一行） | 托盘 exe 用 `SetStdHandle` 把 `STD_OUTPUT_HANDLE`/`STD_ERROR_HANDLE` 指向同一日志文件句柄；`println!` 与 `eprintln!` 各自加锁独立写，且 Rust 行缓冲 stdout 在多线程下按行 flush，`eprintln!` 无缓冲会在行中断插入 | 托盘 exe 内所有会话日志统一走 `println!`（`receiver.rs` `handle_connection` 失败改 `println!("[pc] session {peer} error: …")`），`stderr` 仅启动早期严重错误使用；重跑后日志行完整（`p9_tray_state/wifihid-target.log`） |
| 10 | Linux 侧与 Windows 不对等：`.desktop`/菜单启动后没有日志可看；重复点击会起第二个目标端（端口占用/两个托盘图标）；没有安装/卸载入口 | Linux 版 `wifihid-target` 沿用 `serve` 的控制台路径（只 `println!` 到启动它的进程，`dup2` 未做），且只有 Windows 有命名互斥量 | 同一份 `bin/wifihid-target.rs` 增加 Linux 分支：`dup2` 重定向 fd 1/2 到 `<state>/wifihid-target.log`（`--console` 可关闭）、抽象 UNIX 套接字 `wifihid-target-tray-v1-<uid>` 单实例（第二实例写 `open-qr` 让首实例打开二维码）、`SIGTERM`/`SIGINT` 优雅退出、`zenity/kdialog/xmessage` 错误弹窗；新增 `packaging/linux/install.sh`/`uninstall.sh`/`.desktop`/SVG 图标/udev 规则，`tools/verify/phase9_linux_desktop.sh` 49 PASS |
| 11 | Linux 目标端配对完成、握手已通过（`authenticated`）后连接立刻被关闭，ESP/控制端只报 `connection closed by host during handshake` | `receiver` 在 `AUTH_OK` 之后才创建 `/dev/uinput` 注入器；本机 `/dev/uinput` 为 `crw------- root root` 且用户不在 `input` 组，`Injector::new` 失败即以 `?` 结束会话；ESP 此时正等 `CRYPTO_ACCEPT`，`recv()==0` 被报成“握手期间关闭” | 启动前 `uinput::probe()` 只以写方式探测 `/dev/uinput`（不创建设备），失败即退出并在日志/托盘/`zenity` 对话框给出 `install udev 规则 + usermod -aG input` 命令；会话内注入器失败写 `输入注入不可用…` 到托盘 `last_event`；ESP `wh_client.c` 区分 `AUTH_OK` 后的 EOF（`closed by host after authentication`）；新增 `--no-inject` 仅计数的诊断模式 |
| 12 | Linux 只有 copy/删除脚本，没有可 `apt` 安装的系统级包；启动器/托盘图标/udev 权限依赖手工步骤 | 缺少 deb 打包 | 新增 `packaging/linux/build-deb.sh` + `packaging/linux/deb/`（control/postinst/postrm/conffiles/README.Debian/copyright），`postinst` 自动 `modprobe uinput` + 重载 udev + 把 `SUDO_USER`/`PKEXEC_UID` 加入 `input` 组；CI 与 Release 均构建 `breezekeys-target_<ver>_amd64.deb`；`phase9_linux_desktop.sh` 增加 deb 断言（98 PASS） |
| 13 | GNOME 下右键托盘图标没有菜单（`dbus-monitor` 只有 `GetAll`/属性 `Get`，无 `/MenuBar` 调用） | `Menu` 属性导出为 `s`，SNI 接口声明为 `o`；gnome-shell 日志 `Received property Menu with type s does not match expected type o`，扩展因此把 `_proxy.Menu` 当作无效值，`_updateMenu()` 不创建 DBusMenu 客户端 | `Menu` 改为 `OwnedObjectPath`（`o`）；`AboutToShow` 改返回 `b`；重启后 gnome-shell 立即 `GetLayout`/`AboutToShow`/`GetGroupProperties`，菜单项与事件见 §5.5 |
| 14 | 等待配对时托盘图标是通用占位图（`image-loading-symbolic`），不是品牌图 | `Status=Passive` 时 `ubuntu-appindicators` 的 `_updateStatus()` 隐藏按钮、`_updateIcon()` 直接返回，图标停留在初始化 fallback；旧图标本身也是程序绘制“橙块+键盘”，与启动器原图不一致 | `Status` 恒为 `Active`；图标改为内嵌 `design/logo/breezekeys-mark.png` 渲染（圆角 + 白环 + 橙/绿状态点），6 档 `IconPixmap` + `--dump-icons` 生成 `hicolor` 主题图标供 `IconName` 使用；新增品牌/状态像素单测与安装后图标断言 |
| 15 | 菜单首行状态在菜单已构建后不再刷新（用户复验：已连接却显示旧状态） | GNOME AppIndicator 的 `DBusMenu.Client._doLayoutUpdate()` 只给**新建**菜单项 `_requestProperties()`；`LayoutUpdated` 只重读布局，已存在项的 label 保持首次值 | 状态行文本变化时发送 dbusmenu 规范信号 `ItemsPropertiesUpdated`（item 5 label/enabled/visible）；`tests/linux_tray.rs` 断言 `ItemsPropertiesUpdated(5)` 出现，实机 `dbus-monitor` 捕获到携带「状态：已连接 …」的更新，用户复验首行正确、两项菜单动作生效 |

## 9. 限制与未覆盖项

1. **Android 端**：按用户要求本阶段沿用现有 `com.codingme.wifihid` 桥接 App（无新增 Android 目标端/托盘/二维码改动）；Android 控制终端 `com.codingme.wifihid.control` 仍作为配对发起方。
2. **Windows 真实鼠标交互**：本机自动化会话处于非交互桌面（`CopyFromScreen` 全黑），无法用真实鼠标点击任务栏托盘图标/资源管理器右键菜单；已验证 `Shell_NotifyIconGetRect` 返回成功（图标存在）、托盘窗口/QR 窗口、同一处理函数对应的 hook、剪贴板、ZXing 解码、状态日志与退出清理。托盘右键菜单/双击/点击的 UI 手感与 Windows 11「隐藏的图标」溢出面板行为需在交互桌面上人工确认一次。
3. **Linux 真实桌面面板（GNOME 已验证 / KDE 未验证）**：GNOME 50.1（Wayland，ubuntu-appindicators）已由用户本人真实操作验证：右键菜单出现、首行状态随连接更新、`Event(1)`「显示配对二维码」与 `Event(6)`「打开状态/日志」均生效（`dbus-monitor` + 应用日志交叉验证）。**KDE Plasma 未安装、未实测（用户决定跳过）**；其规范兼容性由 KDE 同源 XML 对齐 + `tests/linux_tray.rs` 的 Mock `StatusNotifierWatcher`/D-Bus 客户端断言覆盖，复现步骤见 §10 末尾。真实 **菜单** 截图已由用户在真实 GNOME 会话中用 Print 键取得（`docs/assets/breezekeys-tray-gnome-menu.png`）；**面板图标像素**截图仍受 Wayland 权限限制（`org.gnome.Shell.Screenshot` `AccessDenied`；`xdg-desktop-portal` 拒绝后台进程弹授权框），以线上 `IconPixmap` 解码图（`docs/assets/breezekeys-tray-live-waiting-64.png` / `…-connected-64.png`）与主题图标 PNG 替代。
4. **Linux 图形会话注入**：uinput 回读在 WSL 内核真实 `/dev/input/event0` 上以 root 完成（键盘/平滑鼠标/点击/设备生命周期/typematic 单测），未在 X11/Wayland 合成器中验证光标/文本的实际呈现；uinput 属内核输入子系统，不依赖显示服务器，但桌面环境的输入设备热插拔识别（libinput 热添加）建议在目标发行版实测一次。
5. **Windows 注入**：`SendInput` 注入路径沿用 Phase 7 已验收实现（本轮仅改 `Injector::new()` 返回 `Result` 与并发会话处理），本轮未重复 BOW 实体键盘打字；真实 ESP 会话已完成 `DEV_CONFIG keyboard=on mouse=on`，本地客户端会话计数 `kbd_reports/mouse_reports` 正常。
6. **手机相机扫码**：二维码经离线 ZXing 解码验证等于 URI，且解码出的 URI 已被本地客户端成功用于鉴权/加密连接；控制 App 相机二维码扫描（`QrScanner`）与粘贴 URI 流程沿用 Phase 8 实现，本轮未用实体手机摄像头对准 PC 屏幕重测（Phase 8 已实测 URI 粘贴配对路径）。
7. **安全**：配对二维码/URI 以明文包含 32 字节 PSK（与现有 App 二维码、ESP `pair` 命令一致）；启动日志会打印完整配对 URI 与二维码 SVG 方便配对，注意日志/截图与 `%LOCALAPPDATA%\WiFiHID\pc_target.psk` 的保管（PSK 文件默认权限遵循系统默认，Linux 建议 `chmod 600`）。删除 `pc_target.psk` 即轮换 PSK（已配对设备需重新配对）。
8. **平台范围**：托盘实现仅覆盖 Windows 与 Linux；macOS 等其它平台运行 `serve` 需加 `--no-tray`（`start_platform_ui` 返回明确错误，主程序告警后继续控制台模式）。`wifihid-target` 在 Linux 上要求会话 D-Bus + StatusNotifierWatcher（缺失 watcher 仅 WARN，缺 D-Bus 直接失败），headless/服务器/WSL 请用 `wifihid-sender serve --no-tray`；Linux 桌面安装入口见 §5.3（用户级）与 §5.4（`.deb`），`--console` 用于终端调试，`SIGTERM`/`SIGINT` 会优雅退出。
9. **独立托盘 exe 的真机联调**：本轮用 `wifihid-target.exe --state-dir … --psk-hex …`（名称 `PC-Target`）连接真实 ESP32-C3：ESP 活动主机为 `[1] PC-Target` 时自动重连（日志 `client 192.168.2.244:61959 connected → authenticated → switched to encrypted transport → DEV_CONFIG keyboard=on mouse=on`，托盘 `监听…等待配对 → 已连接…ChaCha20 加密·键盘+鼠标`）；随后本地 `hold` 客户端接入出现 `等2个会话`、结束后回到单会话；日志保存为 `tools/verify/.runtime/p9_target_esp_link.log`（修复日志交错后版本，见 §8 #9；修复前含半行交错的日志保留为 `p9_target_esp_before_logfix.log`）。`--psk-hex` 显式指定 PSK 时不会写 `pc_target.psk`（首次无参数启动的自动生成/复用路径由 §4.2 Part A 覆盖）。

## 10. 清理与复现清单

- 已停止 Windows 目标端进程（`Get-Process wifihid-target,wifihid-sender` 0 个，37650 无监听）、WSL 测试子进程（`dbus-daemon`、`wifihid-sender` 无残留）。
- ESP32-C3 活动主机已恢复为 `[0] BKL-AL20`（§9）；控制 App 数据已清除（`pm clear com.codingme.wifihid.control`），手机回到桌面，Sogou 输入法保持默认，蓝牙保持开启。`%LOCALAPPDATA%\WiFiHID\pc_target.psk` 已写入测试 PSK `00010203…1e1f`（与 ESP NVS 槽位 [1] 一致，便于直接联调；不需要可删除该目录）。
- `tools/verify/.runtime/` 新增 `p9_win_qr_window.png`（保留作证据）、`p9_tray_state\`（托盘 exe 首次运行的 PSK/日志证据）、`p9_target_esp_link.log` / `p9_target_esp_before_logfix.log`（真实 ESP 联调日志，修复前/后）、`p9_win_cli_target.log`、`p9_linux_desktop.log`（Linux 桌面安装包 + `.deb` 98 PASS 证据）；`phase9_win.ps1` / `phase9_linux.sh` 的完整输出日志与 `qrdec/` 编译目录为可再生的运行时产物。
- Linux 桌面安装包验证使用假 HOME（`tools/verify/.runtime/p9_linux_desktop/home`）和私有 `dbus-daemon`，脚本退出时删除该假 HOME（其中的测试 PSK 不会残留）；`--no-udev` 保证不修改 `/etc`，因此不需要 root 也能复跑。
- 复测托盘 exe 日志修复后，ESP 活动主机已再次 `use 0` 切回 `[0] BKL-AL20`（`connected … transport=plaintext v1, DEV_CONFIG keyboard=on mouse=on`），`Get-Process wifihid-target,wifihid-sender` 为 0、37650 无监听。
- 复现顺序：
  1. `cd sender; cargo test; cargo build --release`
  2. Windows：`.\tools\verify\phase9_win.ps1`（22 PASS）
  3. Linux（WSL root）：`wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux.sh`
  4. Linux 桌面安装包：`wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux_desktop.sh`（98 PASS；先完成步骤 3 的 release 构建；非 root 时脚本自动加 `--no-inject`）
  5. 真实硬件：直接双击 `sender\target\release\wifihid-target.exe`（或用 `--state-dir`/`--name` 启动），在 ESP 串口执行 `use 1`（或控制 App 主机页扫描/粘贴二维码 URI 重新配对），查看 `%LOCALAPPDATA%\WiFiHID\wifihid-target.log` 的 `[tray] status:` 与 `Shell_NotifyIconGetRect`。

### KDE Plasma（本机未执行；用户决定跳过，可复现）

本机没有 KDE 会话，Plasma 安装需要 root，本轮按用户要求不做，因此 **KDE 面板的真机右键/点击/截图未验证**。在任意 Ubuntu/Debian 上可按下述步骤补齐（除第 1 步外均为用户级）：

1. 安装：`sudo apt-get install -y --no-install-recommends plasma-desktop plasma-workspace kwin-x11 xvfb xdotool scrot`
2. 启动一个独立会话（Xvfb + 私有 D-Bus，不切换当前桌面）：

```bash
dbus-run-session -- bash -c '
  Xvfb :99 -screen 0 1600x900x24 +extension GLX +render -nolisten tcp &
  export DISPLAY=:99 KDE_FULL_SESSION=true XDG_CURRENT_DESKTOP=KDE \
         QT_QPA_PLATFORM=xcb LIBGL_ALWAYS_SOFTWARE=1
  startplasma-x11 & sleep 12
  BIN=/usr/bin/wifihid-target
  "$BIN" --dump-icons "$HOME/.local/share/icons/hicolor"
  "$BIN" --console --port 37666 &
  sleep 4
  scrot -o /tmp/kde-panel.png
  # 右键托盘图标（坐标由截图确定）：
  # xdotool mousemove <x> <y> click 3; sleep 1; scrot -o /tmp/kde-menu.png
  sleep 3000
'
```

3. 断言（与 GNOME 同一套、同一份代码）：
   - `dbus-monitor --session "interface='com.canonical.dbusmenu'"` 在右键后出现 `GetLayout` / `AboutToShow` / `Event`；
   - 逐项点击：`Event(1)` 写 SVG 并调用 `xdg-open`；`Event(2)` 复制 URI（`wl-copy`/`xclip`/`xsel`）；`Event(6)` 打开日志；`Event(4)` 退出后进程结束且 `/sys/class/input/*/device/name` 中不再有 `BreezeKeys Virtual Input`；
   - 图标：空闲 `Status=Active`、`Menu=/MenuBar`（对象路径 `o`）、`IconName=breezekeys-target`（橙点）；连接后 `IconName=breezekeys-target-connected`（绿点）。
