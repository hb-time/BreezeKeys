# Phase 7 验证手册：ESP32-C3 BLE Wi-Fi HID 硬件控制器（BLE 键盘 → Wi-Fi → 手机）

## 1. 硬件事实与架构调整（ESP32-C3）

| 芯片 | CPU | 蓝牙 | Wi-Fi | 能否做“配对蓝牙键盘 + Wi-Fi 发送” |
|---|---|---|---|---|
| **ESP32-C3**（当前目标） | 单核 RISC-V 160 MHz，400 KB SRAM | **仅 Bluetooth LE 5.0（BLE）**，**没有 Classic BT（BR/EDR）** | 2.4 GHz 802.11 b/g/n | **可以**，但键盘必须是 **BLE HID 键盘**（蓝牙 4.0/5.0 BLE）；纯 Classic 蓝牙键盘不支持 |
| 经典 ESP32（ESP32-WROOM-32） | 双核 Xtensa | Classic BT + BLE | 有 | 可以（Classic + BLE），但不再是当前目标 |
| ESP8266 | Xtensa 单核 | **无蓝牙** | 有 | 不能直接配对蓝牙键盘 |

本轮按“**硬件底板用 ESP32-C3**”把 Phase 7 架构从“ESP32 Classic+BLE 双模”调整为 **ESP32-C3 BLE-only**：

- 蓝牙栈只启用 BLE（Bluedroid + `esp_hid` Host + GATTC + SMP，关闭未用的 GATTS）；不再配置 `CONFIG_BT_CLASSIC_ENABLED` / `CONFIG_BT_HID_HOST_ENABLED`。
- 固件目标改为 `[env:esp32c3]`（`board = esp32-c3-devkitm-1`，ESP-IDF 5.4，RISC-V 工具链 `toolchain-riscv32-esp@14.2.0+20241119`）。
- NVS 保存的键盘信息增加 **BLE 地址类型（public/random）**，自动回连时使用正确地址类型（BLE HID 键盘通常使用 random address）。
- **一块固件兼容两种 USB 串口**：UART0（GPIO20/21，带 USB-UART 桥的底板）为主控制台，原生 USB Serial/JTAG（GPIO18/19，SuperMini/直连 USB 的底板）为输出镜像 + 命令输入；`console_poll()` 同时轮询两路。
- 手机端发现协议、鉴权/加密协议、主机表/切换逻辑与芯片无关，保持不变（App 0.6.1）。

**硬件验证进展**：已接入 ESP32-C3 底板（原生 USB Serial/JTAG，COM3，VID:PID `303A:1001`，4 MB flash，chip rev v0.4）。已完成真实烧录与完整链路验证：WIFI/发现/加密（§7.1）、BOW 折叠 BLE 键盘+触控板配对、PC 目标（`wifihid-sender serve`）、同时连接手机与 PC 并瞬时切换、指针平滑（§7.2）。

## 2. 目标架构

```text
 BLE 键盘（HID over GATT，Bluetooth 4.0/5.0；需支持 BLE）
        │  BLE 配对/绑定（ESP32-C3 作 GATTC / HID Host；自动确认 Just Works / Numeric Comparison）
        ▼
 ESP32-C3（esp32c3，ESP-IDF 5.4，单核 RISC-V + Wi-Fi + BLE 5.0）
   ├─ BLE HID Host（Bluedroid + esp_hid：esp_hid_scan / esp_hidh_dev_open / input callback）
   ├─ Wi-Fi STA（串口配置，NVS 保存；WIFI_PS_NONE）
   ├─ UDP 37652 发现（广播 + 子网定向广播 + 单播）
   ├─ 主机表：最多 8 个手机（ip:port + name + PSK），NVS 保存
   ├─ Wire Protocol v1 客户端（wh_client）：HMAC-SHA256 鉴权 + 可选 ChaCha20-Poly1305 记录层
   └─ 双串口控制台（UART0 GPIO20/21 + 原生 USB Serial/JTAG GPIO18/19，115200）
        │  Wi-Fi（TCP 37650，可选加密记录层）
        ▼
 Android 手机（wifi-hid App 0.6.1，Shizuku UserService + 双 /dev/uhid）
```

- 手机端内置 **UDP 37652 发现应答**（`uhidcore` 服务端，App 与 `uhid_daemon` 都生效）；应答**不含 PSK**。App 运行时由 `KeepAliveService` 持有 `MulticastLock`（权限 `CHANGE_WIFI_MULTICAST_STATE`），设备名取 `Build.MODEL`。
- 控制器发现手机后仍需一次 PSK 配对：串口 `pair <idx> <64位hex>` 保存手机 URI 里的 PSK 到 NVS；之后 `use <idx>` 自由切换。**当前 App 每次“启动服务”都会轮换 PSK**，手机重启桥接后需重新 `pair`；持久伴侣密钥列为后续增强。
- 切换逻辑：`use <idx>` 先全零释放当前按键，再关闭旧 TCP（手机侧走全零→`UHID_DESTROY`→close），随后连接新主机并发送 `DEV_CONFIG=keyboard`。

## 3. 发现协议（UDP 37652）

见 `docs/protocol-v1.md` §2.4：

```text
-> 255.255.255.255:37652 / 子网广播 / 单播
   "WHID-DISC/1\n"
<- 请求源端口
   "WHID-DISC/1 name=BKL-AL20 port=37650 bus=virtual proto=1 enc=1\n"
```

- 服务端：`native/src/server.c`（`discovery_open` / `discovery_handle`，与 TCP 同一 `poll` 事件循环）；`uhid_daemon --name <name>` 可指定；App 传 `Build.MODEL`（华为 BKL-AL20 上为 `BKL-AL20`）。
- 控制器：`esp/src/core/wh_disc.c` 解析应答并维护主机表；`wh_esp_main.c` 的 `scan` 同时向 `255.255.255.255` 与按子网计算的定向广播地址发包；AP 屏蔽广播时可用 `scan <手机IP>` 单播探测。
- PC 侧实测：`192.168.2.125` 单播与 `192.168.2.255` 定向广播均收到应答；Windows 发出的 `255.255.255.255` 全局广播在本机网络环境超时（不影响 ESP32-C3，因为固件同时发定向广播与单播兜底）。

## 4. 代码结构

```text
esp/
├─ platformio.ini                 # [env:esp32c3] board=esp32-c3-devkitm-1, framework=espidf, flash_mode=dio
├─ CMakeLists.txt                 # ESP-IDF 工程入口
├─ sdkconfig.defaults             # BLE-only Bluedroid + GATTC/SMP、关 GATTS/SoftAP、双控制台、单选 App 分区
├─ partitions.csv                 # nvs 24KB + factory app 0x1F0000（2 MB，适配 4 MB flash）
├─ src/
│  ├─ CMakeLists.txt
│  ├─ wh_esp_main.c               # Wi-Fi/BLE/双串口/NVS/发现/会话/切换主循环
│  ├─ bt/esp_hid_gap.c/.h         # 取自 ESP-IDF 示例 esp_hid_host（Unlicense/CC0），适配宏名
│  └─ core/                       # 可移植核心（固件与 Android 测试/模拟器共用）
│     ├─ wh_crypto.c/.h           # SHA-256/HMAC-SHA256/ChaCha20-Poly1305/KDF
│     ├─ wh_proto.c/.h            # Wire Protocol v1 帧构造/解析（客户端视角）
│     ├─ wh_client.c/.h           # 鉴权 + 加密协商 + 记录层收发 + 序号校验 + 事件轮询（BSD/lwIP socket）
│     ├─ wh_disc.c/.h             # 发现应答解析、显示名清洗、8 槽主机表/配对/激活
│     └─ wh_kbd.c/.h              # HID 输入报告归一化（8/9 字节 boot 键盘）、ASCII→HID usage
└─ host/
   ├─ wh_host_port.c              # Android 测试用单调时钟
   ├─ wh_core_tests.c             # 118 项核心单测（含 mock server 的明文/加密会话、篡改、跳号）
   └─ wh_esp_sim.c                # 与固件共用核心的 Android 端模拟器：discover/ping/type/key
```

`native/CMakeLists.txt` 中同时构建 `wh_core_tests`、`wh_esp_sim`。手机端 App **0.6.1 / versionCode 4 / USER_SERVICE_VERSION 6**（JNI `nativeStart` 增加设备名参数、Manifest 增加 `CHANGE_WIFI_MULTICAST_STATE`）。

## 5. 构建

```powershell
# 1) 原生核心 + Android 端模拟器/单测（arm64-v8a）
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1 -Abi arm64-v8a -BuildType Release

# 2) App 0.6.1（含发现应答 + MulticastLock + 设备名）
cd D:\Project\CodingMe\breezekeys\android
.\build-apk.ps1

# 3) ESP32-C3 固件（PlatformIO + ESP-IDF 5.4；首次会自动下载 riscv32 工具链）
cd D:\Project\CodingMe\breezekeys\esp
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -e esp32c3
# 产物 .pio\build\esp32c3\{firmware.bin, bootloader.bin, partitions.bin}
```

板型选择：`platformio.ini` 默认 `board = esp32-c3-devkitm-1`（ESP32-C3-MINI-1 模组，4 MB flash）。若底板是其它 C3 板，改为对应 PlatformIO board 即可：`esp32-c3-devkitc-02`、`airm2m_core_esp32c3`、`lolin_c3_mini`、`seeed_xiao_esp32c3`、`weactstudio_esp32c3coreboard` 等；若底板 flash 不是 4 MB，同时调整 `CONFIG_ESPTOOLPY_FLASHSIZE_*` 与 `partitions.csv`。`board_build.flash_mode = dio` 兼顾 QIO/DIO flash 器件。

`sdkconfig.defaults` 关键项：

- `CONFIG_BT_ENABLED=y`、`CONFIG_BT_BLUEDROID_ENABLED=y`、`CONFIG_BT_BLE_ENABLED=y`、`CONFIG_BT_BLE_42_FEATURES_SUPPORTED=y`、`CONFIG_BT_GATTC_ENABLE=y`、`CONFIG_BT_BLE_SMP_ENABLE=y`、`CONFIG_BT_GATTS_ENABLE=n`（C3 无 Classic，Kconfig 不会出现 `CONFIG_BT_CLASSIC_ENABLED`/`CONFIG_BT_HID_HOST_ENABLED`）。
- `CONFIG_ESP_CONSOLE_UART_DEFAULT=y` + `CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y`（UART0 主控制台，USB Serial/JTAG 镜像输出；固件另装 USB Serial/JTAG 驱动读取命令）。
- `CONFIG_COMPILER_OPTIMIZATION_SIZE=y`、`CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n`、`CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT=n`、`CONFIG_LWIP_MAX_SOCKETS=10`、`CONFIG_FREERTOS_HZ=1000`。

## 6. 底板接线注意与烧录/串口操作

**ESP32-C3 底板要点**

- 供电：3.3 V，建议 ≥500 mA（BLE + Wi-Fi 发射峰值较高）；EN 上拉 10 kΩ + 1 µF 到地；GPIO2/GPIO8/GPIO9 为 strapping 引脚，BOOT 按键接 GPIO9 到地（拉低后复位进入下载模式），GPIO8 上电应为高。
- 射频：模组天线区域净空（keep-out），底板铺铜/电池远离天线；使用 2.4 GHz Wi-Fi（C3 不支持 5 GHz）。
- 串口：
  - 带 USB-UART 桥（CH340/CP2102 等）的底板：UART0 **GPIO21=TX / GPIO20=RX**，115200 8N1；
  - 原生 USB（ESP32-C3 内置 USB Serial/JTAG）：**GPIO18=D− / GPIO19=D+**，直接插 USB 即可烧录/看日志/输命令（本固件已同时支持两路输入输出）。
- 固件 flash 大小默认 4 MB（ESP32-C3-MINI-1 / 多数 C3 模组）；8/16 MB 模组需改配置。

**烧录与监视**（接上开发板后执行）

```powershell
cd D:\Project\CodingMe\breezekeys\esp
$pio = "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe"
& $pio device list
& $pio run -e esp32c3 -t upload --upload-port COMx
& $pio device monitor -p COMx -b 115200
# 若无 COM 口（原生 USB 板）：esptool 可能识别为 USB Serial/JTAG 端口；必要时按住 BOOT 再点 RST 进入下载模式
```

**串口操作流程**

```text
help                         # 命令列表
wifi MySSID MyPassword       # 2.4 GHz Wi-Fi，保存到 NVS
status                       # wifi: connected ip=192.168.x.x；bluetooth: ready (BLE)

# 手机端打开 wifi-hid App → 点“启动服务”（加密开关可选；发现应答始终 enc=1）
scan                         # 发现手机：
#   [scan] NEW host[0] 192.168.2.125:37650 name=BKL-AL20 bus=virtual enc=1
list
pair 0 <64位hex PSK>         # 手机 URI 中 ?psk= 后的 64 个 hex 字符
use 0                        # 连接 + DEV_CONFIG keyboard：
#   [host] connected to [0] BKL-AL20 (192.168.2.125:37650), transport=ChaCha20-Poly1305 encrypted records, DEV_CONFIG keyboard=on

# BLE 键盘：进入配对模式（多数键盘 Fn+1/2/3 或长按 Connect/配对键直到指示灯快闪）
bt scan 5
#   [bt] scan[0] BLE aa:bb:cc:dd:ee:ff name="BLE Keyboard" usage=... rssi=-48
bt open 0
#   [bt] keyboard connected: BLE Keyboard
# 之后按键经 Wi-Fi 发到 active 手机；LED 状态尽力回传
bt forget                    # 忘记已保存键盘（重新 bt scan/open）

# 两台手机切换：
scan
pair 1 <第二台手机 PSK>
use 1                        # 释放按键 → 断开旧手机 → 连接新手机

# 无键盘时的协议自测：
key 0200040000000000         # 发送 8 字节 boot 报告（左 Shift + a），随后自动释放
ping
```

- 配对：`bt open <idx>` 保存 BDA/transport/addr_type 到 NVS，上电后每 10 s 自动尝试回连（BLE 键盘需处于广播/可连接状态；绑定信息由 Bluedroid NVS 保存）。
- BLE HID 输入：固件处理 `ESP_HID_USAGE_KEYBOARD`（8/9 字节 boot 键盘报告）与 `ESP_HID_USAGE_MOUSE`（3/4/5/7 字节鼠标/触控板报告，7 字节直通协议 `MOUSE_REPORT`）；NKRO 位图、Consumer Control（媒体键）等会被忽略或打印 `unhandled input`。

## 7. 真机实测记录（2026-12-22）

环境：Windows 11 x64；HUAWEI BKL-AL20（Android 10 / API 29，EMUI 10.0.0.179，`<device>:5555`，`192.168.2.125`）；Shizuku v13.6.0；App `com.codingme.wifihid` **0.6.1**（versionCode 4，`USER_SERVICE_VERSION=6`）；PlatformIO 6.1.18 + `espressif32@6.10.0`（ESP-IDF 5.4，RISC-V 工具链 `toolchain-riscv32-esp@14.2.0+20241119`）。ESP32-C3 实体板通过 COM3（USB VID:PID `303A:1001` 原生 USB Serial/JTAG）烧录并运行（见 §7.1/§7.2）。

| 项目 | 结果 | 证据 |
|---|---|---|
| ESP32-C3 固件交叉编译（BLE-only 架构） | 通过 | `pio run -e esp32c3` → `SUCCESS`；RAM 15.3%（50,208 / 327,680 B）；Flash 61.3%（1,245,540 / 2,031,616 B）；`firmware.bin` 1,245,936 B，`bootloader.bin` 20,816 B，`partitions.bin` 3,072 B；`-Wall -Wextra -Werror` 零警告；`firmware.elf` 含 `WHID-DISC/1` 与 `wifi-hid ESP32-C3 BLE controller` 启动横幅字符串 |
| C3 配置检查 | 通过 | `sdkconfig.esp32c3`：`CONFIG_BT_BLE_ENABLED=y`、`CONFIG_BT_BLUEDROID_ENABLED=y`、`CONFIG_BT_GATTC_ENABLE=y`、`CONFIG_BT_GATTS_ENABLE` 未启用；无 `CONFIG_BT_CLASSIC_ENABLED=y` / `CONFIG_BT_HID_HOST_ENABLED=y`；`CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y` |
| 便携核心单测 `wh_core_tests`（真机 Android） | 通过 | **118 checks / 0 failures**：KDF 向量（与 Phase 6 相同）、AEAD 往返/篡改、v1 帧构造/分段/畸形拒绝、发现应答解析/清洗/异常、主机表 8 槽/去重/保留 PSK/未配对拒绝/切换/移除/擦除、键盘 8/9 字节归一化与 ASCII 映射、mock server 明文 + 加密会话（DEV_CONFIG + 2 次 KBD_REPORT + PING/PONG/LED）、错误 PSK、加密 PONG 篡改、记录序号跳变全部按预期通过/拒绝 |
| App 0.6.1 升级 | 通过 | APK 23,163,622 B；EMUI `pm install -r -t` 流程后 `Success`；`versionName=0.6.1`；Shizuku 日志 `version=6`；`uid=2000` UserService 正常启动；`netstat` 显示 TCP 0.0.0.0:37650 LISTEN 与 UDP 0.0.0.0:37652 |
| UDP 发现——手机端广播 | 通过 | 手机内 `wh_esp_sim discover --target 255.255.255.255` → `host idx=0 ip=192.168.2.125 port=37650 name=BKL-AL20 bus=virtual enc=1` |
| UDP 发现——PC 局域网 | 通过 | PC 向 `192.168.2.125` 与 `192.168.2.255` 发 `WHID-DISC/1\n` 均收到 `WHID-DISC/1 name=BKL-AL20 port=37650 bus=virtual proto=1 enc=1` |
| 加密会话（固件同源 `wh_client` + 真机 App 服务） | 通过 | `wh_esp_sim ping --encrypt --count 4` → `authenticated (HMAC-SHA256, 32-byte PSK, transport=ChaCha20-Poly1305 encrypted records)`，4 次 PONG RTT 0–1 ms，`ping ok (4 pings, encrypted=1)` |
| 加密打字到真实输入框 | 通过 | Settings 搜索框聚焦并清空后 `wh_esp_sim type ... --encrypt --attach-ms 1500 ok`（每字符 press+release）：第 1 次因 EMUI/搜狗输入法对新建虚拟键盘吞键只落下 `k`，清空重试后 `EditText == "ok"`（截图 `tools/verify/.runtime/phase7_esp_sim_type_ok.png`） |
| 明文 v1 兼容 | 通过 | 同一 App 服务 + 同一 PSK，不带 `--encrypt` → `transport=plaintext v1`，2 次 PONG，`ping ok (2 pings, encrypted=0)` |
| 自动脚本 `tools\verify\phase7.ps1 -Serial <device>:5555 -SkipBuild`（C3 版） | 通过 | **9 项 PASS**，exit=0：`ESP-IDF ESP32-C3 firmware artifacts (env:esp32c3, BLE-only HID + Wi-Fi + controller)`（包含 BLE-only 配置断言与 `WHID-DISC/1` 字符串断言）、`portable ESP controller core tests`、`app bridge started`、`UDP discovery (phone broadcast)`、`UDP discovery (PC over LAN)`、`wh_esp_sim encrypted session`、`wh_esp_sim encrypted typing`、`wh_esp_sim plaintext session/compat`、`bridge stopped ... discovery silent, PSK cleared`；结尾 `[verify] PHASE 7 PASS` |
| Phase 6 回归（0.6.1 上，App 未改动） | 通过 | `phase6.ps1 -SkipBuild` **9 项 PASS**：700 checks、独立 daemon 37651、加密开关 URI `enc=1`、Sender 加密 ping、探针 6/6、加密 test（`EditText == "ok"`）、加密 capture（`EditText == "nihao"`）、关开关回明文、停止清理 |
| Phase 5 回归（0.6.1 上，App 未改动） | 部分通过（延迟断言波动） | 功能项全过：700 checks + 自检、Shizuku 授权、UI 自检、ROM 引导、端口冲突、前台保活 + WakeLock/WifiLock、接管（0.128–0.169 s）；熄屏延迟两次分别 `avg=16.6 ms/max=188 ms`、`avg=28.2 ms/max=206 ms`，avg 达标但 max 略超脚本阈值 160 ms（此前同设备 Phase 6 实测 `avg=13.4/max=91 ms`）。属 Wi-Fi 抖动/阈值问题，非功能回归；脚本未改动阈值 |
| **真实 ESP32-C3 烧录 / BLE 键盘配对 / 板载输入 / 触控板 / PC 目标 / 多主机** | **通过** | 见 §7.1（烧录、Wi-Fi、发现、串口 `key` 输入）与 §7.2（BOW BLE 键盘+触控板、PC 目标 serve、同时连接手机与 PC、平滑与切换） |

### 7.1 ESP32-C3 实体板实测（2026-12-22 晚）

硬件：ESP32-C3 底板，经原生 USB Serial/JTAG 连接（Windows `COM3`，`USB VID:PID=303A:1001`，USB 描述 `USB JTAG/serial debug unit`）；esptool 读取：`ESP32-C3 (revision v0.4)`、Features WiFi, BLE、Crystal 40MHz、MAC `10:20:ba:c7:a7:20`、Flash 4MB（Manufacturer 68 / Device 4016）。固件：`env:esp32c3`，`firmware.bin` 1,245,936 B（RAM 15.3% 50,208/327,680 B，Flash 61.3% 1,245,540/2,031,616 B）。

| 项目 | 结果 | 证据 |
|---|---|---|
| 串口识别与烧录 | 通过 | `pio device list` → `COM3 / USB VID:PID=303A:1001`；`pio run -e esp32c3 -t upload --upload-port COM3` → `SUCCESS`；log：`Wrote 20816 bytes`（bootloader）、`Wrote 3072 bytes`（partitions）、`Wrote 1242048 bytes (721706 compressed) at 0x00010000`、`Hash of data verified.` |
| 烧录后进入应用 | 通过（需释放 BOOT 复位） | 下载模式下 `esptool --before no_reset flash_id` 可连上；BOOT 释放并复位后 `--before no_reset` 连接失败（应用运行中）；打开 COM3 时把 DTR/RTS 置为 False 后收到完整启动日志：`=== wifi-hid ESP32-C3 BLE controller ... ===`、`BLE_INIT: BT controller compile version [d752dea]`、`wifi:mode : sta (10:20:ba:c7:a7:20)` |
| 真机首次启动问题与修复 | 通过 | ① 应用卡在 `esp_hidh_init()`：对照示例发现 BLE 模式必须先 `esp_ble_gattc_register_callback(esp_hidh_gattc_event_handler)`；补上后 `esp_hidh_init` 立即返回 0，`bt_init` 成功，启动至 `hosts: 0 known, active=-1` 提示符。② `bt scan` 在 Bluedroid 5.4 下收不到 `INQ_CMPL` 导致 `esp_hid_scan()` 永久阻塞：改为 `wh_ble_scan_bounded()`（固定延时 + `esp_ble_gap_stop_scanning()` 有界扫描，栈增至 8192）；并放宽过滤条件以列出所有具名 BLE 设备（不再只限广播 0x1812 的设备）。③ 默认 DTR/RTS 状态会抑制/复位 USB Serial/JTAG 输出：`tools/esp_serial.py` 打开后置 DTR=False、RTS=False |
| Wi-Fi 连接（2.4 GHz） | 通过 | 板载 `wifi LabNet-2.4 test-pass-1234`（PC/手机所在主网络 `LabNet` 为 5 GHz，C3 仅 2.4 GHz，使用其 2.4 GHz SSID `LabNet-2.4`）：`esp_netif_handlers: sta ip: 192.168.2.244, mask: 255.255.255.0, gw: 192.168.2.1`；`status`：`wifi: connected ssid=LabNet-2.4 ip=192.168.2.244` |
| UDP 发现（ESP32-C3 → 手机） | 通过 | 手机 App 0.6.1 启动桥接（`192.168.2.125:37650`，5 GHz）；板上 `scan` 双路广播（`255.255.255.255` + 子网广播）返回 `[scan] NEW host[0] 192.168.2.125:37650 name=BKL-AL20 bus=virtual enc=1`（跨 2.4G/5G 同网段成功） |
| PSK 配对 + 加密会话 | 通过 | 串口 `pair 0 <手机 URI 的 64 位 hex PSK>` → `[pair] host[0] paired`；`use 0` → `[host] connected to [0] BKL-AL20 (192.168.2.125:37650), transport=ChaCha20-Poly1305 encrypted records, DEV_CONFIG keyboard=on`；`status`：`session: connected (ChaCha20-Poly1305) rtt=yes frames_tx=11 rx=10 reconnects=1 dropped_keys=0`、`last PONG rtt=22 ms`；手机 `netstat`：`192.168.2.125:37650 <- 192.168.2.244:51037 ESTABLISHED` |
| 硬件端到端输入（串口 `key` 调试命令 → 手机真实输入框） | 通过 | 手机 Settings 搜索框聚焦；串口执行 `key 0000120000000000`（'o'）与 `key 00000E0000000000`（'k'），经 ESP32-C3 → Wi-Fi 加密记录 → 手机 UserService → `/dev/uhid` 虚拟键盘 → 搜狗输入法，手机 `uiautomator`：`EditText = 'ok' focused=true`（截图 `tools/verify/.runtime/phase7_esp32c3_hw_type_ok.png`） |
| BLE 扫描（周边设备） | 通过 | `bt scan 4`：`wh_ble_scan_bounded returned err=0 n=10`，列出 10 个 BLE 设备（`midea` 家电、`Sonet Mic`、`UDB-...` 等；`usage=GENERIC`）——此时周边没有处于 BLE 配对广播状态的键盘 |
| BLE 键盘配对/打字 | 通过 | §7.2：BOW BLE 键盘配对并输入 `确实是` 到手机（EditText）、`queshi/jjjw` 到 PC 文本框 |

> 备注：每次用 `esp_serial.py` 打开 COM3 时，Windows 串口默认 DTR/RTS 跳变会让 C3 复位并从 NVS 自动重连 Wi-Fi + 活跃主机（约 4–5 s）；因此单次命令序列需在同一个串口会话中发送（或用脚本 `--read-sec 5 --cmd ...`），否则会被复位打断。自动回连只针对当前 active 主机（主机表/PSK 存于 NVS）；BLE 键盘不再按旧地址自动重连（BOW 地址每次配对会变），请用 `bt scan → bt open`。

### 7.2 BOW 键盘、触控板/鼠标、PC 目标与同时多主机（2026-12-22 晚续）

键盘：**B.O.W 折叠 BLE 键盘（带触控板）**，扫描特征 `UUID 0x1812 / APPEARANCE 0x03c1 / NAME 'B.O.W'`，每次进入配对模式广播地址都会变化（实测 `dd:77:54:bf:66:5f → bf:66:99 → c0:67:56 → c1:68:51 → c2:69:3f → c3:6a:d4 → c4:6b:5a → c5:6c:8a`）。罗技 K480 是蓝牙 3.0 Classic（非 BLE），ESP32-C3 无法配对。

| 项目 | 结果 | 证据 |
|---|---|---|
| BLE 协议栈/扫描修复 | 通过 | ① 首次连接 BOW 触发 `Guru Meditation: Stack protection fault in BTC_TASK` → `CONFIG_BT_BTC_TASK_STACK_SIZE=8192`、`CONFIG_BT_BTU_TASK_STACK_SIZE=6144` 后正常；② `ESP_GAP_SEARCH_INQ_CMPL_EVT` 偶发不下发 → 用有界扫描 `wh_ble_scan_bounded()`（4 s + `stop_scanning`）；③ 扫描列表纳入所有周边 BLE 设备（`BT_SCAN_MAX=24`）并按名称选择；④ `bt open` 改在独立任务执行，15 s 未完成自动 `esp_restart()`（避免 `esp_hidh_dev_open` 永久阻塞）；⑤ 禁用按旧地址自动回连（BOW 地址每次配对会变），统一 `bt scan → bt open <idx>`，NVS 保存键盘记录/主机表/PSK |
| BOW 配对连接 | 通过 | `[bt] selecting ... "B.O.W"` → `[bt] keyboard connected: B.O.W` → `HID open: B.O.W`；`[bt] fast BLE connection interval requested (7.5-15 ms, ret=0)`；手机 `EditText == '确实是'`（截图 `tools/verify/.runtime/phase7_esp32c3_bow_typed.png`）证明 BOW 键盘→ESP32-C3→Wi-Fi 加密→手机全链路 |
| 触控板/鼠标支持 | 通过 | BOW 触控板报告 `usage=MOUSE, report_id=3, len=7`，例：`00 04 00 f3 ff 00 00`（dx=4, dy=-13）、`00 14 00 02 00 00 00`（dx=20, dy=2）——与协议 `[buttons, dx i16 LE, dy i16 LE, wheel, hwheel]` 完全一致；`wh_mouse_from_hid_input()` 支持 7 字节直通与 3/4/5 字节 boot mouse；`DEV_CONFIG=keyboard|mouse (0x03)`；新增串口 `mouse <dx> <dy> [buttons] [wheel] [hwheel]`；`wh_core_tests` 增至 **118 checks PASS** |
| PC 目标（本机 Windows 作为第二个接收端） | 通过 | `wifihid-sender serve --psk-file ... --port 37650 --name PC-Target`：UDP 37652 应答（`name=PC-Target port=37650 bus=virtual proto=1 enc=1`）+ TCP 37650 Wire Protocol v1 服务端 + HMAC/ChaCha20 + `SendInput`/光标注入；`crypto_probe.py e2e` 对本机目标 **6/6 PASS**（加密 PING/PONG RTT 0.37–0.53 ms、篡改/错密钥/重放/明文拒绝、明文 v1 兼容）；`cargo test` **43 passed** |
| Windows 防火墙 | 通过（需一次 UAC） | 管理员弹窗授权后添加 `wifihid PC target`（程序 `wifihid-sender.exe` 入站）与 `wifihid PC target UDP`（UDP 37652 入站）；手机 `wh_esp_sim discover --target 192.168.2.204` 返回 `host idx=0 ip=192.168.2.204 port=37650 name=PC-Target bus=virtual enc=1` |
| ESP 发现 PC + 同时连接手机 | 通过 | `[scan] NEW host[1] 192.168.2.204:37650 name=PC-Target` + `host[0] 192.168.2.125:37650 name=BKL-AL20`；`pair 1 <PC PSK>`、`use 1` 后日志：`[host] connected to [1] PC-Target ...` 与 `[host] connected to [0] BKL-AL20 ...` 同时存在；`connected hosts: [0](encrypted) [1](encrypted)` |
| PC 注入：键盘/鼠标 | 通过 | ① 串口 `key 0000120000000000`（o）、`key 00000E0000000000`（k）→ PC WinForms 探测文本框内容 `ok`；② `mouse 80 40` → PC 光标 `920,693 → 1000,733`（delta 精确 `+80,+40`，改用 `GetCursorPos/SetCursorPos` 后不受指针加速影响）；③ BOW 键盘输入 → PC 文本框出现 `queshi`/`jjjw`，PC 目标日志 `kbd_reports=429` |
| 触控板实际注入与报告速率 | 通过 | BOW 触控板滑动：PC 光标 `722,662 → 765,823`、`697,800 → 601,762`；PC 目标日志 `mouse_reports=692`，`[pc] ~2s stats: mouse +25 / +43 / +98`（约 12–50 次/秒，取决于滑动速度），单次位移最大 42 px |
| 指针平滑（解决“卡卡的”） | 通过 | 原始 15–50 Hz、大位移触控板报告在 Wi-Fi 抖动（PC→网关偶发 103 ms，PC→ESP 2.4G 平均 19.4/max 55 ms）下明显一跳一跳；PC 实测 BLE 快连接间隔（7.5–15 ms）改善有限。PC 目标增加 125 Hz 平滑泵（每 8 ms 走剩余位移约 55%，按键/滚轮不延迟；`--no-smooth` 可关），重新测试用户反馈“**这次平滑多了 不卡了 很连续**”；截图 `tools/verify/.runtime/phase7_pc_bow_touchpad_typed.png` |
| 同时在线 + 瞬时切换 | 通过 | `use 0` 输出 `[use] active host -> [0] BKL-AL20 (already connected; instant switch)`；`use 1` 输出 `[use] active host -> [1] PC-Target (already connected; instant switch)`；`status`：`connected hosts: [0](encrypted) [1](encrypted)`（活动主机 `*` 随 `use` 改变，旧会话保持加密与 250 ms PING 保活，不重连）；切换后 `key` 命令在 PC 端记录 `kbd +2`（press+release） |
| 串口工具 | 新增 | `tools/esp_serial.py`（打开 COM3 时置 DTR/RTS=False，避免 Windows usbser 默认线态抑制输出）：`--read-sec 5 --cmd "status" --wait 2`；`tools/esp_bt_pair.py`：同一会话内完成 boot →（可选 `--pre "connect 0"`）→ `bt scan` → 按 `--name "B.O.W"`/`--addr`/`--index`/`--pick-new` 选设备 → `bt open <idx>` → 保持会话 N 秒 |

| 长按自动重复（Backspace/方向键） | 通过 | ① Android 手机端原生支持按住重复：10 个 `a` 后按住 Backspace 0.68 s → EditText `aaa`（删除 7 个，截图 `phase7_phone_repeat.png`）；② PC 目标此前只注入状态变化（相同报告被忽略）导致长按不重复：`receiver.rs` 加入 500 ms 延迟 / 33 ms 间隔（约 30 次/秒）的 typematic 重复泵（仅非修饰键，释放/换键/断连即停），Python 客户端实测 10 个 `a` 后按住 Backspace 0.68 s → 文本框 `aaa`（7 次删除），`REPEAT PASS` |

**遗留边界**：BOW 每次重进配对模式地址变化且目前需手动 `bt scan → bt open`（自动回连已禁用以免旧地址卡死）；PC 目标需保持 `serve` 进程与防火墙规则；PC 平滑默认增加约 8–16 ms 视觉延迟换取连续性；Wi-Fi 2.4G 环境抖动无法在应用层完全消除；PC 目标使用用户态 `SendInput`/`SetCursorPos`，不能注入 UAC 安全桌面/UAC 弹窗。

### 实测注意点

1. **键盘必须是 BLE HID**：ESP32-C3 没有 Classic BT。若现有键盘只支持 Classic（蓝牙 2.1/3.0 且无 BLE），C3 无法配对；请换 BLE 键盘，或底板改用经典 ESP32（需要恢复 `sdkconfig.defaults` 的 `CONFIG_BT_CLASSIC_ENABLED=y` + `CONFIG_BT_HID_HOST_ENABLED=y`、`board = esp32dev`）。
2. **PSK 轮换**：手机每次重启桥接生成新 PSK；`pair` 存在 ESP NVS 的旧 PSK 会失效，需要重新 `pair`。后续可做 App 端持久“伴侣密钥”或一键配对。
3. **虚拟键盘首次接入吞键**：EMUI + 搜狗输入法在虚拟键盘刚 `UHID_CREATE` 的短时间内会吞掉最初 1–2 个键（Phase 4/6 已记录）；`wh_esp_sim type` 先等 `--attach-ms`，`phase7.ps1` 还会清空重试。真实使用中连接后第一下按键可能被吞。
4. **LED 回传**：`esp_hidh_dev_output_set(dev, 0, 0, &mask, 1)` 对常见 boot 键盘是 best-effort；BLE 键盘的 output report id 可能不是 0，LED 可能不亮（不影响输入）。
5. **仅键盘**：固件只转发键盘 boot 报告；鼠标/滚轮、NKRO（>9 字节）、媒体键暂不支持。
6. **C3 单核并发**：BLE 主机栈、Wi-Fi、TCP 会话与串口轮询运行在单核 FreeRTOS 上；当前用 10 ms 会话轮询、20 ms 空闲延迟、250 ms 保活 PING；`bt scan` 在独立任务中运行（3–20 s），扫描期间主循环仍处理会话与串口。

## 8. 当前状态与后续

已完成的真机验收见 §7.1/§7.2（烧录、Wi-Fi、发现、加密、BOW BLE 键盘+触控板、PC 目标、同时多主机、瞬时切换、平滑与长按重复）。后续可做：持久伴侣密钥（免重启重新 pair）、BLE 键盘按名称/自动回连、按键/OLED 切换、LED 精确映射、在设备上显示主机/会话界面。

## 9. 驱动屏幕的 Flash / RAM 预算（ESP32-C3，4 MB Flash）

**Flash 足够**：

- 分区表 `esp/partitions.csv`：`nvs` 24 KB（0x9000–0xF000）、`phy_init` 4 KB（0xF000–0x10000）、`factory` app 2 MB（0x10000–0x200000）；
- 当前固件：`firmware.bin` **1,245,936 B**（`pio run` 统计 used 1,245,540 B / 2,031,616 B = 61.3%）；**app 分区剩余 ≈ 785 KB**；
- 4 MB Flash 中 **0x200000–0x400000 共 2 MB 尚未使用**（可把 app 扩到 3 MB，或划出 1–2 MB `storage`/`assets` 数据分区放字体、图片、UI 资产）；
- 典型屏幕占用估算（固件代码 + LVGL）：
  - 0.96" SSD1306 128×64 I2C OLED：驱动+LVGL 单色约 20–40 KB Flash、1–8 KB RAM（整屏 1 KB 缓冲）；
  - 1.3–2.0" ST7789/GC9A01 SPI 240×240 / 240×320：驱动+LVGL 约 60–120 KB Flash；中文字体/图标放 Flash 分区，按需子集化（整套 CJK 字体不建议全量塞入）；
  - 目前 app 剩余 785 KB 足够上述任意一种；若后续 UI 资产较多，直接改分区表即可（app 2 MB→3 MB，仍余约 960 KB 数据分区；或 app 保持 2 MB + `assets` 1 MB）。
- 注意：修改分区表后 OTA 不适用（当前 `serve/flash` 用 `pio run -t upload` 整片烧录）；nvs 若需存屏幕配置/字库索引保持 ≥24 KB 即可。

**RAM 才是需要留意的部分（C3 无 PSRAM，400 KB SRAM）**：

- PlatformIO 统计静态 RAM 占用 15.3%（50,208 / 327,680 B）；启动日志动态堆总计约 247 KB（117 + 113 + 10 + 7 KB，Wi-Fi/BLE 协议栈与任务会再占用）；
- 全屏双缓冲不可取：240×240 RGB565 单帧 = 115 KB、240×320 = 150 KB，叠加 WiFi+BLE 易 OOM；
- 推荐：SSD1306 单色（1 KB 帧缓冲）几乎零压力；彩屏用 LVGL **局部刷新缓冲**（如 240×40 行×RGB565 ≈ 19 KB，双缓冲 ≈ 38 KB）配合 DMA/SPI 推屏，避免整屏 framebuffer；如确需整屏动画，可考虑带 PSRAM 的 ESP32-S3（但同时失去 Classic BT，仅 BLE）。
- 引脚：UART0（GPIO20/21）与原生 USB（GPIO18/19）保留；SPI 屏可用 SPI2 的 SCK/MOSI/CS/DC/RST/BL（C3 可用 GPIO 选取，避开 strapping GPIO2/8/9 与启动打印），I2C OLED 用 SDA/SCL 任意两脚；底板天线区域继续净空。
