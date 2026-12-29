<div align="center">

<img src="design/logo/breezekeys-mark.png" width="120" alt="BreezeKeys">

<h1 id="breezekeys">BreezeKeys</h1>

<p><strong>轻风键鼠 —— 让键盘和鼠标穿过 Wi-Fi。</strong><br>
Wireless keyboard &amp; mouse bridge for Android, Windows, Linux and ESP32-C3.</p>

<p>
  <a href="https://github.com/hb-time/BreezeKeys/actions/workflows/ci.yml"><img src="https://github.com/hb-time/BreezeKeys/actions/workflows/ci.yml/badge.svg?branch=main" alt="BreezeKeys CI"></a>
  <a href="https://github.com/hb-time/BreezeKeys/releases"><img src="https://img.shields.io/github/v/release/hb-time/BreezeKeys?include_prereleases&amp;label=release&amp;color=FF8000" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-FF8000.svg" alt="License: MIT"></a>
  <a href="sender/Cargo.toml"><img src="https://img.shields.io/badge/Rust-1.95%2B-1E1E24?logo=rust&amp;logoColor=white" alt="Rust 1.95+"></a>
</p>

<p>
  <img src="https://img.shields.io/badge/Windows-10%2F11-0078D4?logo=windows" alt="Windows 10/11">
  <img src="https://img.shields.io/badge/Linux-uinput%20%2B%20D--Bus-FCC624?logo=linux&amp;logoColor=black" alt="Linux">
  <img src="https://img.shields.io/badge/Android-10%2B%20%2F%20Shizuku-3DDC84?logo=android&amp;logoColor=white" alt="Android 10+">
  <img src="https://img.shields.io/badge/ESP32--C3-BLE%20HID-E7352C?logo=espressif&amp;logoColor=white" alt="ESP32-C3">
</p>

<img src="design/social-preview.png" alt="BreezeKeys banner" width="100%">

</div>

## 目录

- [为什么是 BreezeKeys](#为什么是-breezekeys)
- [功能特性](#功能特性)
- [架构](#架构)
- [快速开始](#快速开始)
- [使用示例](#使用示例)
- [配置](#配置)
- [设计与资产](#设计与资产)
- [测试与验证](#测试与验证)
- [目录结构](#目录结构)
- [文档](#文档)
- [路线图](#路线图)
- [贡献](#贡献)
- [安全](#安全)
- [许可证](#许可证)
- [致谢](#致谢)

## 为什么是 BreezeKeys

BreezeKeys 把 **手机、PC 与 ESP32-C3** 变成一套低延迟的无线键鼠系统：

- **免 Root 的 Android 端**：通过 Shizuku `UserService`（uid 2000）直接打开两个独立 `/dev/uhid` 设备，按键数据不经过 Binder。
- **三种输入来源**：Windows/Linux 桌面键鼠捕获、脚本化发送 CLI、ESP32-C3 外接 BLE 键盘/触控板。
- **两种桌面形态**：Windows 系统托盘 + 配对二维码 + `SendInput`；Linux 状态栏托盘 + `/dev/uinput` 虚拟键鼠。
- **端到端加密可选**：32 字节 PSK + HMAC-SHA256 鉴权，ChaCha20-Poly1305 记录层按需开启。
- **可复现的工程化**：Rust/Android/ESP32-C3/原生 Host 测试全部接入 GitHub Actions，Tag 触发自动 Release。

> **命名说明**：产品与仓库名为 **BreezeKeys**。为兼容已配对设备和既有脚本，协议/二进制标识保留 `wifihid`：`wifihid://`、Android 包名 `com.codingme.wifihid*`、`wifihid-*` 二进制、状态目录/日志名、BLE `wifihid-ctrl`。历史验证文档中的 “WiFiHID” 是更名前的名称。

## 功能特性

| | 能力 |
|---|---|
| 📱 **免 Root 安卓桥接** | Shizuku `UserService`（uid 2000）+ 双 `/dev/uhid`；键盘与鼠标可独立开关；断连/超时/退出统一「全零报告 → `UHID_DESTROY` → `close`」 |
| 🖥️ **Windows 桌面目标** | 单文件 `wifihid-target.exe`：GUI 子系统、无控制台窗口、系统托盘状态点、GDI 配对二维码、剪贴板复制、`SendInput` 注入、单实例、日志落盘 |
| 🐧 **Linux 桌面目标** | 纯 Rust `StatusNotifierItem` + `dbusmenu` 托盘、`/dev/uinput` 虚拟键鼠、终端/SVG 二维码、`.desktop` 安装包、`SIGTERM`/`SIGINT` 优雅退出 |
| ⌨️ **桌面发送端 / CLI** | `wifihid-sender`：Windows 捕获 / Linux evdev 捕获，或脚本化 `ping/type/mouse/test/hold/capture`；100–125 Hz 鼠标合并与平滑；typematic 500 ms/33 ms 重复 |
| 🎛️ **独立控制终端** | `com.codingme.wifihid.control`：BLE GATT 配网、键盘扫描/连接、主机发现/配对、`use` 即时切换、诊断与演示模式 |
| ⌨️ **控制端远程文字输入** | 控制端键盘页提供 UTF-8 文本管道（含中文）：BLE GATT `text_input` → ESP → 当前活动主机；ASCII 走 HID 键码，中文由 Windows 目标端 `SendInput` / Linux 目标端 `wtype`·`xdotool`·剪贴板 Ctrl+V 回退注入；128 码位分块、逐键 20 ms 保持、停止立即释放；协议见 [docs/control-text-input.md](docs/control-text-input.md) |
| 📡 **ESP32-C3 硬件控制器** | BLE HID Host 配对 BLE 键盘/触控板 → Wi-Fi 转发；UDP 37652 发现；最多 8 个持久目标；串口控制台（USB Serial/JTAG + UART） |
| ⬆️ **A/B OTA 固件升级** | HTTPS 清单 + Ed25519 验签、SHA-256/芯片/硬件校验、流式写入非活动槽、自检通过才标记有效、失败自动回滚；控制端固件页显示真实进度；旧单分区设备提供保留 NVS 的一次性 USB 迁移包（[docs/ota.md](docs/ota.md)） |
| 🔐 **安全** | HMAC-SHA256 挑战应答；可选 ChaCha20-Poly1305 记录层（每连接独立密钥、严格序号、头部 AAD、篡改即全零释放） |
| 🎨 **品牌与设计系统** | HB Design Tokens v1.0.0、矢量 Logo/图标、Android 自适应 + 单色主题图标、Linux 图标、托盘图标、CI Token 同步检查 |
| ⚙️ **发布工程** | GitHub Actions CI；Tag / 手动触发 Release；桌面二进制、APK、固件、`SHA256SUMS` 自动发布 |

## 架构

```mermaid
flowchart LR
    BLE["BLE 键盘 / 触控板"] --> ESP["ESP32-C3<br/>BLE HID Host + 控制 GATT"]
    CTRL["Android 控制终端<br/>BreezeKeys Control"] -. "BLE GATT" .-> ESP

    PC["Windows / Linux PC<br/>wifihid-sender / wifihid-target"]
    BRIDGE["Android 桥接 App<br/>Shizuku UserService<br/>双 /dev/uhid"]

    ESP <-->|"Wire Protocol v1<br/>TCP 37650 / UDP 37652"| BRIDGE
    ESP <-->|"Wire Protocol v1"| PC
    PC <-->|"Wire Protocol v1"| BRIDGE
```

- **单跳**：TCP 监听、鉴权、协议解析、`/dev/uhid` 读写全部在 Native 层，按键/鼠标数据不经过 Binder。
- **双设备**：键盘与鼠标各一个独立 `/dev/uhid` fd，可独立启用；只开鼠标不会触发软键盘隐藏。
- **防卡键**：心跳超时（>5 s）、配置关闭、接管、退出统一执行「全零报告 → `UHID_DESTROY` → `close`」。
- **可选加密**：URI 带 `enc=1` 或 Sender 加 `--encrypt` 即协商 ChaCha20-Poly1305 记录层；缺省保持 v1 明文兼容。
- 详细协议见 [`docs/protocol-v1.md`](docs/protocol-v1.md)。

## 快速开始

### 直接下载（推荐）

前往 **[Releases](https://github.com/hb-time/BreezeKeys/releases)** 下载最新预发布版本（当前 [`v0.9.0-rc.4`](https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.4)）：

| 文件 | 用途 |
|---|---|
| `breezekeys-target-windows-x86_64.exe` | Windows 桌面目标端（双击运行，托盘 + 配对二维码 + SendInput） |
| `breezekeys-sender-windows-x86_64.exe` | Windows CLI / `serve` / 捕获发送端 |
| `breezekeys-target-linux-x86_64` | Linux 桌面目标端 |
| `breezekeys-sender-linux-x86_64` | Linux CLI / `serve` / evdev 捕获 |
| `breezekeys-app-debug.apk` | Android 桥接 App（**debug 构建**） |
| `breezekeys-control-release.apk` | Android 控制终端（release 构建，**当前 debug key 签名**） |
| `breezekeys-firmware-esp32c3.bin` | ESP32-C3 固件 |
| `SHA256SUMS` | 上述文件校验和 |

> ⚠️ 当前 v0.9.0-rc.4 为**开发预发布**：APK 为 debug 签名，桌面二进制未签名，不含安装器。下载后请先校验 `SHA256SUMS`。

### 从源码构建

```bash
git clone git@github.com:hb-time/BreezeKeys.git
cd BreezeKeys
```

<details>
<summary><b>Windows / Linux 桌面目标与 CLI（Rust 1.95+）</b></summary>

```bash
cd sender
cargo fmt --all --check
cargo test
cargo build --release
```

产物：`target/release/wifihid-sender[.exe]`、`wifihid-target[.exe]`。

Linux 桌面安装（生成 `~/.local/bin/wifihid-target`、`.desktop`、PNG 图标；默认经 sudo 安装 `/dev/uinput` 规则）：

```bash
cd sender && cargo build --release && cd ..
bash packaging/linux/install.sh
# 仅安装用户级文件：bash packaging/linux/install.sh --no-udev
# 卸载（保留 PSK/日志）：bash packaging/linux/uninstall.sh
```

Debian/Ubuntu 安装包（`/usr/bin/wifihid-target` + 应用菜单启动器 + 托盘图标 + `/dev/uinput`
udev 规则；`postinst` 会重新加载 udev 并把执行 `sudo apt` 的用户加入 `input` 组）：

```bash
bash packaging/linux/build-deb.sh                    # 产物：dist/breezekeys-target_<ver>_<arch>.deb
bash packaging/linux/build-deb.sh --version v0.9.0-rc.3   # 版本号会规范成 0.9.0~rc.3
sudo apt install ./dist/breezekeys-target_0.5.0_amd64.deb
# 加入 input 组后需重新登录（或在终端里 newgrp input）才能创建设备
# 卸载：sudo apt remove breezekeys-target（--purge 会连 /etc 下的 udev 规则一起删）
```

> `install.sh`（用户级 `~/.local`）与 `.deb`（系统级 `/usr`）二选一即可；同时安装会在菜单和
> 托盘里各出现一份。

托盘菜单与 Windows 目标端一致：状态行、显示配对二维码、复制配对 URI、打开状态/日志、退出；
左键单击打开菜单（GNOME 需等双击超时，双击=显示二维码；KDE 单击=显示二维码），中键 = 复制 URI。
托盘图标使用 `design/logo/breezekeys-mark.png` 原图 + 右下角状态点（橙=等待连接，绿=已连接），
安装包同时写入 16/22/24/32/48/64/128/256 px 的 `hicolor` 主题图标。
没有会话总线/托盘宿主时不再退出：日志只打印 WARN、配对端点与提示（不写 URI/PSK），`--console` 时在终端打印配对 URI 与二维码；`--instance <name>`
可并排跑一个隔离实例（调试/测试），`--dump-icons <hicolor>` 可手工重建主题图标。

首次启动若日志/对话框提示 `Linux input backend /dev/uinput is not usable`，说明 udev 规则或 `input` 组还没生效（无 TTY 时安装脚本会跳过 sudo 步骤）。手动补齐后重新登录即可：

```bash
sudo install -m 644 packaging/linux/60-uinput-wifihid.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules && sudo udevadm trigger
sudo usermod -aG input "$USER"
```

> 控制器端报 `connection closed by host during handshake` 时先查主机
> `<state-dir>/wifihid-target.log`：握手（HMAC 挑战-应答）可能已经成功，真实原因
> 通常写在随后的 `session ... error:` 行（例如上面的 uinput 权限）；修复后目标端
> 会在启动阶段直接拒绝并给出同样的提示，而不是等配对完成才断开。没有 uinput 权限也可以
> 用 `wifihid-target --console --no-inject` 验证协议链路（只统计、不注入）。

Linux 目标端的**中文/Unicode 文字输入**需要桌面助手（`uinput` 无法凭空产生布局外的
键码）：Wayland 优先 `wtype`，X11 优先 `xdotool`；都没有时回退到
`wl-copy`/`xclip`/`xsel` + 合成 Ctrl+V（会覆盖剪贴板，终端等窗口不认 Ctrl+V）。
启动日志会打印实际可用的后端，例如 `[pc] Unicode text backends: wtype, wl-copy`。
建议安装：

```bash
sudo apt install wtype xdotool wl-clipboard   # 按实际会话类型至少装一个
```

</details>

<details>
<summary><b>Android 桥接 App 与控制终端（JDK 17 / SDK 35 / NDK 27.2）</b></summary>

```bash
cd android
./gradlew :control:testDebugUnitTest :control:assembleRelease --console=plain
./build-apk.ps1   # Windows：桥接 App debug APK（含 NDK JNI 构建）
```

产物：`android/app/build/outputs/apk/debug/app-debug.apk`、`android/control/build/outputs/apk/release/control-release.apk`。

</details>

<details>
<summary><b>ESP32-C3 固件（PlatformIO + ESP-IDF 5.4）</b></summary>

```bash
cd esp
pio run -e esp32c3
pio run -e esp32c3 -t upload --upload-port COM3

# A/B 分区 + OTA（首次迁移/签名清单/状态机见 docs/ota.md）
python3 ../tools/ota/check_layout.py
python3 ../tools/ota/make_usb_package.py --version 0.10.0 --out ../dist/ota
```

</details>

<details>
<summary><b>原生 Host 测试（Linux，CMake + GCC）</b></summary>

```bash
cmake -S native -B native/build -DWIFI_HID_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build native/build -j
ctest --test-dir native/build --output-on-failure
```

</details>

## 使用示例

### 1. 手机 App → PC 发送端

```bash
cd sender
# 手机 App 启动服务后，复制/扫描二维码中的 URI
cargo run -- --uri "wifihid://192.0.2.10:37650/?psk=<64hex>&bus=virtual" test --pings 5
cargo run -- --uri "wifihid://192.0.2.10:37650/?psk=<64hex>&bus=virtual&enc=1" capture --mouse-hz 100
```

### 2. 桌面目标 → 手机/控制终端扫码

```powershell
# Windows：直接运行（或双击）即可，无需参数
.\sender\target\release\wifihid-target.exe
```

```bash
# Linux：安装后从应用菜单启动，或直接运行
~/.local/bin/wifihid-target
```

- 托盘图标：**橙色点 = 等待连接**，**绿色点 = 已连接**。
- Windows：双击托盘图标 / 右键「显示配对二维码」打开二维码窗口；「复制配对 URI」/「退出」。
- Linux：左键显示二维码（终端 + `$XDG_RUNTIME_DIR/wifihid-pairing-qr-<pid>.svg` + `xdg-open`）；中键复制 URI；菜单退出。
- 首次启动自动生成 `pc_target.psk`（32 字节）并持久化；删除该文件即轮换 PSK（已配对设备需重新配对）。
- 再次启动不会起第二个服务，而是让已运行实例打开配对二维码。
- **贴边/分区切换主机（Windows 目标端 0.6.0+）**：默认开启——把光标移到虚拟桌面左/右边缘，
  PC 会向 ESP 发送一个 HMAC 签名的 UDP 切换意图（端口 37653），ESP 自动切到相邻在线主机，
  不需要手机 App；虚拟桌面还会按在线主机数均分，光标在分界处停约 0.5 s 即切到该区主机
  （快速划过分界不会切换）。托盘菜单的「贴边/分区切换：边缘或分界」勾选项可随时开关，
  另有「切换到上一台 / 下一台」。`--no-edge-switch` 只改变启动默认值。
  Linux 暂无全局光标检测，只提供托盘菜单项。细节与安全模型：
  [`docs/target-to-esp.md`](docs/target-to-esp.md)。

### 3. ESP32-C3 BLE 键盘 → PC / 手机

串口控制台（COM3，115200）：

```text
wifi <2.4G SSID> <PASSWORD>   # 配网（仅 2.4 GHz；ESP32-C3 不支持 Classic BT）
pair 1 <PC 或手机 PSK>        # 保存主机 1
use 1                         # 切换到主机 1；use 0 切回手机
bt scan 4                     # 扫描 BLE 键盘
bt open <index>               # 连接 BLE 键盘（如 B.O.W），并保存身份用于自动恢复
bt auto on|off                # 查看 / 开关后台自动恢复
bt disconnect                 # 断开并取消自动恢复意图（重启后仍保持关闭）
bt forget                     # 忘记已保存键盘与自动恢复意图
bt drop                       # 测试钩子：断开当前链路但保留自动恢复（模拟键盘休眠断连）
```

**BLE 键盘休眠自动恢复**：`bt open` 成功后固件把 bonded identity（地址、地址类型、
传输方式、名称、自动恢复开关）写入 NVS。键盘休眠、离开范围、ESP 重启后，固件按单一状态机
`WAITING → SCANNING → CONNECTING → CONNECTED` 在后台以 3 s 扫描 + 2→15 s 退避寻找该身份，
连接成功后清零计数。用户主动断开/忘记后不再自动连接；Wi-Fi → 目标主机链路独立恢复；
BLE 断连时向目标发送全零报告释放卡键。设计与验收见
[`docs/esp-ble-reconnect.md`](docs/esp-ble-reconnect.md)。

```bash
# 记录 3 分钟串口日志并汇总扫描间隔 / 匹配 / 恢复耗时 / 是否重启
python tools/esp_reconnect_test.py --port COM3 --seconds 180 --log reconnect.log
```

### 4. 控制终端

`BreezeKeys 控制终端` 通过 BLE 连接 `wifihid-ctrl-<MAC4>`，完成 2.4G Wi-Fi 配网、BLE 键盘连接、主机发现/扫码配对、`use <idx>` 即时切换与诊断。

**横屏快速切换面板（0.2.0）**：首页「快速切换」旁的 **全屏面板** 或「主机 → 切换与管理」进入；强制横屏，提供「单屏滑动」与「左右布局」两种模式，点击卡片或「切换到这里」即调用 `use` 切换；布局持久化，相邻关系与 Windows 目标端的鼠标贴边/分区切换一致（`index` 升序、跳过离线、到边界不循环）。「切换与管理」底部的「主机顺序」可用上移/下移交换槽位（GATT `host_swap`）；「左右布局」还支持**长按卡片拖动**，松手与目标卡片交换槽位。贴边、分区与面板自动跟随。
细节：[`docs/control-quick-switch.md`](docs/control-quick-switch.md)。

## 配置

### 配对 URI

```text
wifihid://<host>:<port>/?psk=<64hex>&bus=<virtual|usb>[&enc=1][&name=<name>]
```

| 字段 | 说明 |
|---|---|
| `host` / `port` | 目标端 LAN 地址；桌面目标默认 `37650` |
| `psk` | 32 字节 PSK（64 位十六进制），由手机 App 或桌面目标生成 |
| `bus` | `virtual`（双 UHID，默认）或 `usb`（USB 总线回退） |
| `enc` | `1` 时协商 ChaCha20-Poly1305；缺省为 v1 明文兼容 |
| `name` | 可选显示名（桌面端默认 `COMPUTERNAME` / `HOSTNAME`） |

### 桌面目标路径

| 平台 | 状态目录 | PSK | 日志 |
|---|---|---|---|
| Windows | `%LOCALAPPDATA%\WiFiHID` | `pc_target.psk` | `wifihid-target.log` |
| Linux | `$XDG_STATE_HOME/wifihid`（默认 `~/.local/state/wifihid`） | `pc_target.psk` | `wifihid-target.log` |

常用参数：`--port 37650`、`--name`、`--state-dir`、`--log-file`、`--psk-hex`、`--psk-file`、`--no-smooth`；Linux 额外支持 `--console`、`-h/--help`。

### 环境变量

`.env.example` 列出可选的 `JAVA_HOME`、`ANDROID_HOME`、`ANDROID_SERIAL`、`CARGO_HOME`、`CARGO_TARGET_DIR`、`WIFI_HID_VERIFY_LOG` 等变量；脚本同时会尝试常见默认路径。仓库不会自动加载 `.env`。

## 设计与资产

| 资产 | 位置 |
|---|---|
| 设计令牌（HB v1.0.0：品牌橙 `#FF8000`、强调橙 `#FF9F2A`、炭黑 `#1E1E24`、UI/暗色/语义色、LED 状态） | [`design/tokens.json`](design/tokens.json)、[`design/README.md`](design/README.md) |
| 图标源图：桥接 App（橙色）+ 控制终端（深色）1024 PNG/512 导出 + 社交预览 | [`design/logo/`](design/logo)、[`design/social-preview.png`](design/social-preview.png) |
| Android 自适应前景：桥接（橙色）/ 控制端（炭黑）+ 各自单色主题图标 | [`design/android/`](design/android) |
| Linux 桌面图标（512×512 PNG） | [`packaging/linux/wifihid-target.png`](packaging/linux/wifihid-target.png) |
| 托盘图标渲染器 | [`sender/src/target/icon.rs`](sender/src/target/icon.rs) |

```powershell
# 更换 design/logo/breezekeys-original.jpg / breezekeys-control-original.jpg 后重新导出全部图标
powershell -NoProfile -ExecutionPolicy Bypass -File design/tools/make_icons.ps1
```

```bash
# 修改色值/图标后运行（CI 同样执行）
python3 design/tools/check_tokens.py
```

## 测试与验证

| 套件 | 命令 | 结果 |
|---|---|---|
| Rust 格式 + 单测 | `cd sender && cargo fmt --all --check && cargo test --lib --bins` | 73 passed（71 库 + 2 CLI；Linux 另含 15 项 uinput 单测，合计 88） |
| Windows 桌面目标 | `powershell -File tools/verify/phase9_win.ps1` | 22 PASS / 0 FAIL |
| Linux 目标端 | `bash tools/verify/phase9_linux.sh`（root） | 88 单测（86 库 + 2 CLI）+ 2 集成测试文件通过 |
| Linux 桌面安装包 | `bash tools/verify/phase9_linux_desktop.sh` | 49 PASS / 0 FAIL |
| Android 控制端 | `./gradlew :control:testDebugUnitTest` | 45 passed |
| 原生 Host | `ctest --test-dir native/build` | 2/2 passed |
| 设计资产同步 | `python3 design/tools/check_tokens.py` | 全部通过 |
| GitHub Actions | [CI workflow](https://github.com/hb-time/BreezeKeys/actions/workflows/ci.yml) | 5/5 jobs 绿（`main`） |
| Release workflow | [v0.9.0-rc.4](https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.4) | 构建 + 发布成功，`SHA256SUMS` 校验通过 |

各阶段真机验收字段、截图证据与限制见 [`docs/verify-phase1.md`](docs/verify-phase1.md) … [`docs/verify-phase9.md`](docs/verify-phase9.md)。

## 目录结构

```text
BreezeKeys/
├─ design/                 # HB tokens、Logo/图标、社交预览、tokens 同步检查
├─ docs/                   # 协议、ROM 引导、Phase 1–9 验证手册、发布指南
├─ sender/                 # Rust Host Sender + Windows/Linux 桌面目标（Cargo.lock 已锁定）
├─ android/
│  ├─ app/                 # 桥接 App（Shizuku UserService + JNI + 双 UHID）
│  └─ control/             # 独立控制终端（BLE GATT Client，Compose）
├─ esp/                    # ESP32-C3 固件（ESP-IDF 5.4 / PlatformIO）+ 可移植核心
├─ native/                 # C11 uhidcore、JNI、uhid_daemon、Host 测试
├─ packaging/linux/        # install.sh / uninstall.sh / .desktop / PNG 图标 / udev 规则
├─ tools/                  # 协议/加密探针、串口助手、阶段验证、本地打包
├─ .github/workflows/      # ci.yml + release.yml
├─ LICENSES/               # Apache-2.0 / BSD-3 / CC0 / Unlicense / 字体 OFL
└─ README.md · LICENSE · CONTRIBUTING.md · AGENTS.md · CHANGELOG.md
```

## 文档

| 文档 | 内容 |
|---|---|
| [`docs/protocol-v1.md`](docs/protocol-v1.md) | Wire Protocol v1、会话状态机、超时、安全模型 |
| [`docs/control-gatt.md`](docs/control-gatt.md) | `wifihid-ctrl` GATT 控制协议 v1 |
| [`docs/control-quick-switch.md`](docs/control-quick-switch.md) | 控制终端横屏快速切换面板（布局/相邻模型/贴边扩展点） |
| [`docs/target-to-esp.md`](docs/target-to-esp.md) | PC 目标 → ESP 贴边切换意图（UDP 37653、HMAC、限速与重放） |
| [`docs/control-text-input.md`](docs/control-text-input.md) | 控制端远程文字输入（BLE → ESP → 活动主机，ASCII/中文 Unicode、流控与中止） |
| [`docs/esp-ble-reconnect.md`](docs/esp-ble-reconnect.md) | BLE 键盘休眠自动恢复：根因、状态机、日志与验收清单 |
| [`docs/rom-setup.md`](docs/rom-setup.md) | 各 ROM 的 Shizuku 启动、保活与无线调试引导 |
| [`docs/verify-phase1.md`](docs/verify-phase1.md) … [`docs/verify-phase9.md`](docs/verify-phase9.md) | 各阶段验收标准、真机记录与证据 |
| [`docs/verify-ble-reconnect.md`](docs/verify-ble-reconnect.md) | BLE 自动恢复的实测记录（225 项主机断言、真机日志、仍待人工按键的场景） |
| [`docs/acceptance-ble-reconnect.md`](docs/acceptance-ble-reconnect.md) | 可离线执行的 BLE 自动恢复验收步骤（休眠唤醒、卡键释放、10 轮断开、地址变化） |
| [`docs/release.md`](docs/release.md) | 版本策略、CI/Release 产物、签名状态与发布检查清单 |
| [`design/README.md`](design/README.md) | 品牌色表、Logo 用法、资产再生成步骤 |
| [`AGENTS.md`](AGENTS.md) | 代码代理须知：不变量、构建/测试、提交规则 |
| [`CONTRIBUTING.md`](CONTRIBUTING.md) | 开发流程、风格与安全要求 |
| [`CHANGELOG.md`](CHANGELOG.md) | 变更记录 |
| [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | 第三方组件与许可证文本 |

## 路线图

- [x] Phase 1–9：Native UHID、Shizuku 桥接、Rust Sender、ESP32-C3 固件、控制终端、Windows/Linux 桌面目标
- [x] BreezeKeys 品牌与 HB 设计资产、CI Token 同步检查
- [x] GitHub Actions CI + Tag/手动 Release 工作流
- [x] 首个公开预发布 [`v0.9.0-rc.4`](https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.4)
- [ ] 正式版：Android release keystore、签名 APK、稳定版 tag
- [ ] 真实 GNOME/KDE 桌面菜单/托盘、BOW S2→S3 attach、手机相机扫码复测
- [ ] 补齐 `LICENSE` 版权主体
- [ ] 清理历史 Clippy 告警并纳入 CI
- [ ] 真实 Android Launcher 图标截图验收

## 贡献

欢迎 Issue 与 PR！请先阅读 [`CONTRIBUTING.md`](CONTRIBUTING.md) 与 [`AGENTS.md`](AGENTS.md)。

```bash
# 提交前最低检查
cd sender && cargo fmt --all --check && cargo test --lib --bins && cargo build --release
python3 design/tools/check_tokens.py
```

- 不要提交真实 PSK、Wi-Fi 密码、设备序列号、MAC、用户名路径；测试使用固定向量或运行时随机密钥。
- 生成产物（`target/`、`.pio/`、`build/`、APK、`dist/`、`tools/verify/.runtime/`）已被 `.gitignore` 忽略。

## 安全

- v1 传输默认为**明文 TCP**，PSK 仅用于 HMAC-SHA256 鉴权；请仅在可信局域网使用，或启用 `enc=1` / `--encrypt`。
- 加密模式**无前向保密**，PSK 泄露可解密历史流量；不提供客户端身份区分。
- 配对 URI/二维码与桌面目标日志/SVG 含明文 PSK，请按凭据保管。
- 本仓库中的实验室 SSID、密码、PSK、MAC、序列号、用户名路径均已脱敏为示例值。
- 发现安全问题请通过 GitHub 私密漏洞报告联系维护者，不要在公开 Issue 中披露利用细节。

## 许可证

本项目采用 **MIT License**，见 [`LICENSE`](LICENSE)。

> `LICENSE` 的版权主体目前为待填写占位符，正式稳定版发布前需由项目所有者确认。

第三方组件（ESP-IDF 示例、AndroidX/Compose、Shizuku、ZXing、Gradle、内置字体等）的许可证与完整文本见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 与 `LICENSES/`。

## 致谢

- HB 品牌与设计物料：`tokens.json`、懒猴/HB 气球参考图与 HB 视觉语言
- 开源组件：Shizuku、ZXing、AndroidX / Jetpack Compose、ESP-IDF、Gradle、Rust 生态
- 字体：Fredoka、JetBrains Mono、Plus Jakarta Sans（SIL OFL 1.1）

<div align="center">

**[⬆ 回到顶部](#breezekeys)** · **[文档](docs/)** · **[Releases](https://github.com/hb-time/BreezeKeys/releases)** · **[Issues](https://github.com/hb-time/BreezeKeys/issues)**

</div>
