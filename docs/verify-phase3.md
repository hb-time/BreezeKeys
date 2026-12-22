# Phase 3 验证手册：Android 宿主 App + Shizuku UserService 集成

## 1. 目标与验收标准

在 Android 宿主 App 中把 Phase 2 的 Native 守护核心通过 Shizuku `UserService` 以 `uid=2000 (shell)` 身份运行，App 仅保留极简控制面：

| 验收项 | 标准 |
|---|---|
| `IUhidBridge.aidl` | 只有 `start / stop / getStatus / getClientAddress / getLastError` 与 Shizuku 保留的 `destroy()`（transaction `16777114`）；按键/鼠标数据不经过 Binder |
| `UhidUserService` | Shizuku v13 风格的 `IUhidBridge.Stub` 子类（**不是** Android Service 组件，不在 Manifest 声明）；加载 `libuhidbridge.so`，`destroy()` 时 `nativeStop()`（全零释放设备）后退出 |
| `.so` 打包与加载 | `lib/arm64-v8a/libuhidbridge.so` 与 `lib/armeabi-v7a/libuhidbridge.so` 打进 APK；`extractNativeLibs=true` + `useLegacyPackaging=true`，UserService 进程从 `legacyNativeLibraryDir` 成功 `System.loadLibrary("uhidbridge")` |
| 控制界面（Compose） | 显示 Shizuku 连接/权限状态、桥接运行状态、本机局域网 IP、监听端口、当前客户端地址、虚拟设备/LED、统计计数、每次启动随机生成的 32B PSK 连接二维码（URI + PSK 明文 + 复制按钮）、启动/停止按钮、端口与 `BUS_USB` 回退设置 |
| `KeepAliveService` | 前台服务（`specialUse` 类型，常驻通知）在桥接运行期间保持应用进程存活；停止服务后自动结束 |
| 子进程身份 | `ps -ef` 中 `com.codingme.wifihid:service` 以 `shell` 用户运行（uid 2000） |
| 后台稳定 | App 退到后台（Settings 在前台）仍可接收输入 |
| 熄屏/唤醒稳定 | 熄屏 8 秒期间应用进程与 UserService 进程存活、PING/PONG 会话不中断；唤醒解锁后继续打字正常 |
| 停止清理 | UI 点“停止服务”：UserService 进程退出、端口关闭、QR/PSK 从界面清除、KeepAliveService 结束；下次启动生成全新 PSK，旧 PSK 被拒绝 |

## 2. 新增 / 变更文件

```text
breezekeys/
├─ android/
│  ├─ settings.gradle.kts / build.gradle.kts / gradle.properties
│  ├─ gradle/libs.versions.toml              # AGP 8.7.3 / Kotlin 2.0.21 / Compose BOM 2024.12.01 / Shizuku 13.1.5 / ZXing 3.5.3
│  ├─ gradlew / gradlew.bat / gradle/wrapper/*   # Gradle 8.9 wrapper（distributionUrl 指向腾讯镜像）
│  ├─ build-apk.ps1                          # 便携 JDK17 + SDK 环境调用 gradlew 构建 APK
│  ├─ local.properties                       # 本机 SDK 路径（gitignore）
│  └─ app/
│     ├─ build.gradle.kts                    # minSdk 29 / targetSdk 35 / ndkVersion 27.2.12479018 / externalNativeBuild -> ../../native/CMakeLists.txt
│     ├─ proguard-rules.pro
│     └─ src/main/
│        ├─ AndroidManifest.xml              # ShizukuProvider、KeepAliveService(specialUse)、权限
│        ├─ aidl/com/codingme/wifihid/bridge/IUhidBridge.aidl
│        ├─ java/com/codingme/wifihid/
│        │  ├─ WifiHidApp.kt                 # 进程级 ShizukuController 持有者
│        │  ├─ MainActivity.kt               # Compose 入口、端口/总线偏好、通知权限、KeepAlive 生命周期
│        │  ├─ model/BridgeStatus.kt         # getStatus() LongArray 布局与展示辅助
│        │  ├─ net/LocalAddress.kt           # wlan0 IPv4 探测
│        │  ├─ net/ConnectionUri.kt          # wifihid://host:port/?psk=<64hex>&bus=<virtual|usb>
│        │  ├─ service/KeepAliveService.kt   # 前台保活通知
│        │  ├─ shizuku/NativeBridge.kt       # JNI external 声明
│        │  ├─ shizuku/UhidUserService.kt    # Shizuku UserService（IUhidBridge.Stub）
│        │  ├─ shizuku/ShizukuController.kt  # 权限、绑定/解绑、启动/停止、500ms/2000ms 状态轮询、遗留服务清理
│        │  └─ ui/{ControlScreen,Theme,QrCode}.kt
│        └─ res/                             # strings、themes、colors、图标、通知图标
├─ native/
│  ├─ CMakeLists.txt                         # 新增 uhidbridge 共享库目标（-DWIFI_HID_BUILD_TOOLS=OFF 时仅构建 .so）
│  └─ jni/uhid_service_jni.c                 # nativeStart / nativeStop / nativeGetStatus / nativeGetClientAddress / nativeGetLastError / nativeIsRunning；JNI_OnLoad 把日志接到 logcat
└─ tools/verify/phase3.ps1                   # Phase 3 全自动真机验证脚本
```

### 2.1 设计要点

- **单跳**：`IUhidBridge.start(bindAddr, port, psk[32], useUsbBus)` 只在启动时传一次 PSK；之后 TCP 收包、协议解析、`/dev/uhid` 写入全部在 UserService 进程的 `libuhidbridge.so` 内完成，App 只轮询 `getStatus()`。
- **PSK 生命周期**：`SecureRandom` 每次启动生成 32 字节；AIDL 传原始 `byte[]`；停止时 App 侧 `ByteArray.fill(0)` 清零并清除界面/状态中的 hex；Native 侧 `uhid_server_destroy()` 清零副本。实测重启后旧 PSK 收到 `AUTH_RESULT(0x01)` 被拒，新 PSK 正常鉴权。
- **UserService 生命周期**：`UserServiceArgs.daemon(true).processNameSuffix("service").version(BuildConfig.USER_SERVICE_VERSION)`；`USER_SERVICE_VERSION` 在服务代码/JNI 变化时递增以让 Shizuku 重建进程。`daemon(true)` 使输入在 App 进程被系统回收时仍可继续；若 App 进程重启，`ShizukuController.cleanupOrphanService()` 会在启动时用 `peekUserService`（不会新建进程）发现遗留服务并停止、解绑，避免旧 PSK 长期有效。
- **停止语义**：`stopBridge()` 先调用 UserService 的 `stop()`（全零 → `UHID_DESTROY` → `close`），再 `unbindUserService(args, conn, remove=true)` 触发 Shizuku 调用 `destroy()` → `nativeStop()`（幂等）→ `System.exit(0)`。
- **保活**：`KeepAliveService` 用 `ServiceCompat.startForeground(..., FOREGROUND_SERVICE_TYPE_SPECIAL_USE)`（Android 14+）；Android 13+ 启动时请求 `POST_NOTIFICATIONS`（不授予也照常运行）。
- **界面**：Material 3 + 动态取色（Android 12+）；连接 URI 直接由 `QRCodeWriter` 生成 720px 位图并缩放到 248dp 显示；界面展示的 URI/PSK 文本与二维码内容来自同一个字符串。

## 3. 构建命令

需要：JDK 17、Android SDK（platform 35、build-tools 35.0.0、cmake 3.22.1、ndk 27.2.12479018）。本机便携路径：

| 组件 | 路径 |
|---|---|
| JDK 17 | `C:\Users\<user>\AppData\Local\Android\jdk17` |
| Android SDK | `C:\Users\<user>\AppData\Local\Android\Sdk` |
| Gradle 8.9（已解压） | `C:\Users\<user>\AppData\Local\Android\gradle-8.9`（工程内使用 wrapper） |

```powershell
cd D:\Project\CodingMe\breezekeys\android
.\build-apk.ps1
# 产物: android\app\build\outputs\apk\debug\app-debug.apk
```

- `build-apk.ps1` 仅在本进程设置 `JAVA_HOME / ANDROID_HOME / PATH`，调用 `gradlew.bat assembleDebug --console=plain`；如缺 `local.properties` 会自动生成。
- Gradle 通过 `externalNativeBuild` 调 `native\CMakeLists.txt`（传 `-DWIFI_HID_BUILD_TOOLS=OFF`），为 `arm64-v8a` 与 `armeabi-v7a` 生成 `libuhidbridge.so` 并打包。
- `gradle-wrapper.properties` 的 `distributionUrl` 指向 `https://mirrors.cloud.tencent.com/gradle/gradle-8.9-bin.zip`（本机直连 services.gradle.org 会被重置）。
- 可选：单独构建原生 CLI 与 `.so`：`cd native; .\build-android.ps1`，产物同时包含 `libuhidbridge.so`、`uhid_smoke_test`、`uhid_daemon`、`uhid_proto_tests`。

## 4. 设备端准备（一次性）

### 4.1 安装并启动 Shizuku（v13.6.0）

本机已把 Shizuku v13.6.0 APK 放在 `C:\Users\<user>\AppData\Local\Temp\opencode\toolchain\shizuku-v13.6.0.apk`（来自 `RikkaApps/Shizuku` releases `v13.6.0`）。

**HUAWEI EMUI（本机 BKL-AL20 / Android 10）注意**：直接 `adb install` 会被系统路由到华为应用市场“安全检测”，需要人工完成滑块拼图验证。绕过这一系统安装检查流程、且不需要验证码的常规做法是改用 `pm install`：

```powershell
adb -s <device>:5555 push C:\Users\<user>\AppData\Local\Temp\opencode\toolchain\shizuku-v13.6.0.apk /data/local/tmp/shizuku.apk
adb -s <device>:5555 shell "pm install -r -t /data/local/tmp/shizuku.apk"
adb -s <device>:5555 shell "rm /data/local/tmp/shizuku.apk"
```

其它机型：`adb install -r shizuku-v13.6.0.apk` 即可；若系统弹出安装确认，按屏幕提示允许。

**启动 Shizuku 服务**（本机 Android 10，adb 已通过 `<device>:5555` 无线连接）：

```powershell
adb -s <device>:5555 shell "am start -n moe.shizuku.privileged.api/moe.shizuku.manager.MainActivity"
```

- 首次启动 Shizuku 会显示引导页；启动器（“启动程序”）会自动尝试通过当前已连接的 adb（`Starting with wireless adb in port 5555...`）启动服务，等待几秒即可。
- 或者按 Shizuku 官方方式在终端执行：`adb shell sh /sdcard/Android/data/moe.shizuku.privileged.api/start.sh`（Android 11+ 建议在 Shizuku 内按“通过无线调试启动”配对；本机 Android 10 直接由启动器启动成功）。
- 验证服务在运行且身份为 `shell`：

```powershell
adb -s <device>:5555 shell "pidof shizuku_server; ps -ef | grep shizuku_server | grep -v grep"
# 期望: shell 20622 1 ... shizuku_server
```

### 4.2 安装 App

```powershell
adb -s <device>:5555 push D:\Project\CodingMe\breezekeys\android\app\build\outputs\apk\debug\app-debug.apk /data/local/tmp/wifihid-debug.apk
adb -s <device>:5555 shell "pm install -r -t /data/local/tmp/wifihid-debug.apk"   # 期望输出 Success
adb -s <device>:5555 shell "am start -n com.codingme.wifihid/.MainActivity"
```

### 4.3 首次授权

1. 首次打开 App，状态卡显示“Shizuku 已连接 · 服务版本 13 / 权限 未授权”。
2. 点“授权 Shizuku”，Shizuku 弹出权限确认页，点“允许”。（仅首次需要；之后始终显示“已授权”。）
3. 点“启动服务”：数秒内变为“运行中”，下方出现二维码卡片和“运行统计”。

## 5. 手工验证步骤与预期信号

### 5.1 界面检查

```powershell
adb -s <device>:5555 shell "uiautomator dump /sdcard/p3_ui.xml; screencap -p /sdcard/p3_app.png"
adb -s <device>:5555 pull /sdcard/p3_ui.xml D:\Project\CodingMe\breezekeys\tools\verify\.runtime\p3_ui.xml
adb -s <device>:5555 pull /sdcard/p3_app.png D:\Project\CodingMe\breezekeys\tools\verify\.runtime\p3_app.png
```

`uiautomator` 文本期望（节选）：

```text
服务状态 | Shizuku | 已连接 · 服务版本 13 | 权限 | 已授权 | 桥接服务 | 运行中
监听地址 | 192.168.2.125:37650 | 客户端 | 等待客户端连接 | 虚拟设备 | 键盘 关 · 鼠标 关
停止服务 | 刷新 IP
扫码连接（Host Sender） | wifihid://192.168.2.125:37650/?psk=<64 hex>&bus=virtual | PSK: <64 hex>
```

截图确认：状态卡各项为绿色/正常文本，二维码完整可扫（白底黑码、四角定位图案齐全），URI 与 PSK 以等宽字体换行显示，有“复制连接 URI”按钮。

### 5.2 子进程身份与端口

```powershell
adb -s <device>:5555 shell "ps -ef | grep -i wifihid | grep -v grep"
adb -s <device>:5555 shell "netstat -an | grep 37650"
adb -s <device>:5555 shell "dumpsys activity services com.codingme.wifihid | grep -E 'ServiceRecord|isForeground'"
```

期望：

```text
u0_a36       20982   646  ... com.codingme.wifihid            # App 进程（普通应用 uid）
shell        23757     1  ... com.codingme.wifihid:service    # Shizuku UserService 进程（uid 2000 shell）
tcp        0      0 0.0.0.0:37650           0.0.0.0:*               LISTEN
* ServiceRecord{... u0 com.codingme.wifihid/.service.KeepAliveService}
  isForeground=true foregroundId=1001 ...
```

### 5.3 PC 通过 Wi-Fi 使用界面上的 PSK 连接

把界面/URI 中的 64 位 hex 写入 `tools\verify\.runtime\phase3.psk`，或直接用 `phase3.ps1` 自动完成。手工方式：

```powershell
$py = "C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe"
$probe = "D:\Project\CodingMe\breezekeys\tools\proto_probe.py"
$psk = "D:\Project\CodingMe\breezekeys\tools\verify\.runtime\phase3.psk"   # 内容为界面上的 PSK
& $py $probe --host 192.168.2.125 --port 37650 --psk-file $psk ping --count 5
```

期望：`[probe] auth+PING PASS  rtt_ms=...`（实测 2.6~4.7ms）。

### 5.4 打字 / 鼠标（UI 验证）

手机上打开“设置 → 搜索”并聚焦搜索框，然后：

```powershell
& $py $probe --host 192.168.2.125 --port 37650 --psk-file $psk full --settle 1.6 --count 5
adb -s <device>:5555 shell "uiautomator dump /sdcard/p3_ui.xml"
```

期望：`probe full` 输出 `typed "ok"`、`mouse square 80px`、`PING/PONG`；`adb pull` 后 XML 中 EditText `text="ok"`；同时 App 界面（回到 App 时）显示“客户端 已连接 192.168.2.204:xxxxx”、“虚拟设备 键盘 开 · 鼠标 开 · LED 无”、统计中 `连接总数/鉴权成功/键盘报告/鼠标报告` 递增；关闭探针后 0.5 秒内回到“等待客户端连接 / 键盘 关 · 鼠标 关”。

> 首次接入 EMUI + 搜狗输入法会重建输入视图，极短窗口内最早按键可能被吞；先发一次 `type --text x` 预热并清空即可稳定（`phase3.ps1` 自动处理）。

### 5.5 后台与熄屏/唤醒

```powershell
# 1) 后台：让 Settings 搜索框聚焦且为空（App 处于后台），然后
& $py $probe --host 192.168.2.125 --port 37650 --psk-file $psk type --text bg --settle 1.6
#    期望 EditText == "bg"

# 2) 熄屏
adb -s <device>:5555 shell "input keyevent KEYCODE_SLEEP; sleep 1.5; dumpsys power | grep -m1 mWakefulness="
#    期望 mWakefulness=Asleep
#    在 PC 侧维持会话 8 秒：
& $py $probe --host 192.168.2.125 --port 37650 --psk-file $psk hold --config 3 --seconds 8 --ping-interval 1.0
#    并且期间在设备上确认两个进程仍然存活：
adb -s <device>:5555 shell "ps -ef | grep -i wifihid | grep -v grep; dumpsys input | grep -E '^  Device [0-9]+: Shizuku Virtual'"
#    期望 HOLD_DONE pings≈7..8；App 进程(u0_a36) 与 service 进程(shell) 均在；两个虚拟设备存在

# 3) 唤醒并解锁（EMUI 键盘锁：上滑）
adb -s <device>:5555 shell "input keyevent KEYCODE_WAKEUP; sleep 0.8; input swipe 540 1700 540 500 250; sleep 1.2; dumpsys power | grep -m1 mWakefulness="
#    期望 mWakefulness=Awake
# 4) 重新聚焦 Settings 搜索框后
& $py $probe --host 192.168.2.125 --port 37650 --psk-file $psk type --text ok --settle 1.8
#    期望 EditText == "ok"
```

> 本机 EMUI 的锁屏休眠时间约 30 秒（与 `settings get system screen_off_timeout` 的 1800000 无关）；唤醒后请尽快完成解锁与输入，`phase3.ps1` 已按此节奏编排。

### 5.6 停止服务（UI）

在 App 中点上滑回到顶部 → 点“停止服务”。期望：

- UI：`桥接服务 已停止`、`监听地址 —`、`客户端 —`、`虚拟设备 —`，二维码与 PSK 文本消失，出现“启动设置”（端口 37650、BUS_VIRTUAL）与“启动服务”按钮；
- `ps -ef | grep wifihid` 只剩 App 进程，`com.codingme.wifihid:service` 消失；
- `netstat -an | grep 37650` 不再有 `LISTEN`；
- `dumpsys activity services com.codingme.wifihid` 中无 `KeepAliveService`；
- 再次点“启动服务”：生成**全新的 PSK**（界面 URI 与之前不同），用旧 PSK 的探针收到 `AUTH_RESULT was failure code 0x01`，新 PSK 正常鉴权。

### 5.7 自动脚本（推荐）

```powershell
cd D:\Project\CodingMe\breezekeys

# 构建 APK + 安装 + 启动 + 全流程验证（Permission 已授权时无需人工介入）
.\tools\verify\phase3.ps1 -Serial <device>:5555

# 跳过构建（APK 已是最新）
.\tools\verify\phase3.ps1 -Serial <device>:5555 -SkipBuild
```

脚本流程：校验 APK 内含 `lib/arm64-v8a/libuhidbridge.so` → 确认 `shizuku_server` 运行 → 若未安装或 APK 大小不一致则 `adb push` + `pm install -r -t` → 校验设备上已解压 `libuhidbridge.so` → 唤醒/解锁 → 打开 App，断言“已连接 · 服务版本”与“已授权”（未授权时点击“授权 Shizuku”并在 Shizuku 权限页自动点“允许/始终允许”，也可手工点）→ 必要时点“启动服务”并等待“运行中” → 从 UI 解析 URI/PSK 并与 `wlan0` IP 比对 → 断言 `:service` 进程用户为 `shell`、端口 `LISTEN`、`KeepAliveService isForeground=true` → PC 用 UI 的 PSK 做 `ping` → 预热后 `full` 打字 `ok` 并读回 EditText → 后台 `type bg` → 熄屏 8 秒保持会话并确认双进程存活 → 唤醒解锁后 `type ok` → 回 App 点“停止服务”，断言进程退出/端口关闭/PSK 清除/KeepAlive 停止。

期望结尾：

```text
[verify] PHASE 3 PASS: Android app + Shizuku UserService verified on <device>:5555
[verify] artifacts: ...\tools\verify\.runtime\phase3_typed_ok.png, phase3_after_wake_ok.png
```

脚本依赖：`adb`（`-Serial`）、Python 3（便携路径 `C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe`）、手机与 PC 同一局域网、Shizuku 已运行、App 已获 Shizuku 授权（仅首次需在手机上点“允许”）。脚本文件含中文 UI 字面量，必须以 **UTF-8 with BOM** 保存（Windows PowerShell 5.1 要求；仓库内文件已带 BOM）。

## 6. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `adb install` 卡住并跳到“应用市场安全检测/请完成安全验证”滑块 | HUAWEI EMUI 对 adb 安装做应用市场风险检测（`adb install`、`packagesinstaller` 都会被路由） | 改用 `adb push` 到 `/data/local/tmp/` 后 `adb shell pm install -r -t /data/local/tmp/xxx.apk`（本机实测直接 `Success`）；或在手机上完成一次滑块验证 |
| Shizuku 启动器一直停在 “Starting with wireless adb in port 5555...” | adb 未连接或端口不是 5555；Android 11+ 需要先在 Shizuku 内用无线调试配对 | 确认 `adb devices` 有设备、手机端开发者选项“USB 调试（安全设置）/无线调试”允许；Android 10 可尝试 `adb shell sh /sdcard/Android/data/moe.shizuku.privileged.api/start.sh`；检查 `pidof shizuku_server` |
| Shizuku 显示已连接但点“启动服务”后提示“绑定 UserService 失败”/超时 | Shizuku 服务在启动后被杀；或 `USER_SERVICE_VERSION` 与正在运行的旧进程不一致（Shizuku 正在重建） | 重新打开 Shizuku 确认 `shizuku_server` 存活；再点一次“启动服务”；查看 `adb logcat -s ShizukuController:V UserServiceManager:V UhidUserService:V ShizukuServiceStarter:V` |
| UI 提示“native library error: UnsatisfiedLinkError ...” | APK 未解压 `.so` 或 ABI 不匹配 | 确认 `dumpsys package com.codingme.wifihid \| grep legacyNativeLibraryDir` 对应目录下有 `libuhidbridge.so`；`packaging.jniLibs.useLegacyPackaging=true` 与 `extractNativeLibs=true` 均已设置 |
| 启动失败：端口绑定失败 | 端口被旧进程占用（例如之前用 adb 启动的 `uhid_daemon` 仍在跑）或端口 <1024 | `adb shell "pidof uhid_daemon"` 后 `kill -TERM <pid>`；在 UI 改端口（1024..65535） |
| 启动失败：虚拟 HID 设备创建失败 | `/dev/uhid` 权限被 ROM 收紧，或 ROM 不识别 `BUS_VIRTUAL` | 参考 `docs/verify-phase1.md` 权限排查；在“启动设置”打开“使用 BUS_USB 回退”后重试 |
| 启动服务后界面一直“启动中…”然后回到“已停止” | 查看状态卡 `lastMessage`：多半是 Shizuku 权限被撤销或 UserService 启动失败 | 重新点“授权 Shizuku”；`adb logcat -s wifi-hid-native:V ShizukuController:V` |
| 首次打字检查 EditText 为空或出现 `x`/`xx` | EMUI + 搜狗输入法在虚拟键盘接入瞬间重建输入视图，吞键或重复 | 脚本已内置“预热一次接入 + 清空 + 最多两次尝试”；手工测试时先发一次 `type --text x` 再清空 |
| 熄屏后测试失败：屏幕自己亮了 / 唤醒后输入不对 | 测试期间有通知或闹钟点亮屏幕；唤醒后未上滑解锁；EMUI 锁屏休眠约 30 秒 | 测试前静音通知；`phase3.ps1` 会在唤醒后立即上滑解锁并操作；手工测试时动作要快 |
| 唤醒后 `mCurrentFocus` 是 StatusBar、无法找到 EditText | 还停在锁屏 | 执行 `adb shell "input swipe 540 1700 540 500 250"` 上滑解锁后再试 |
| 点“停止服务”后 `:service` 进程仍在 | Shizuku 的 `destroy()` 尚未执行完或 App 未能解绑 | 等 1~2 秒；仍存在时 `adb shell "kill -TERM <service pid>"`（`/data/local/tmp/uhid_daemon` 不存在时不会残留）；看 logcat `UhidUserService:V` 是否有 `destroy requested by Shizuku` |
| App 被系统杀死后重新打开，提示“已停止上次遗留的桥接服务（旧 PSK 已失效）” | 符合设计：`daemon(true)` 让 UserService 在 App 进程死亡后仍继续运行，App 重启时自动清理，避免旧 PSK 长期有效 | 点“启动服务”重新生成新 PSK 即可 |
| `gradlew` 下载发行包失败 | 直连 services.gradle.org 被重置 | `gradle-wrapper.properties` 已改用 `mirrors.cloud.tencent.com` 镜像；若镜像也失败可手工下载 gradle-8.9-bin.zip 并修改 `distributionUrl` 为 `file:///...` |
| 构建报 `Invalid STL: c` | `build-android.ps1` 早期版本传了 `-DANDROID_STL=c` | 已移除该参数；使用当前脚本 |
| 构建时 AGP 自动安装 NDK 27.0.12077973 | 未指定 `ndkVersion` | `app/build.gradle.kts` 已固定 `ndkVersion = "27.2.12479018"`（与 `native/build-android.ps1` 使用的 NDK 一致） |

## 7. 真机实测记录（2026-12-22）

设备：HUAWEI BKL-20（BKL-AL20），Android 10 / API 29，EMUI 10.0.0.179（Enforcing），adb 无线 `<device>:5555`，手机 `wlan0 = 192.168.2.125`，PC `192.168.2.204`。

| 项目 | 结果 | 证据 |
|---|---|---|
| 构建 debug APK | 通过 | `app\build\outputs\apk\debug\app-debug.apk`，23,107,562 字节；含 `lib/arm64-v8a/libuhidbridge.so` 与 `lib/armeabi-v7a/libuhidbridge.so`（`packageDebug` + `buildCMakeDebug[arm64-v8a]/[armeabi-v7a]` 成功） |
| 安装 Shizuku v13.6.0 | 通过 | `pm install -r -t` 返回 `Success`；Shizuku 启动器在 13:49:45 以 `shell` 启动 `shizuku_server`（pid 20622） |
| 安装 App | 通过 | `pm install -r -t` 返回 `Success`；`primaryCpuAbi=arm64-v8a`，`legacyNativeLibraryDir=/data/app/com.codingme.wifihid-.../lib`，该目录下有 `libuhidbridge.so` |
| App 首次启动 | 通过 | 13:50:37 Shizuku `RequestPermissionActivity` 弹出→13:50:38 `ShizukuController: Shizuku permission result: granted=true`→13:50:41 Shizuku 创建 UserService（`version=3, daemon=true`）→13:50:43 `UhidUserService created` → `UserService connected` → `wifi-hid-native: listening on 0.0.0.0:37650` |
| UserService 进程身份 | 通过 | `ps -ef`：`shell 21183 ... com.codingme.wifihid:service`；App 进程 `u0_a36 20982 com.codingme.wifihid`；`netstat -an`：`tcp 0 0 0.0.0.0:37650 0.0.0.0:* LISTEN` |
| 界面 | 通过 | 截图 `tools\verify\.runtime\phase3_status.png`：Shizuku 已连接·服务版本 13；权限 已授权；桥接服务 运行中；监听地址 192.168.2.125:37650；客户端 等待客户端连接/已连接；虚拟设备 键盘/鼠标 开/关；停止服务/刷新 IP；二维码卡片（URI+PSK 文本+复制按钮）；运行统计（连接总数/鉴权成功/断开次数等随会话实时变化） |
| UI 二维码 URI 与 PSK | 通过 | UI 文本 `wifihid://192.168.2.125:37650/?psk=8caef77b...0df1&bus=virtual`；PC 探针用该 PSK 经 Wi-Fi 鉴权 `rtt_ms=10.42,3.58,4.06,4.42,4.70` |
| 打字 + 鼠标 + PING | 通过 | `probe full --settle 1.8 --count 5`：`typed "ok"`、`mouse square 80px`、`PING/PONG x5 rtt_ms min=2.81 avg=3.67 max=4.47`；Settings 搜索框 `EditText == "ok"`（截图 `phase3_typed_ok.png`） |
| App 退后台 | 通过 | Settings 在前台（`mCurrentFocus=com.android.settings/.HWSettings`）时 `type --text bg` → `EditText == "bg"`；`phase3.ps1` 同样得到 `EditText == 'bg'` |
| 熄屏 8 秒 | 通过 | `KEYCODE_SLEEP` 后 `mWakefulness=Asleep`；期间 `ps -ef` 同时存在 `u0_a36 20982 com.codingme.wifihid` 与 `shell 21183 com.codingme.wifihid:service`；`dumpsys input` 显示 `Shizuku Virtual Keyboard`(Device 151) 与 `Shizuku Virtual Mouse`(Device 152)；`hold --config 3 --seconds 10 --ping-interval 1.0` 输出 `HOLD_DONE pings=9`；`mInputShown=false`（屏幕熄灭） |
| 唤醒后输入 | 通过 | `KEYCODE_WAKEUP` + 上滑解锁后回到 Settings；`type --text ok --settle 1.8` → `EditText == "ok"`（截图 `phase3_after_wake_ok.png`） |
| 前台保活服务 | 通过 | `dumpsys activity services com.codingme.wifihid`：`KeepAliveService` `isForeground=true foregroundId=1001`；通知记录 `pkg=com.codingme.wifihid id=1001 channel=wifihid_keepalive` |
| UI 停止服务 | 通过 | 点“停止服务”后：仅剩 App 进程（`:service` 消失）、`netstat` 无 `37650 LISTEN`、`KeepAliveService` 计数 0；UI 变为 `桥接服务 已停止`、出现“启动服务”与“启动设置”，无 `wifihid://` 或 `PSK:` 文本 |
| 重新启动 + PSK 轮换 | 通过 | 点“启动服务”后新 UserService `shell 23757 com.codingme.wifihid:service`，端口重新 `LISTEN`，URI 中 PSK 变为 `961b9429...03ca`（与旧值不同）；旧 PSK 探针输出 `AUTH_RESULT was failure code 0x01`，新 PSK `ping` 输出 `rtt_ms=6.04,3.66,3.71` |
| 自动脚本 `tools\verify\phase3.ps1 -Serial <device>:5555 -SkipBuild` | 通过 | 14 项检查全部 PASS，退出码 0，结尾 `PHASE 3 PASS: Android app + Shizuku UserService verified on <device>:5555`（脚本内完成：启动→鉴权→打字→后台→熄屏 8s→唤醒解锁→唤醒后打字→UI 停止） |

**实测说明**

1. **EMUI 安装拦截**：本机 `adb install` 会进入华为应用市场安全检测并要求滑块验证（人工验证，不适合自动化）；`adb push` + `pm install -r -t` 不触发该流程，直接 `Success`。`phase3.ps1` 安装 APK 即采用此方式。
2. **Shizuku 启动**：本机为 Android 10 且已存在 5555 端口的 adb 连接，Shizuku 启动器自动完成启动（`ps` 确认 `shizuku_server` 为 `shell`）。
3. **锁屏休眠**：EMUI 在锁屏界面约 30 秒自动灭屏；`phase3.ps1` 唤醒后立即上滑并操作，全程稳定通过。
4. **PSK 轮换**：每次“启动服务”都重新生成 PSK 并清除旧值；旧 PSK 在服务端持有旧密钥时（同一次运行期间）有效，重启后立即失效。

## 8. 本阶段硬性约束核对

| 红线 | Phase 3 落实 |
|---|---|
| 禁止跨进程传按键 | `IUhidBridge.aidl` 仅 `start/stop/getStatus/getClientAddress/getLastError` + `destroy`；PSK 只在 `start()` 传一次；HID 数据由 UserService 进程内的 `libuhidbridge.so` 直接收发网络包并写 `/dev/uhid` |
| 禁止 Java/Kotlin 手拼 `uhid_event` | Kotlin 侧没有任何 `uhid_event`/HID 报告字节构造代码；全部在 `native/src/uhid_device.c`（直接引用 `<linux/uhid.h>`） |
| 双 `/dev/uhid` 独立描述符 | 复用 Phase 2 `uhidcore`；由客户端 `DEV_CONFIG` 动态独立开关（只开鼠标不影响软键盘） |
| 强制消费内核回包 | 复用 `uhid_device.c` reader 线程（`poll` + `GET_REPORT` 全零应答 + `UHID_OUTPUT`→`KBD_LED`） |
| 防卡键强制复位 | `stop()`、`destroy()`、Shizuku binder 死亡、应用停止服务均走 `uhid_server_stop/destroy` → 全零 8B/7B → `UHID_DESTROY` → `close(fd)`；`UhidUserService.destroy()` 显式再次 `nativeStop()` 后 `System.exit(0)` |
| `TCP_NODELAY=1` + HMAC-SHA256 鉴权 + 5s 心跳看门狗 | 复用 Phase 2 `server.c` / `net.c`（监听与 accepted socket 均设置 `TCP_NODELAY`；3s 鉴权超时；5s 心跳超时） |
| 鼠标发送端合并 | Phase 4 发送端实现（本阶段协议探针直接发送完整报告） |
