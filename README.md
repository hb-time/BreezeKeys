# BreezeKeys（轻风键鼠）

<p align="center">
  <img src="design/logo/breezekeys-mark.svg" width="112" alt="BreezeKeys logo">
</p>
<p align="center">
  <a href="https://github.com/hb-time/BreezeKeys/actions/workflows/ci.yml"><img src="https://github.com/hb-time/BreezeKeys/actions/workflows/ci.yml/badge.svg?branch=main" alt="BreezeKeys CI"></a>
  <a href="https://github.com/hb-time/BreezeKeys/releases"><img src="https://img.shields.io/github/v/release/hb-time/BreezeKeys?include_prereleases&label=release&color=FF8000" alt="Latest release"></a>
</p>

基于 **Shizuku UserService（uid 2000）+ 双 `/dev/uhid`** 的免 Root 安卓 Wi-Fi 无线键鼠系统。

> **命名说明**：产品与仓库名为 **BreezeKeys**。为避免已配对设备和脚本失效，协议与兼容标识仍保留 `wifihid`：`wifihid://`、Android 包名 `com.codingme.wifihid*`、`wifihid-*` 二进制、状态目录/日志名、BLE `wifihid-ctrl`。历史验证文档里的“WiFiHID”是更名前的名称。

```text
Host Sender (Rust + tokio) ──TCP/LAN (Wire Protocol v1, HMAC-SHA256 鉴权)──▶ Shizuku UserService (uid 2000)
                                                                                └─ libuhidbridge.so（Native 单跳）
                                                                                     ├─ /dev/uhid → 虚拟键盘
                                                                                     └─ /dev/uhid → 虚拟鼠标
Android App (Compose) ──极简 AIDL：start/stop/getStatus──▶ Shizuku UserService
```

- **单跳**：TCP 监听、鉴权、协议解析、`/dev/uhid` 读写全部在 Native 层；按键/鼠标数据不经过 Binder。
- **双设备**：键盘、鼠标各一个独立 `/dev/uhid` fd，可独立开关；只开鼠标时不会触发软键盘隐藏。
- **防卡键**：断连、心跳超时（>5s）、配置关闭设备、服务退出统一执行"全零报告 → `UHID_DESTROY` → `close`"。

## 功能概览

| 能力 | 实现 |
|---|---|
| 免 Root 安卓虚拟键鼠 | Shizuku `UserService`（uid 2000）直接打开两个独立 `/dev/uhid`；按键/鼠标数据不经过 Binder，仅 PSK/URI 通过极简 AIDL 传入 |
| 无线输入 | 局域网 TCP + Wire Protocol v1（HMAC-SHA256 鉴权、PING/PONG、5 s 心跳看门狗）；可选 ChaCha20-Poly1305 记录层加密 |
| 桌面发送端 | Rust `wifihid-sender`：捕获 Windows 键鼠 / Linux evdev，或脚本化 `ping/type/mouse/test/hold`；100–125 Hz 鼠标合并与平滑 |
| 桌面目标端 | `wifihid-target`：Windows 系统托盘 + GDI 二维码 + `SendInput`；Linux StatusNotifierItem 托盘 + `/dev/uinput` 虚拟键鼠；两平台日志落盘、单实例、优雅退出 |
| 配对 | `wifihid://host:port/?psk=…&bus=virtual&enc=1` URI / 二维码；桌面端首次运行自动生成并持久化 PSK，再次启动复用 |
| ESP32-C3 硬件控制器 | BLE HID Host 配对 BLE 键盘/触控板 → Wi-Fi 转发到手机或 PC；UDP 发现、最多 8 个目标、`use` 瞬时切换 |
| 控制终端 | 独立 Android App 通过 BLE GATT 配网、扫描/连接 BLE 键盘、发现/配对主机、切换与诊断 |

已实现并验收的阶段见下方「当前进度」；可复现的构建/测试命令见「安装与构建」和 `AGENTS.md`。

## 组件与版本

| 组件 | 版本 | 入口 |
|---|---|---|
| Android 桥接 App | 0.6.1 (`USER_SERVICE_VERSION=6`) | `android/app` → `com.codingme.wifihid` |
| Android 控制终端 | 0.1.0 | `android/control` → `com.codingme.wifihid.control` |
| Rust Host / Desktop Target | 0.4.0 | `sender/` → `wifihid-sender`、`wifihid-target` |
| ESP32-C3 固件 | 0.8.0 | `esp/` → `env:esp32c3`，`firmware.bin` |
| 原生桥接库 | C11 / `uhidcore` | `native/` → `libuhidbridge.so`、`uhid_daemon`、测试工具 |

目前没有统一的项目版本/tag；各组件独立发版。首选的发布流程见 [`docs/release.md`](docs/release.md)。

## 品牌与设计资产

- **设计令牌**：`design/tokens.json`（HB v1.0.0：品牌橙 `#FF8000`、强调橙 `#FF9F2A`、炭黑 `#1E1E24`、白色，以及 UI/暗色/语义色与 ESP32-C3 LED 状态令牌）。
- **Logo**：`design/logo/breezekeys-mark.svg`（512，主图标）、`design/logo/breezekeys-logo.svg`（1024，README/封面预览）及对应 PNG；画面为 HB 橙底、波浪、白色 Wi-Fi 弧线与键盘、炭黑树懒与白色 HB 气球。
- **各端资产**：Android 自适应图标前景 `design/android/ic_launcher_foreground.xml`（桥接 App 与控制终端共用，背景 `#FF8000`）、通知图标 `ic_notification.xml`、Linux 桌面图标 `packaging/linux/wifihid-target.svg`（同款 Logo）、Windows/Linux 托盘图标由 `sender/src/target/icon.rs` 按令牌绘制（橙色圆角底 + 白色键盘 + 炭黑按键 + 橙/绿状态点）。
- **社交预览**：`design/social-preview.png`（1280×640，由 `design/social-preview.html` 渲染，可在 GitHub 仓库设置中上传）。
- 使用规范、色表与重新生成步骤见 [`design/README.md`](design/README.md)；`python3 design/tools/check_tokens.py` 在 CI 中校验令牌、代码色值与图标素材同步。

## 环境要求

- **Android**：Android 10+（API 29+），安装 Shizuku 13.x 并授权；桥接 App 需要 Shizuku UserService。
- **桌面**：Windows 10/11 x64（捕获/注入与托盘）；Linux 需会话 D-Bus + StatusNotifierWatcher（KDE 原生，GNOME 需 AppIndicator 扩展）与 `/dev/uinput` 权限。
- **ESP32-C3**：4 MB Flash 开发板，BLE 键盘/触控板（**BLE 4.0/5.0，不支持 Classic BT**）。
- **工具链**：Rust 1.95+（rustfmt）、JDK 17、Android SDK 35、NDK 27.2.12479018、CMake 3.22+、Python 3.10+（仅标准库）、PlatformIO + ESP-IDF 5.4。


## 构建环境（已验证）

- Rust 1.95（`x86_64-pc-windows-msvc`）；Linux 验证在 WSL2 Debian 13 + Rust 1.98 上完成。
- JDK 17、Gradle 8.9（wrapper）、Android SDK 35、NDK 27.2.12479018。
- CMake 3.22+、GCC 14（原生 Host 测试）。
- Python 3.12（工具脚本仅用标准库）。
- PlatformIO + ESP-IDF 5.4（`env:esp32c3`，RISC-V 工具链由 PlatformIO 管理）。

## 当前进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| Phase 1 | 纯 Native UHID 冒烟工具 `uhid_smoke_test` | 已完成，**真机验收通过**（HUAWEI BKL-AL20 / Android 10 / API 29）；详见 `docs/verify-phase1.md` 第 9 节 |
| Phase 2 | Native 守护核心（TCP + 协议 + HMAC + 双线程 UHID） | 已完成，**真机验收通过**（局域网 10/10 网络用例 + UI 打字 + 强杀复位 + SIGTERM）；详见 `docs/verify-phase2.md` |
| Phase 3 | Android 宿主 App + Shizuku UserService | 已完成，**真机验收通过**（Compose 控制界面 + PSK 二维码、UserService `shell` 身份、后台输入、熄屏 8s 会话保持、唤醒后输入、UI 停止与 PSK 轮换）；详见 `docs/verify-phase3.md` |
| Phase 4 | Rust Host Sender + 鼠标 100Hz 合并 | 已完成，**真机验收通过**（URI/PSK 鉴权、ping RTT、脚本打字/鼠标、Windows 系统捕获转发键盘/鼠标、中文候选条、100Hz 合并与按键即时 Flush、强杀释放、冻结后 5s 心跳超时释放）；详见 `docs/verify-phase4.md` |
| Phase 5 | 异常处理与边缘加固 | 已完成，**真机验收通过**（`/dev/uhid` 自检与权限提示、ROM 启动引导、端口冲突友好报错与重试、接管复测、WifiLock/WakeLock、250 ms 保活心跳使熄屏延迟 86→~11 ms）；详见 `docs/verify-phase5.md` |
| Phase 6 | 可选端到端会话加密（ChaCha20-Poly1305） | 已完成，**真机验收通过**（RFC 8439 自实现 C/Rust/Python 三方向量一致；鉴权后 `CRYPTO_REQUEST/ACCEPT` 协商；每连接独立密钥 + 严格序号；篡改/错密钥/重放/明文注入均被拒并全零释放；App 开关 `enc=1` 下加密 `test`/`capture` 成功，关闭后 v1 明文兼容）；详见 `docs/verify-phase6.md` |
| Phase 7 | ESP32-C3 BLE Wi-Fi HID 硬件控制器（BLE 键盘/触控板 → Wi-Fi → 手机 / PC） | **已完成真机验收**（BOW 折叠 BLE 键盘+触控板配对，`UUID 0x1812/0x03c1`；键盘输入写入手机 `EditText == 确实是` 与 PC 文本框；触控板 7 字节报告 → 协议 `MOUSE_REPORT`；PC 端 `wifihid-sender serve` 目标 + 125 Hz 平滑泵解决“卡卡的”；长按 Backspace 自动重复在手机与 PC 均实测通过；PC 与 Android 同时保持 ChaCha20-Poly1305 加密会话，`use 0/1` 瞬时切换；详见 `docs/verify-phase7.md` §7.1/§7.2/§9）。罗技 K480 为 Classic BT，C3 不支持 |
| Phase 8 | BreezeKeys Control Terminal（独立 Android 控制 App + ESP32-C3 GATTS 控制服务） | **已完成真机验收（演示模拟器 + 真实 BLE 双路径）**：`com.codingme.wifihid.control` v0.1.0（HB 视觉/Token、7 大页面、15 个单测、演示模式自动化流程 31 PASS、Release APK 3.9 MB）；ESP32-C3 固件新增 `wifihid-ctrl` GATTS 服务（`esp/src/ctrl/wh_gatts.c/.h`，`firmware.bin` 1,328,992 B，RAM 17.8% / Flash 65.4%），真实 BLE 联调通过：扫描 `wifihid-ctrl-<MAC4>` → 连接 → MTU 247 → `get_state` 真实 S2 仪表盘 → 真实 2.4G 扫描 → `wifi_connect` 配网成功（`192.168.2.244`）→ `host_pair`/`host_connect` 连接 PC 目标（HMAC + ChaCha20-Poly1305）→ `use` 切换（真实 RTT 20 ms）→ 真实 `kbd_scan` 21 台（B.O.W 识别为 HID）；详见 `docs/control-gatt.md`、`docs/verify-phase8.md` §7/§9 |
| Phase 9 | 桌面目标端：Windows / Linux“软件 + 键盘驱动”+ 系统托盘 + 配对二维码 | **已完成（Windows 自动验证 22 PASS + 真实 ESP32-C3 联调；Linux 全量测试 + 真实 `/dev/uinput` 回读）**：**Windows 独立托盘 exe `wifihid-target.exe`**（GUI 子系统双击即用、无控制台窗口；首次自动生成并持久化 `%LOCALAPPDATA%\WiFiHID\pc_target.psk`、日志 `wifihid-target.log`；再次双击不重复启动而是唤出已有实例的二维码窗口；Win32 托盘橙/绿状态点 + tooltip + 右键菜单 + DPI 感知 GDI 二维码窗口，960×1400 截图 ZXing 解码 == 配对 URI，剪贴板复制；`SendInput` 注入）；`wifihid-sender serve` CLI 模式同样带托盘（`--no-tray`/`--qr`）；**Linux** 纯 Rust D-Bus StatusNotifierItem + dbusmenu 托盘（watcher 注册、`NewTitle/NewIcon/NewToolTip/NewStatus/LayoutUpdated`）+ 终端/SVG 二维码（`xdg-open`）+ `/dev/uinput` 虚拟键鼠（真实 evdev 回读键盘 Shift+A、平滑鼠标 160 px、左键点击、typematic 500/33 ms）；配对 URI 的 LAN IP 自动规避 VPN/TUN/WSL 虚拟网卡并在会话接入时用 `local_addr()` 修正；Windows 53 单测；Linux 61 单测 + 2 集成测试全部通过；Linux 另有桌面安装包 `packaging/linux`（`.desktop` 菜单项 + 图标 + 可选自启/桌面快捷方式 + uinput 规则，`uninstall.sh --purge` 清理），`wifihid-target` 在两平台都是日志落盘 + 单实例 + 优雅退出（桌面安装包验证 49 PASS）；详见 `docs/verify-phase9.md` |

> Phase 1–6 已在真机（HUAWEI BKL-AL20 / Android 10 + Windows 11 x64）上完成验收；Phase 7 已按 **ESP32-C3（单核 RISC-V + Wi-Fi + BLE 5.0，无 Classic BT）** 完成 BLE HID 主机固件（`esp\.pio\build\esp32c3\firmware.bin` 1,245,936 B；RAM 15.3%，Flash 61.3%；Phase 8 加入 GATTS 控制服务后为 **1,328,992 B**，RAM 17.8%，Flash 65.4%）并经 COM3（原生 USB Serial/JTAG）烧录到实体板。BOW 键盘+触控板、PC 目标（`serve`）、同时连接 PC+手机与瞬时切换均已实测；BOW 每次配对新地址、需手动 `bt scan → bt open`（自动回连已禁用）。Phase 9 已完成 **Windows / Linux 桌面目标端**（系统托盘 + 配对二维码 + Windows SendInput / Linux uinput 驱动），Android 端沿用现有 App，详见 [`docs/verify-phase9.md`](docs/verify-phase9.md)。首次使用请先阅读 [`docs/rom-setup.md`](docs/rom-setup.md)（各 ROM 的 Shizuku 启动、保活与安装注意）。

## 项目结构

```text
breezekeys/
├─ design/                  # 品牌与设计资产（HB tokens v1.0.0）
│  ├─ tokens.json           # 设计令牌（颜色/字体/硬件 LED 状态）
│  ├─ README.md             # 品牌规范、色表、资产清单与再生成步骤
│  ├─ logo/                 # breezekeys-logo / breezekeys-mark（SVG + PNG）
│  ├─ android/              # 自适应图标前景（两 App 共用）
│  └─ tools/check_tokens.py # CI：校验令牌、代码色值与图标素材同步
├─ docs/                    # 架构、协议、ROM 引导、各阶段验证手册与真机记录
│  ├─ protocol-v1.md        # Wire Protocol v1、会话状态机、超时、安全模型
│  ├─ release.md            # 版本策略、CI/Release 产物、签名状态与发布检查清单
│  ├─ rom-setup.md          # HyperOS/ColorOS/OriginOS/EMUI/原生 的启动、保活、无线调试安全引导
│  ├─ verify-phase1.md      # Phase 1 手册 + 真机记录（纯 Native 双 /dev/uhid 冒烟）
│  ├─ verify-phase2.md      # Phase 2 手册 + 真机记录（守护核心 TCP/协议/HMAC/双线程 UHID）
│  ├─ verify-phase3.md      # Phase 3 手册 + 真机记录（Compose App + Shizuku UserService）
│  ├─ verify-phase4.md      # Phase 4 手册 + 真机记录（Rust Host Sender + 捕获 + 合并器）
│  ├─ verify-phase5.md      # Phase 5 手册 + 真机记录（自检、接管、引导、保活锁、熄屏延迟）
│  ├─ verify-phase6.md      # Phase 6 手册 + 真机记录（ChaCha20-Poly1305 加密传输）
│  ├─ verify-phase7.md      # Phase 7 手册：ESP32-C3 硬件控制器（BLE 键盘→Wi-Fi、发现、串口切换）
│  ├─ control-gatt.md       # Phase 8：wifihid-ctrl GATT 控制协议 v1（UUID/分片/命令/事件/快照/ESP 实现清单）
│  ├─ verify-phase8.md      # Phase 8 手册 + 真机记录（Android 控制终端 UI/流程/31 PASS/截图）
│  └─ verify-phase9.md      # Phase 9 手册 + 验证记录（Windows/Linux 桌面目标：托盘、二维码、uinput、ESP 联调）
├─ native/                  # C11 核心（CMake / NDK）
│  ├─ include/uhidbridge/   # 公共头文件：descriptors/crypto/rand/log/protocol/net/uhid_device/server/status/selfcheck
│  ├─ src/                  # uhidcore 静态库全部实现（纯 libc，无 OpenSSL）
│  ├─ jni/uhid_service_jni.c    # libuhidbridge.so 的 JNI 入口（含 /dev/uhid 自检）
│  ├─ tools/
│  │  ├─ uhid_smoke_test.c  # Phase 1 冒烟工具
│  │  └─ uhid_daemon.c      # Phase 2 独立守护进程（adb shell 可直接运行）
│  ├─ tests/uhid_proto_tests.c  # 设备端单元测试（700 项检查，含 RFC 8439 / KDF 向量）
│  ├─ CMakeLists.txt        # uhidcore + libuhidbridge.so + CLI 工具
│  └─ build-android.ps1     # 自动发现 SDK/NDK/CMake/Ninja 并交叉编译
├─ sender/                  # Phase 4/7/9：Rust + tokio Host Sender + 桌面目标端（Windows/Linux）
│  ├─ Cargo.toml
│  ├─ src/lib.rs + src/main.rs（CLI）+ src/bin/wifihid-target.rs（Windows/Linux 共享托盘 exe）
│  ├─ src/{uri,protocol,client,crypto,receiver,hid,coalescer,keymap,uinput}.rs + capture/{mod,windows,linux}.rs
│  │  └─ target/{mod,qr,icon,win_tray,linux_tray}.rs   # Phase 9：共享状态、二维码、图标、Win32 托盘/GDI QR 窗口、SNI/dbusmenu 托盘
│  ├─ tests/{linux_tray,linux_uinput}.rs               # Phase 9：私有 D-Bus + Mock Watcher / 真实 /dev/uinput → evdev 回读
│  └─ target/release/{wifihid-target.exe,wifihid-sender.exe}   # cargo build --release 产物（Linux 为 wifihid-target / wifihid-sender）
├─ packaging/linux/         # Phase 9：Linux 桌面安装包（双击即用）
│  ├─ install.sh            # ~/.local/bin + 应用菜单 .desktop + hicolor SVG 图标；--autostart/--shortcut；root 时装 uinput 规则
│  ├─ uninstall.sh          # 移除上述文件（默认保留 PSK/日志，--purge 删除）
│  ├─ wifihid-target.desktop.in   # 菜单项模板（Exec/TryExec 由安装脚本填绝对路径）
│  ├─ wifihid-target.svg    # 256×256 BreezeKeys 品牌图标（橙色底 + 树懒/HB 气球 + Wi-Fi/键盘）
│  └─ 60-uinput-wifihid.rules     # /dev/uinput 权限（MODE=0660, GROUP=input）
├─ esp/                      # Phase 7：ESP32-C3 硬件控制器（ESP-IDF 5.4 / PlatformIO，env:esp32c3）
│  ├─ platformio.ini / CMakeLists.txt / sdkconfig.defaults / partitions.csv
│  ├─ src/wh_esp_main.c      # Wi-Fi + BLE HID Host + 双串口控制台 + 发现/主机表/会话切换
│  ├─ src/bt/                # esp_hid_gap.c/h（取自 ESP-IDF esp_hid_host 示例）
│  ├─ src/core/              # 可移植核心：wh_crypto/proto/client/disc/kbd（固件与模拟器共用）
│  ├─ src/ctrl/              # Phase 8：wh_gatts.c/.h（wifihid-ctrl GATTS 控制服务：Write/Notify/CCCD/广播/分片 TX+RX）
│  └─ host/                  # wh_core_tests.c（118 项单测）+ wh_esp_sim.c（真机模拟器）
├─ android/                 # Phase 3/8：Compose App + Shizuku UserService + 独立控制终端模块
│  ├─ build-apk.ps1         # 便携 JDK17/SDK 环境调用 gradlew 构建 APK
│  ├─ gradle/libs.versions.toml
│  ├─ app/src/main/         # com.codingme.wifihid（宿主桥接 App + Shizuku UserService）
│  │  ├─ aidl/com/codingme/wifihid/bridge/IUhidBridge.aidl
│  │  └─ java/com/codingme/wifihid/{MainActivity,WifiHidApp}.kt + shizuku/ service/ ui/ net/ model/
│  └─ control/              # Phase 8：com.codingme.wifihid.control（独立控制终端 App，BLE GATT Client）
│     ├─ build.gradle.kts / proguard-rules.pro
│     └─ src/main/java/com/codingme/wifihid/control/
│        ├─ MainActivity.kt
│        ├─ model/{DeviceState,HostUri}.kt
│        ├─ ble/{BleGattProtocol,BleTransport,RealBleTransport,MockEspTransport}.kt
│        ├─ vm/ControlViewModel.kt
│        └─ ui/{ControlApp}.kt + theme/ components/{HbLogo,Common,QrScanner}.kt + screens/{Scan,Dashboard,Wifi,Keyboard,Hosts,Settings}Screen.kt
└─ tools/
   ├─ proto_probe.py        # 独立协议探针 / 异常注入器（仅标准库）
   ├─ crypto_probe.py       # 独立加密探针（纯标准库 ChaCha20-Poly1305 / KDF / 记录层）
   ├─ esp_serial.py         # ESP32-C3 串口助手（DTR/RTS=False，批量命令）
   ├─ esp_bt_pair.py        # BLE 扫描+按名称/地址 open（同一串口会话，支持 --pre）
   ├─ release/
   │  └─ bundle.py          # 本地组装发布包（dist/<version> + SHA256SUMS，不发布）
   └─ verify/
      ├─ phase1.ps1         # Phase 1 自动验证脚本
      ├─ phase2.ps1         # Phase 2 自动验证脚本
      ├─ phase3.ps1         # Phase 3 自动验证脚本（App + UserService）
      ├─ phase4.ps1         # Phase 4 自动验证脚本（Windows x64，含 SendInput 注入）
      ├─ phase5.ps1         # Phase 5 自动验证脚本（自检/接管/引导/锁/熄屏延迟/端口冲突）
      ├─ phase6.ps1         # Phase 6 自动验证脚本（加密协商 / 探针 / 加密 test 与 capture / 明文兼容）
      ├─ phase7.ps1         # Phase 7 自动验证脚本（核心单测 / 固件产物 / UDP 发现 / Sim 加密打字）
      ├─ phase8.ps1         # Phase 8 自动验证脚本（控制端单测 / Release 构建 / 真机 UI 流程 31 项）
      ├─ phase8_control_flow.py  # Phase 8 真机 UI 驱动（uiautomator，演示设备，流程 A–F）
      ├─ phase9_win.ps1     # Phase 9 Windows 目标端验证（wifihid-target.exe：GUI 子系统/--help 早退/PSK 持久化/单实例唤出 QR/托盘/QR 解码/剪贴板/客户端/退出 + CLI serve，22 项）
      ├─ DecodeQr.java      # Phase 9 ZXing core 二维码解码小工具（无 javase 依赖）
      ├─ phase9_linux.sh    # Phase 9 Linux 验证（WSL root：61 单测 + linux_tray + linux_uinput + release 构建）
      ├─ phase9_linux_desktop.sh  # Phase 9 Linux 桌面安装包验证（install/uninstall + .desktop 校验 + 单实例/日志/SIGTERM/PSK 复用，49 PASS）
      └─ win_inject.ps1     # 测试用 SendInput 注入器（键盘扫描码/鼠标/按键/滚轮）
```


## 安装与构建

命令以仓库根目录为起点。下文出现的 `D:\Project\CodingMe\breezekeys` 是示例克隆路径，请替换为自己的路径。

| 组件 | 命令 | 产物 |
|---|---|---|
| Rust Host / 桌面目标 | `cd sender && cargo fmt --all --check && cargo test && cargo build --release` | `sender/target/release/wifihid-sender[.exe]`、`wifihid-target[.exe]` |
| 原生 Host 测试（Linux） | `cmake -S native -B native/build -DWIFI_HID_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release && cmake --build native/build -j && ctest --test-dir native/build --output-on-failure` | `uhid_proto_tests`、`wh_core_tests` 等 |
| Android 桥接 App | `cd android; ./build-apk.ps1`（Windows；自动写入被忽略的 `local.properties`） | `android/app/build/outputs/apk/debug/app-debug.apk` |
| Android 控制终端 | `cd android; ./gradlew :control:testDebugUnitTest :control:assembleRelease --console=plain` | `android/control/build/outputs/apk/release/control-release.apk` |
| ESP32-C3 固件 | `cd esp; pio run -e esp32c3` | `esp/.pio/build/esp32c3/firmware.bin` |
| Linux 桌面安装 | `bash packaging/linux/install.sh --no-udev`（或省略 `--no-udev` 让脚本经 sudo 安装 udev 规则） | `~/.local/bin/wifihid-target` + `.desktop` + 图标 |

Android 构建需要 `JAVA_HOME`/`ANDROID_HOME`（脚本会尝试常见位置）；Linux 桌面安装的 `--autostart`/`--shortcut` 选项见 `packaging/linux/install.sh --help`。

**GitHub Actions**（远端仓库：[`hb-time/BreezeKeys`](https://github.com/hb-time/BreezeKeys)，Actions 页面：<https://github.com/hb-time/BreezeKeys/actions>）：当前 `main` 的 CI 5 个 job 全绿；首个开发预览版 [`v0.9.0-rc.1`](https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.1) 已发布（prerelease，debug 签名/未签名开发产物）。

- `.github/workflows/ci.yml`：Rust 格式检查 + 单测 + release 构建（Windows/Linux）、原生 Host `ctest`、Android 控制端 JVM 测试与两个 APK 构建、ESP32-C3 固件构建。
- `.github/workflows/release.yml`：推送 `v*` tag，或手动触发并填写 `tag` 输入时，构建 Windows/Linux 桌面二进制、Android APK、`firmware.bin`，生成 `SHA256SUMS` 并创建 GitHub Release；手动触发但不填 tag 时只构建 Actions artifacts，不发布。当前 APK 为 debug 签名/开发构建，正式发布前需配置 release keystore。

本地可先按 [`docs/release.md`](docs/release.md) 用 `python tools/release/bundle.py --version <label>` 组装同样的发布包到 `dist/` 并校验 `SHA256SUMS`。

> 各阶段的真机验收步骤、截图与实测记录在下方「Phase 快速开始」以及 `docs/verify-phase*.md`。

## 配置

### 配对 URI

```text
wifihid://<host>:<port>/?psk=<64 hex>&bus=<virtual|usb>[&enc=1][&name=<name>]
```

| 字段 | 说明 |
|---|---|
| `host` / `port` | 目标端 LAN 地址；桌面目标默认 `37650`，手机端由桥接 App 启动时给出 |
| `psk` | 32 字节 PSK（64 位十六进制），由手机 App 或桌面目标生成 |
| `bus` | `virtual`（双 UHID，默认）或 `usb`（USB 总线模式） |
| `enc` | `1` 时协商 ChaCha20-Poly1305 加密记录层；缺省为 v1 明文兼容 |
| `name` | 可选显示名（桌面端默认 `COMPUTERNAME`/`HOSTNAME`） |

### `wifihid-sender` CLI

```text
wifihid-sender [--uri URI | --host HOST] [--bus virtual|usb]
               [--psk-hex HEX | --psk-file PATH] [--encrypt]
               {ping|type|mouse|test|hold|capture|serve}
```

- 一次性脚本命令：`test`（打字 + 鼠标 + ping）、`ping`、`type`、`mouse`、`hold`（保持会话/测心跳）。
- `capture`：Windows `SendInput` 捕获转发或 Linux evdev 捕获；需要交互式桌面/输入权限。
- `serve`：作为 PC 目标端监听（`--port`、`--name`、`--no-smooth`、`--psk-out`、`--no-tray`、`--qr`）。
- 未提供 PSK 时 `serve` 会生成新的 32 字节 PSK 并写入 `--psk-out`（默认当前目录 `pc_target.psk`）。

### 桌面目标 `wifihid-target`

| 平台 | 状态目录（默认） | PSK | 日志 |
|---|---|---|---|
| Windows | `%LOCALAPPDATA%\WiFiHID` | `pc_target.psk` | `wifihid-target.log` |
| Linux | `$XDG_STATE_HOME/wifihid`（默认 `~/.local/state/wifihid`） | `pc_target.psk` | `wifihid-target.log` |

常用参数：`--port 37650`、`--name`、`--state-dir`、`--log-file`、`--psk-hex`、`--psk-file`、`--no-smooth`；Linux 另有 `--console`（日志回终端）、`-h/--help`。删除 `pc_target.psk` 即可轮换 PSK（已配对设备需重新配对）。

### 环境变量

`.env.example` 列出了可选的 `JAVA_HOME`、`ANDROID_HOME`、`ANDROID_SERIAL`、`CARGO_HOME`、`CARGO_TARGET_DIR`、`WIFI_HID_VERIFY_LOG` 等变量。仓库不会自动加载 `.env`，请自行导出或通过脚本参数传入。

## 使用示例

**手机 App → PC 发送端**

```bash
# 手机：启动服务并复制 URI（二维码内容）
cd sender
cargo run -- --uri "wifihid://192.0.2.10:37650/?psk=<64hex>&bus=virtual" test --pings 5
cargo run -- --uri "wifihid://192.0.2.10:37650/?psk=<64hex>&bus=virtual&enc=1" capture --mouse-hz 100
```

**桌面目标 → 手机/控制终端扫码**

```powershell
# Windows：双击（或直接运行）托盘程序后扫码/粘贴 URI
.\sender\target\release\wifihid-target.exe
# Linux：安装后从应用菜单启动，或：
~/.local/bin/wifihid-target
```

**ESP32-C3 BLE 键盘 → PC / 手机**

```text
# 串口控制台（COM3）：
wifi <SSID> <PASSWORD>     # 2.4 GHz 配网，保存到 NVS
pair 1 <PC 或手机 PSK>     # 保存主机
use 1                      # 切换到该主机；use 0 切回手机
bt scan 4                  # 扫描 BLE 键盘
bt open <index>            # 连接 BLE 键盘（如 B.O.W）
```

**控制终端配网/切换**：控制 App（`com.codingme.wifihid.control`）通过 BLE 连接 `wifihid-ctrl-<MAC4>`，在 Wi-Fi 页扫描 2.4G、输入密码，在主机页扫码或粘贴 URI 后 `host_pair` / `host_connect` / `use`。

## Phase 1 快速开始

详见 [`docs/verify-phase1.md`](docs/verify-phase1.md)。

```powershell
# 1) 构建（arm64-v8a，Android API 29+）
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1

# 2) 手机解锁并聚焦一个输入框后，运行验证脚本
cd ..
.\tools\verify\phase1.ps1 -Hold 12
```

## Phase 2 快速开始

详见 [`docs/verify-phase2.md`](docs/verify-phase2.md)。

```powershell
# 一条命令完成：构建 + 设备端单测 + 局域网鉴权/打字/鼠标/动态开关/强杀复位/SIGTERM 验证
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase2.ps1 -Serial <device>:5555
```

手工最小流程（PC 与手机同一 Wi-Fi）：

```powershell
cd native; .\build-android.ps1
adb -s <device>:5555 push build\arm64-v8a\uhid_proto_tests /data/local/tmp/
adb -s <device>:5555 push build\arm64-v8a\uhid_daemon /data/local/tmp/
adb -s <device>:5555 shell "chmod 755 /data/local/tmp/uhid_proto_tests /data/local/tmp/uhid_daemon; /data/local/tmp/uhid_proto_tests"
# 生成 PSK（64 hex）、推送并 chmod 600，然后：
adb -s <device>:5555 shell "nohup /data/local/tmp/uhid_daemon --port 37650 --psk-file /data/local/tmp/wifihid_test.psk > /data/local/tmp/uhid_daemon.log 2>&1 < /dev/null &"
# PC 侧探针（手机 IP 用 ip -4 addr show wlan0 查看）
python tools\proto_probe.py --host 192.168.2.125 --port 37650 --psk-file tools\verify\.runtime\phase2.psk selftest
```

## Phase 3 快速开始

详见 [`docs/verify-phase3.md`](docs/verify-phase3.md)。

```powershell
# 1) 构建 debug APK（Gradle wrapper + NDK CMake，生成 libuhidbridge.so 并打包）
cd D:\Project\CodingMe\breezekeys\android
.\build-apk.ps1        # -> app\build\outputs\apk\debug\app-debug.apk

# 2) 设备端准备（一次性）：Shizuku v13.6.0 + 本 App
#    HUAWEI EMUI 上 adb install 会进入应用市场滑块验证，改用 push + pm install：
adb -s <device>:5555 push <shizuku-v13.6.0.apk> /data/local/tmp/shizuku.apk
adb -s <device>:5555 shell "pm install -r -t /data/local/tmp/shizuku.apk"
adb -s <device>:5555 shell "am start -n moe.shizuku.privileged.api/moe.shizuku.manager.MainActivity"   # 启动 Shizuku 服务
adb -s <device>:5555 push app\build\outputs\apk\debug\app-debug.apk /data/local/tmp/wifihid-debug.apk
adb -s <device>:5555 shell "pm install -r -t /data/local/tmp/wifihid-debug.apk"
adb -s <device>:5555 shell "am start -n com.codingme.wifihid/.MainActivity"
#    首次在 App 中点“授权 Shizuku”并在 Shizuku 弹窗点“允许”，然后点“启动服务”

# 3) 一条命令自动验证（APK 已安装、Shizuku 已授权时无需人工介入）
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase3.ps1 -Serial <device>:5555 -SkipBuild
```

连接 URI（即二维码内容）：`wifihid://<手机IP>:<端口>/?psk=<64位hex>&bus=<virtual|usb>`；每次“启动服务”都会生成新的 32 字节 PSK，停止后从 App 与 Native 内存清除。

## Phase 4 快速开始

详见 [`docs/verify-phase4.md`](docs/verify-phase4.md)。

```powershell
# 1) 构建与单元测试
cd D:\Project\CodingMe\breezekeys\sender
cargo test
cargo build --release          # -> target\release\wifihid-sender.exe

# 2) 在 App 里点“启动服务”，复制界面上的 URI（或直接用脚本自动读取）
$exe = "D:\Project\CodingMe\breezekeys\sender\target\release\wifihid-sender.exe"
$uri = "wifihid://192.168.2.125:37650/?psk=<64 位 hex>&bus=virtual"
& $exe --uri $uri test --settle-ms 1600 --pings 5      # 自动：打字 ok + 鼠标正方形 + PING
& $exe --uri $uri capture --mouse-hz 100 --trace       # 实体键鼠控制手机（Ctrl+C 退出，自动释放按键）

# 3) 一条命令全自动验证（Windows x64；会注入测试键鼠，结束后停止桥接服务）
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase4.ps1 -Serial <device>:5555 -SkipBuild
```

连接 URI：`wifihid://<手机IP>:<端口>/?psk=<64位hex>&bus=<virtual|usb>`。`capture` 需要 Windows 交互式桌面；Linux 用户可使用 evdev 后端（需 root 或 `input` 组）；其它平台可使用脚本化 `ping/type/mouse/test/hold`。`capture` 默认 `--keepalive-ms 250`（熄屏时保持低延迟，`0` = 仅 2 s 常规心跳）。

## Phase 5 快速开始

详见 [`docs/verify-phase5.md`](docs/verify-phase5.md) 与 [`docs/rom-setup.md`](docs/rom-setup.md)。

- App（0.5.0）状态卡新增“环境自检”行与按钮：在 UserService（uid 2000/0）内检查 `/dev/uhid` 可读写，失败时显示含 uid/errno/节点权限的中文提示并阻止启动；底部新增“兼容与启动引导”卡片（HyperOS / ColorOS / OriginOS / EMUI / 原生 / 无线调试安全选项 / 常见问题）。
- 运行期间 `KeepAliveService` 持有 `WifiLock(WIFI_MODE_FULL_LOW_LATENCY)` 与 `PARTIAL_WAKE_LOCK`，停止服务时释放。
- 端口被占用时界面显示 `启动失败：端口绑定失败（bind(...): Address already in use）`，释放端口后可直接重试。

```powershell
# APK 构建（0.5.0）
cd D:\Project\CodingMe\breezekeys\android; .\build-apk.ps1
# 全自动加固验证（app 0.5.0 已安装并已授权；会临时占用 37650、执行接管探针与熄屏 15s 延迟测量）
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase5.ps1 -Serial <device>:5555
```

> **升级提示（EMUI）**：通过 `adb install` / `pm install -r` 更新已安装的 APK 可能被华为应用市场安全检测拦截（滑块人工验证）；被拦截时可完成一次滑块，或卸载后全新安装（随后需在 Shizuku 弹窗重新点“始终允许”）。详见 `docs/verify-phase5.md` 第 4 节。

## Phase 6 快速开始

详见 [`docs/verify-phase6.md`](docs/verify-phase6.md)。

Phase 6 在鉴权成功后增加**可选的端到端加密记录层**（ChaCha20-Poly1305），默认关闭以保持 v1 明文兼容：

- App（0.6.0）“启动设置”卡片底部新增 **启用会话加密（ChaCha20-Poly1305）** 开关；开启后二维码/URI 末尾追加 `&enc=1`，启动的 UserService 仍只通过 AIDL 拿到 PSK，密钥派生与记录加解密全部在 Native 层完成（按键数据不过 Binder）。
- Sender 读取到 `enc=1` 即自动协商；手工指定 PSK 时也可加全局 `--encrypt`。
- 每连接独立密钥：`PRK=HMAC-SHA256(PSK, "wifihid/v1/session-key"||auth_nonce)`，`Kc2s/Ks2c=HMAC-SHA256(PRK,"c2s"/"s2c"||0x01)`；记录 `57 4B | 81 | 7F | Length | Seq(u64) | Ciphertext | Tag(16)`，AAD 覆盖前 14 字节头，序号严格 +1；任何校验/序号失败或加密会话内出现明文帧 → 协议违规 → 全零释放 → 关闭。

```powershell
# APK 构建（0.6.0, USER_SERVICE_VERSION=5）
cd D:\Project\CodingMe\breezekeys\android; .\build-apk.ps1
# Sender 构建（新增 chacha20poly1305 依赖）
cd ..\sender; cargo test; cargo build --release

# 手工体验：App 打开加密开关并启动服务，复制带 enc=1 的 URI
$exe = "D:\Project\CodingMe\breezekeys\sender\target\release\wifihid-sender.exe"
& $exe --uri "wifihid://192.168.2.125:37650/?psk=<64位hex>&bus=virtual&enc=1" ping --count 5
# [sender] authenticated (..., transport=ChaCha20-Poly1305 encrypted records)

# 只做了算法/探针自检（无需设备）
python tools\crypto_probe.py vector

# 一条命令全自动验证（Windows x64；App 0.6.0 已安装并已授权）
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase6.ps1 -Serial <device>:5555
```

## Phase 7 快速开始（ESP32-C3 硬件控制器）

详见 [`docs/verify-phase7.md`](docs/verify-phase7.md)。

**硬件前提**：**ESP32-C3 只有 Wi-Fi + Bluetooth LE（BLE 5.0），没有 Classic BT（BR/EDR）**，因此配套键盘必须是 **BLE HID 键盘**（蓝牙 4.0/5.0 的 BLE 键盘；纯 Classic 老键盘不支持）。ESP8266 更是没有蓝牙射频，无法使用。固件基于 ESP-IDF 5.4（`esp_hid` BLE HID Host + Bluedroid），目标环境 `env:esp32c3`，默认板型 `esp32-c3-devkitm-1`（4 MB flash），其它 C3 板可在 `esp/platformio.ini` 改 `board`（如 `esp32-c3-devkitc-02`、`airm2m_core_esp32c3`、`lolin_c3_mini`、`seeed_xiao_esp32c3`）。

- 功能：ESP32-C3 作为 BLE HID Host 配对 BLE 键盘/触控板 → 通过 Wi-Fi 把键盘/鼠标报告转发给已启动 BreezeKeys 桥接的 **Android 手机** 或 **Windows PC 目标**（`wifihid-sender serve`）；UDP 37652 广播发现两类目标；串口 `scan/list/pair/use/connect/disconnect/status/bt/key/mouse` 管理最多 8 个目标；**每目标独立持久会话**：`connect <idx>` 可让 PC 与手机同时保持 ChaCha20-Poly1305 加密会话，`use <idx>` 瞬时切换（释放旧目标按键，不重连）。
- 触控板：BOW 触控板 `report_id=3, len=7`（`buttons, dx i16, dy i16, wheel, hwheel`）直通 `MOUSE_REPORT`；PC 目标默认开启 125 Hz 指针平滑泵（每 8 ms 走剩余位移约 55%，按键/滚轮立即；`--no-smooth` 可关），掩盖 BLE 触控板 12–50 Hz 低报告率与 Wi-Fi 抖动。
- PC 目标：`wifihid-sender serve --psk-file <psk> --port 37650 --name PC-Target` 实现 UDP 发现应答 + Wire Protocol v1 服务端 + Windows `SendInput`/`SetCursorPos` 注入（Phase 9 起默认带系统托盘与配对二维码窗口，Linux 端用 `/dev/uinput` 虚拟键鼠 + D-Bus 托盘，见下文 Phase 9 与 `docs/verify-phase9.md`）；需一次性管理员放行防火墙入站（或首次运行弹窗允许）。**长按重复**：PC 端加 500 ms 延迟 / 33 ms 间隔（~30 次/秒）typematic 重复泵（Backspace/方向键可连续删除/移动，10 个 `a` 后按住 Backspace 0.68 s → `aaa`）；手机端由 Android 输入系统原生重复（同样实测 `aaa`）。
- ESP32-C3 架构适配：单核 RISC-V、BLE-only；`CONFIG_BT_BTC_TASK_STACK_SIZE=8192` / `BTU=6144`（GATTC 服务发现防爆栈）；有界 BLE 扫描 `wh_ble_scan_bounded`；`bt open` 后台任务 + 15 s 看门狗重启；NVS 保存 Wi-Fi/主机/PSK；**一块固件兼容两种串口**（UART0 GPIO20/21 与原生 USB Serial/JTAG GPIO18/19，输出镜像两路、命令两路读取）。BOW 每次重进配对模式会换 BLE 地址，当前需手动 `bt scan → bt open <idx>`（自动回连已禁用）。
- 手机端 App **0.6.1**（`USER_SERVICE_VERSION=6`）新增 UDP 37652 发现应答（不含 PSK）与 `MulticastLock`。

```powershell
# 1) 原生核心 + Android 模拟器（wh_core_tests 118 checks / wh_esp_sim）
cd D:\Project\CodingMe\breezekeys\native; .\build-android.ps1 -Abi arm64-v8a -BuildType Release
# 2) App 0.6.1
cd ..\android; .\build-apk.ps1
# 3) Rust Sender（含 PC 目标 serve 与托盘 exe；Windows 53 / Linux 61 tests）
cd ..\sender; cargo test; cargo build --release
# 4) ESP32-C3 固件（PlatformIO + ESP-IDF 5.4；首次会自动下载 riscv32 工具链）
cd ..\esp
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32c3
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32c3 -t upload --upload-port COM3
# 5) 串口助手（打开时 DTR/RTS=False；同一会话执行命令）
$spy = "$env:USERPROFILE\.platformio\penv\Scripts\python.exe"
& $spy ..\tools\esp_serial.py --port COM3 --read-sec 5.5 --cmd "status" --wait 2
# 串口：wifi <2.4G ssid> <pass> → scan → pair 0 <手机 PSK> → use 0
#       bt scan 4 → bt open <idx>（选 name="B.O.W"）→ 打字/滑触控板
#       PC 目标：pair 1 <PC PSK> → use 1（手机会话保持在线，切换瞬时）
# 6) PC 目标服务（另开终端；首次需允许防火墙/UAC 入站）
cd ..\sender
.\target\release\wifihid-sender.exe --psk-file ..\tools\verify\.runtime\p7_pc.psk serve --port 37650 --name PC-Target
# 7) 无实体板时的自动验证：核心单测 + 固件产物/配置 + 发现 + 加密/明文 Sim 打字
cd ..
.\tools\verify\phase7.ps1 -Serial <device>:5555
```

> 实测结论（2026-12-22）：ESP32-C3 实体板（COM3 原生 USB Serial/JTAG）已烧录；BOW 折叠 BLE 键盘（`UUID 0x1812`、`appearance 0x03c1`）输入 → 手机 `EditText == 确实是`、PC 文本框 `queshi/jjjw`；触控板报告 → PC 光标/鼠标注入；Wi-Fi 抖动下 PC 平滑泵使指针“**平滑多了 不卡了 很连续**”；长按 Backspace 在手机与 PC 均自动重复（实测 `aaa`）。K480 是 Classic BT 不可用。BLE 配对：`python tools\esp_bt_pair.py --port COM3 --name "B.O.W" --pre "connect 0" --hold 300`（先让键盘进入配对模式）；PC 目标自动测试：`python tools\crypto_probe.py e2e --host 127.0.0.1 --port 37650 --psk-file tools\verify\.runtime\p7_pc.psk`（6/6）。
>
> **驱动屏幕的 Flash/RAM 预算**（详见 `docs/verify-phase7.md` §9）：app 分区剩余约 **785 KB**，4 MB Flash 还有 **2 MB 未分区**（可扩 app 到 3 MB 或划 `assets` 分区）；SSD1306 单色 OLED 需 ~20–40 KB、240×240/320 SPI 彩屏需 ~60–120 KB + 局部刷新缓冲（约 19–38 KB RAM，避免 115–150 KB 整屏缓冲），**Flash 足够，RAM 需用局部缓冲**。

## Phase 8 快速开始（BreezeKeys Control Terminal）

详见 [`docs/verify-phase8.md`](docs/verify-phase8.md)（界面/状态模型/验证记录）与 [`docs/control-gatt.md`](docs/control-gatt.md)（`wifihid-ctrl` GATT 协议 v1）。

- 形态：**独立 Android App**（`com.codingme.wifihid.control`，Kotlin + Jetpack Compose Material 3 + MVVM/StateFlow），BLE GATT Client；控制链路不依赖 Wi-Fi，未配网即可完成配网/键盘配对/主机切换。
- 7 大页面：BLE 扫描连接、Dashboard（S1 / S1 变体 / S2 / S3 + 核心状态卡 + 快速切换条）、Wi-Fi 配网（2.4G 扫描 + 底部抽屉密码 + 分步进度 + 成功/失败/忘记）、BLE 键盘（指引 + 扫描候选 + B.O.W 连接/断开/忘记/重新配对）、主机发现与配对（UDP 37652 列表 + 扫二维码/粘贴 `wifihid://` URI + 手动 64 位 PSK）、切换与管理（在线/离线分组、`use <idx>` 瞬时切换、连接/断开/重新配对/删除、目标离线「重连并切换」）、设置与诊断（MAC/IP/Flash/Heap/运行时间/在线连接、重启、恢复出厂二次确认、演示异常注入、GATT 通信日志）。
- 视觉：HB Design Tokens（`#FF8000` / `#1E1E24` / `#FFF3E6` 等）、Fredoka + Plus Jakarta Sans + JetBrains Mono 可变字体、Canvas 绘制「树懒拉气球 + HB」标志与橙色几何斜切 Hero 卡。
- 传输：`RealBleTransport`（扫描过滤、服务发现、CCCD 写完成后 `requestMtu(247)`、MTU 247→244 B 分片、写队列、通知重组、0.5–5 s 退避自动重连）与 `MockEspTransport`（协议级 ESP32-C3 模拟器，内置密码错误/超时/非 HID/扫描为空/PSK 轮换/断线重连等注入）共用同一套 JSON 编解码与状态机。
- ESP32-C3 固件：`esp/src/ctrl/wh_gatts.c/.h` 实现 `wifihid-ctrl` GATTS（Write `…0002` / Notify `…0003` / CCCD，广播 `wifihid-ctrl-<MAC 末 4 位>`，2 KB RX + 24 帧 TX 队列，按 MTU−3 分片、CONF 限速、拥塞重试 2 s）；`esp/src/wh_esp_main.c` 控制协议段复用现有 Wi-Fi / BLE HID / 主机表 / 会话逻辑，`ctrl_task` 解析帧并执行扫描，主循环独占状态并推送 `state`（RTT 抖动去抖）与 `*_status` 事件。`CONFIG_BT_GATTS_ENABLE=y`（GATTC 保持开启）。
- 构建与验证：

```powershell
# 1) 控制 App：15 tests + Release APK（R8，≈3.9 MB）
cd D:\Project\CodingMe\breezekeys\android
$env:JAVA_HOME = "<path-to-jdk17>"   # 可选；脚本会自动探测
.\gradlew.bat :control:testDebugUnitTest :control:assembleRelease --console=plain
# 安装到手机（EMUI 需在手机上点「风险提示 → 继续安装」；必要时临时禁用 appmarket 再恢复，见 docs/verify-phase8.md §8）
adb -s <device>:5555 install -r control\build\outputs\apk\release\control-release.apk
# 2) 演示模式自动化验证（模拟 ESP，31 项）
cd ..; .\tools\verify\phase8.ps1 -Serial <device>:5555

# 3) ESP32-C3 控制固件（真实 BLE 控制服务；GATTS+GATTC 并发）
cd esp
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32c3
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32c3 -t upload --upload-port COM3
# 串口助手确认：service started (write=0x002a notify=0x002c cccd=0x002d) / 广播 wifihid-ctrl-<MAC4> / 控制台 ctrl 状态
```

> 实测结论（2026-12-23）：控制 App 与 ESP32-C3 真实 BLE 联调通过（详见 `docs/verify-phase8.md` §9）——App 真实扫描到 `wifihid-ctrl-<MAC4>` 并连接，CCCD 开启、**MTU 247**，`get_state` 显示真实 S2 仪表盘（Wi-Fi `LabNet-2.4 / 192.168.2.244 / -23 dBm`、活动主机 `PC-Target`）；真实 2.4G 扫描列出附近热点，`wifi_connect` 配网成功；主机发现页对 `PC-Target` 重新配对并连接 → PC 目标日志 `authenticated (HMAC-SHA256)` / `switched to encrypted transport (ChaCha20-Poly1305)` / `DEV_CONFIG keyboard=on mouse=on`，`use` 切换后 App 显示「在线 · 活动中」与真实 RTT（20–50 ms）；真实 `kbd_scan` 列出 21 台 BLE 设备并将 `B.O.W` 标记为 HID。真实 BLE 键盘从控制 App attach（S2→S3）需先让 BOW 进入配对模式（本轮在非配对模式下尝试连接触发既有 15 s `bt_open` 看门狗，未完成该步物理复测）。
>
> 演示模式入口在扫描连接页的「真实 BLE / 演示设备」分段切换；异常注入场景在设置页「演示与异常注入」（仅演示模式）。

## Phase 9 快速开始（Windows / Linux 桌面目标端：托盘 + 二维码 + 驱动）

详见 [`docs/verify-phase9.md`](docs/verify-phase9.md)（架构、构建与全部验证记录）。桌面端：**Windows 直接双击独立托盘程序 `wifihid-target.exe`**（Win32 托盘 + GDI 二维码窗口 + SendInput）；**Linux 用 `packaging/linux/install.sh` 装成桌面程序**（应用菜单项双击即用；纯 Rust D-Bus StatusNotifierItem/dbusmenu 托盘 + `/dev/uinput` 虚拟键鼠），两平台都写状态目录日志并保证单实例。也可用 `wifihid-sender serve` CLI 模式。Android 端本阶段沿用现有 `com.codingme.wifihid` App（控制终端仍用 Phase 8 的 `com.codingme.wifihid.control` 扫码/粘贴 URI 配对）。

```powershell
# 1) 构建（Windows）
cd D:\Project\CodingMe\breezekeys\sender
cargo test; cargo build --release
#    产物：target\release\wifihid-target.exe   ← 推荐，双击即用的托盘 exe（无控制台窗口，955 KB）
#          target\release\wifihid-sender.exe   ← CLI：ping/type/mouse/hold/capture 与 serve（带控制台）
# 2) Windows 桌面目标端：直接双击 wifihid-target.exe 即可（放桌面快捷方式也行，无需参数）
.\target\release\wifihid-target.exe
#    - 启动后直接驻留系统托盘：橙色点=等待配对，绿色点=已连接；鼠标悬停看 tooltip
#    - 双击托盘图标 / 右键「显示配对二维码」打开 QR 窗口；右键「复制配对 URI」/「退出」
#    - 首次自动生成并保存 PSK：%LOCALAPPDATA%\WiFiHID\pc_target.psk；之后复用（删它即轮换 PSK）
#    - 日志：%LOCALAPPDATA%\WiFiHID\wifihid-target.log
#    - 再次双击不会启动第二个服务，而是唤出已运行实例的二维码窗口
#    - 可选参数：--port 37650 --name PC-Target --psk-hex <64hex> --state-dir <dir> --log-file <path>
#    - 首次运行若弹防火墙提示请允许「专用网络」入站（TCP 37650 / UDP 37652）
# 3) 等价 CLI 模式（带控制台；--no-tray 纯控制台，--qr 启动打印终端二维码）
.\target\release\wifihid-sender.exe --psk-file .\pc_target.psk serve --name PC-Target --port 37650
# 4) 自动验证（托盘 exe：GUI 子系统/--help 早退/PSK 持久化/单实例唤出 QR/托盘/二维码解码/剪贴板/本地客户端鉴权/退出/复用 PSK + CLI serve，22 PASS）
cd ..
.\tools\verify\phase9_win.ps1
```

```bash
# Linux（WSL2 Debian 已验证；真实桌面发行版用 packaging/linux/install.sh 一键安装）
cd breezekeys/sender && cargo build --release

# 推荐：安装为桌面程序（双击即用；应用菜单 + 图标，可选自启/桌面快捷方式）
bash ../packaging/linux/install.sh                  # 普通用户：会用 sudo 装 /dev/uinput 规则、加 input 组
bash ../packaging/linux/install.sh --no-udev        # 只装用户级文件（不需要 root）
bash ../packaging/linux/install.sh --autostart --shortcut   # 登录自启 + 桌面启动器
#   之后从应用菜单点「BreezeKeys 目标端」；日志/PSK 在 ~/.local/state/wifihid/；
#   重复启动不会起第二个服务，只会打开已运行实例的配对二维码（SIGTERM/SIGINT 优雅退出）
bash ../packaging/linux/uninstall.sh                # 卸载（保留 PSK/日志；--purge 连它们一起删）
#   托盘：需要图形会话的 StatusNotifierWatcher（KDE Plasma 内置；GNOME 装 AppIndicator 扩展）
#   左键=显示二维码（$XDG_RUNTIME_DIR/wifihid-pairing-qr-<pid>.svg + xdg-open）；中键/菜单=复制 URI（wl-copy/xclip/xsel）

# 手动 / CLI 方式（带控制台与终端二维码；--no-udev 时按 packaging/linux/60-uinput-wifihid.rules 放行 /dev/uinput）
./target/release/wifihid-sender serve --name Linux-Target --port 37650
./target/release/wifihid-sender --psk-file pc_target.psk serve --no-tray --qr   # 无桌面/WSL

# WSL root 一键验证：
wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux.sh          # 61 单测 + linux_tray + linux_uinput + release
wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux_desktop.sh  # 桌面安装包 49 PASS（假 HOME + 私有 D-Bus）
```

> 实测结论（2026-12-23，详见 `docs/verify-phase9.md`）：`wifihid-target.exe` 为 GUI 子系统（PE subsystem=2，双击无控制台窗口）；零参数首次启动自动生成 `pc_target.psk` 且 URI 中 `psk=` 与文件一致，再次启动复用同一 PSK/URI；重复启动退出码 0 并弹出既有实例的二维码窗口（日志启动条目 1→1）；Windows 托盘（200% DPI，WLAN `192.168.2.204`）窗口与图标就绪（`Shell_NotifyIconGetRect` HRESULT 0）、二维码窗口截图（`tools/verify/.runtime/p9_win_qr_window.png`，960×1400）经 ZXing 解码得到 `wifihid://192.168.2.204:37650/?psk=…&bus=virtual&enc=1` 与目标 URI 完全一致、剪贴板一致；真实 ESP32-C3 串口 `use 1` 后自动连接并完成 HMAC 鉴权 → ChaCha20-Poly1305 → `DEV_CONFIG keyboard=on mouse=on`，托盘状态依次变为「已连接…明文·待配置 → ChaCha20 加密·已配置 → 键盘+鼠标 → 等2个会话 → 单会话」；Linux 端 `linux_tray` 集成测试在私有 D-Bus + Mock StatusNotifierWatcher 下验证注册/属性/菜单/信号/QR SVG 矩阵/菜单事件/退出；`linux_uinput` 从真实 `/dev/input/event0` 回读到 `aA`（含 Shift）按键序列与 125 Hz 平滑鼠标 160 px + 左键点击事件；Linux 桌面安装包（`packaging/linux` 的 install/uninstall、`.desktop`、SVG 图标、自启、桌面快捷方式）在假 HOME + 私有 D-Bus 下 **49 PASS / 0 FAIL**：`desktop-file-validate` 无错误，`wifihid-target` 日志写入 `$XDG_STATE_HOME/wifihid/wifihid-target.log`、首次自动生成 PSK 并复用、第二次启动退出码 0 且首实例打开二维码 SVG（日志启动条目始终 1、单进程/单监听）、`SIGTERM`/`SIGINT` 优雅退出、默认卸载保留 PSK/`--purge` 一并删除。配对 URI 含明文 PSK（与现有 App 二维码一致），请勿泄露截图/日志。


## 限制与路线图

### 已知限制

- **平台范围**：托盘/桌面目标仅 Windows 与 Linux；macOS 等平台请用 `wifihid-sender serve --no-tray`。Linux 需要会话 D-Bus + StatusNotifierWatcher，headless/WSL 请用 CLI 模式。
- **未在真实桌面环境验证**：Linux 面板渲染/点击、真实 `xdg-open` 与剪贴板工具的成功路径、GNOME/KDE 从应用菜单首次启动，仅在 WSL 的私有 D-Bus + 假 HOME 中验证（安装包 49 PASS）；首次在真实发行版上点一次菜单项即可确认。
- **BLE 键盘配对**：BOW 折叠键盘每次重新配对会更换 BLE 地址，需手动 `bt scan → bt open <idx>`；S2→S3 的真实 attach 复测仍需键盘进入配对模式。
- **手机摄像头扫码**：二维码经 ZXing 离线解码与 URI 粘贴路径验证；实体手机摄像头对屏幕扫码未在 Phase 9 重测。
- **Windows 托盘交互**：自动化会话处于非交互桌面，图标/二维码窗口/处理函数已验证，但真实右键菜单/双击手感需人工确认一次。
- **安全边界**：v1 明文模式仅适合可信 LAN；加密模式无前向保密，PSK 泄露可解密历史流量；URI/二维码含明文 PSK，请勿截图外传。
- **发布签名**：控制 App 的 release 构建目前复用 debug 签名，公开分发前必须配置正式 keystore。
- **版权主体**：`LICENSE` 的版权行是待填写占位符，公开发布前需由项目所有者确认。

### 路线图（近期）

- 在真实 GNOME/KDE 桌面完成托盘、菜单与二维码/剪贴板的端到端验收。
- 完成 BOW 键盘 S2→S3 attach 与手机相机扫码的真机复测。
- 建立统一的版本/发布流程（签名 APK、firmware.bin、桌面二进制）与 GitHub Release 说明。
- 视需要在 CI 增加 ESP-IDF 固件构建（当前 CI 不下载完整 PlatformIO 工具链）。


## 文档索引

| 文档 | 内容 |
|---|---|
| [`docs/protocol-v1.md`](docs/protocol-v1.md) | Wire Protocol v1、会话状态机、超时与安全模型 |
| [`docs/control-gatt.md`](docs/control-gatt.md) | `wifihid-ctrl` GATT 控制协议 v1 |
| [`docs/rom-setup.md`](docs/rom-setup.md) | 各 ROM 的 Shizuku 启动、保活与无线调试引导 |
| [`docs/verify-phase1.md`](docs/verify-phase1.md) … [`docs/verify-phase9.md`](docs/verify-phase9.md) | 各阶段验收标准、真机记录与证据 |
| [`docs/release.md`](docs/release.md) | 版本策略、CI/Release 产物、签名状态、本地打包与发布检查清单 |
| [`design/README.md`](design/README.md) | 品牌资产、设计令牌、色表、Logo 用法与再生成步骤 |
| [`AGENTS.md`](AGENTS.md) | 代码代理须知：不变量、构建/测试、提交规则 |
| [`CONTRIBUTING.md`](CONTRIBUTING.md) | 开发流程、风格与安全要求 |
| [`CHANGELOG.md`](CHANGELOG.md) | 变更记录 |
| [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | 第三方组件与许可证文本 |

## 安全边界（先行说明）

- 传输层默认为明文 TCP（v1 兼容），PSK 只用于挑战-应答鉴权（`HMAC-SHA256(PSK, 32B Nonce)`），不提供链路加密；请仅在可信局域网使用。
- Phase 6 提供**可选**端到端加密（ChaCha20-Poly1305，App 开关或 URI `enc=1` / Sender `--encrypt`）：每连接独立密钥（由 PSK 派生，不直接使用 PSK 加密数据）、记录头作 AAD、严格序号防重放、篡改即全零释放；开启后窃听者只能看到记录长度与方向。未提供前向保密（PSK 泄露可解密历史流量）与客户端身份区分。详见 [`docs/protocol-v1.md`](docs/protocol-v1.md) 第 2.3 / 6 节。
- 本仓库的文档、测试与脚本中的实验室标识（Wi-Fi SSID/密码、PSK、MAC、设备序列号、用户名路径）均已替换为示例值或运行时随机值；请勿在 issue/PR 中提交真实凭据。
- 手机桥接 App 的 PSK（32 字节随机数）由 App 生成，仅通过 AIDL `start()` 传递一次，不写日志、不写入命令行参数；会话密钥在连接释放时清零。桌面目标（`wifihid-target`）为便于配对会把完整 URI（含 PSK）写入 `<state>/wifihid-target.log` 并生成二维码 SVG，这些文件和 `pc_target.psk` 都应按凭据保管。Phase 7 的 UDP 37652 发现应答只含设备名/端口/总线/加密能力，不含 PSK；首次配对需通过串口输入 URI 中的 PSK，ESP 侧 PSK 保存在 NVS（建议给 ESP32 开启 flash 加密）。

## 许可证

本项目采用 **MIT License**，见 [`LICENSE`](LICENSE)。`LICENSE` 的版权主体目前是待填写占位符，公开发布前需由项目所有者确认。

第三方组件（ESP-IDF 示例、AndroidX/Compose、Shizuku、ZXing、Gradle、内置字体等）的许可证与完整文本见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 和 `LICENSES/`。新增依赖/资产前请确认其许可证与本项目 MIT 兼容。
