# Phase 5 验证手册：异常处理与边缘加固

## 1. 目标与验收标准

| 验收项 | 标准 |
|---|---|
| `/dev/uhid` 自检与权限提示 | Native `uhid_selfcheck()` 在 **UserService 进程（uid 2000/0）** 中检查节点是否存在、能否以 `O_RDWR` 打开，返回代码 0..4 并生成含 uid/errno/节点权限的诊断文本；通过 JNI `nativeSelfCheck/nativeSelfCheckMessage`、AIDL `selfCheck()/selfCheckMessage()` 暴露；App 状态卡显示“环境自检：通过/未通过 + 详细提示”，可随时点“环境自检”重新检测；启动服务前先自检，不通过则直接给出可操作提示并中止启动 |
| 连接冲突策略（接管） | 新连接鉴权通过后服务端立即对旧会话执行“全零报告 → `UHID_DESTROY` → `close`”，再为新会话按 `DEV_CONFIG` 建虚拟设备；App 统计“会话接管”递增；旧会话按住的键被释放 |
| 端口冲突等启动失败提示 | 端口被占用时界面显示“启动失败：端口绑定失败（bind(0.0.0.0:37650): Address already in use）”，不崩溃、可修正后直接重试；其他错误（虚拟 HID 创建失败、参数无效等）同样给出 `errorName + 底层原因` |
| ROM 启动引导 | App 内“兼容与启动引导”卡片 → 可滚动对话框，覆盖通用步骤、HyperOS/MIUI、ColorOS、OriginOS、EMUI、原生 Android、无线调试安全选项、常见问题；同步输出 `docs/rom-setup.md` |
| 熄屏低延迟加固 | `KeepAliveService` 运行期间持有 `WifiLock(WIFI_MODE_FULL_LOW_LATENCY)` 与 `PARTIAL_WAKE_LOCK`，停止服务时释放；Sender `capture` 默认每 250 ms 发一次轻量 PING（`--keepalive-ms`），`hold` 支持 `--ping-ms`；熄屏 15 秒平均 RTT 从 ~86 ms 降到 ~10–12 ms |
| 回归 | 环境自检、单测 339 项（Phase 6 起为 700 项）、UI 自检、ROM 引导、端口冲突、接管、锁、熄屏延迟、停止清理全部由 `tools\verify\phase5.ps1` 自动验证通过（0.6.0 上回归 11 项 PASS，见 `docs/verify-phase6.md` 第 7 节） |

## 2. 本阶段新增 / 变更

```text
native/
├─ include/uhidbridge/selfcheck.h     # 自检代码（0 OK / 1 节点不存在 / 2 权限不足 / 3 驱动不可用 / 4 其它）与接口
├─ src/selfcheck.c                    # stat + open(O_RDWR|O_CLOEXEC) + 中文诊断（uid、strerror、节点权限/属主）
├─ jni/uhid_service_jni.c             # + nativeSelfCheck / nativeSelfCheckMessage（结果缓存供 AIDL 读取）
├─ tests/uhid_proto_tests.c           # 末尾打印 /dev/uhid 自检结果（信息性，不计入断言；Phase 5 时共 339 项，Phase 6 起 700 项）
└─ CMakeLists.txt                     # uhidcore 加入 selfcheck.c（libuhidbridge.so 同步更新）

android/app/
├─ build.gradle.kts                   # versionCode 2, versionName 0.5.0, USER_SERVICE_VERSION 4（JNI/AIDL 变更，Shizuku 会重建 UserService）
├─ src/main/aidl/.../IUhidBridge.aidl # + int selfCheck() = 6; String selfCheckMessage() = 7;
├─ src/main/AndroidManifest.xml       # + CHANGE_WIFI_STATE、WAKE_LOCK（均为普通权限）
└─ src/main/java/com/codingme/wifihid/
   ├─ shizuku/NativeBridge.kt         # + nativeSelfCheck / nativeSelfCheckMessage
   ├─ shizuku/UhidUserService.kt      # 实现 selfCheck()/selfCheckMessage()
   ├─ shizuku/ShizukuController.kt    # UiState + selfCheckCode/selfCheckMessage；绑定与启动前自检；runSelfCheck()
   ├─ service/KeepAliveService.kt     # WifiLock(WIFI_MODE_FULL_LOW_LATENCY) + PARTIAL_WAKE_LOCK，onDestroy 释放
   ├─ ui/ControlScreen.kt             # “环境自检”行 + 诊断文本 + “环境自检”按钮 + “兼容与启动引导”卡片/对话框
   ├─ ui/RomGuide.kt                  # 各 ROM 引导文本（与 docs/rom-setup.md 对应）
   └─ MainActivity.kt                 # onSelfCheck 回调

sender/
└─ src/main.rs                        # capture --keepalive-ms（默认 250ms，0=仅2s心跳）；hold --ping-ms（默认 1000ms）

tools/verify/
├─ phase5.ps1                         # Phase 5 全自动验证脚本（UTF-8 BOM）
└─ win_inject.ps1                     # （Phase 4 已有）未改动

docs/
├─ rom-setup.md                       # ROM 启动/保活/安装/无线调试安全引导 + 常见问题
└─ verify-phase5.md                   # 本文档
```

### 2.1 自检错误码与提示

| 代码 | 含义 | UI/诊断示例 |
|---|---|---|
| 0 | 可读写 | `通过：/dev/uhid 可读写` / `/dev/uhid 可读写（uid=2000，节点权限 0660）。` |
| 1 | 节点不存在 | `/dev/uhid 不存在（No such file or directory；uid=2000）。内核可能未启用 CONFIG_UHID，或该 ROM 隐藏/移除了 uhid 节点。` |
| 2 | 权限不足 | `当前身份无法打开 /dev/uhid（Permission denied；uid=2000，节点权限 0600，属主 0:0）。需要 shell 属于 uhid 组，或 SELinux 策略允许该域访问 uhid_device。` |
| 3 | 驱动不可用 | `/dev/uhid 节点存在但 uhid 驱动不可用（No such device）。内核可能缺少 uhid 模块，或该 ROM 禁用了虚拟 HID。` |
| 4 | 其它错误 | `无法打开 /dev/uhid（<原因>；uid=...）。` 或 native 库异常说明 |

### 2.2 熄屏延迟规律（本机 EMUI 实测，Android 10）

| 场景 | PING 间隔 | 样本数 | avg | max |
|---|---|---|---|---|
| 亮屏 | 200 ms | 8 | 5.5 ms | 7 ms |
| 熄屏（WifiLock + WakeLock；WakeLock 被 EMUI 回收） | 1000 ms | 15 | 86.4 ms | 213 ms |
| 熄屏（同上） | 250 ms | 60 | 11.7 ms | 95 ms |
| 熄屏（`phase5.ps1` 复测） | 250 ms | 60 | 10.2 ms | 138 ms |
| 熄屏（同上） | 150 ms | 100 | 15.0 ms | 117 ms |
| 熄屏（同上） | 100 ms | 25 | 6.6 ms | 10 ms |

结论：EMUI 熄屏后会强制回收应用的 `PARTIAL_WAKE_LOCK`（`dumpsys power` 显示 `Force Released WakeLocks ... 'wifihid:bridge'`），WifiLock（`type=4`）仍保持注册但不足以完全关闭 Wi-Fi 省电；**250 ms 轻量 PING 保活**是实际有效的低延迟手段（`capture` 默认启用）。发送端协议帧本身不变，只是 PING 频率高于“建议每 2 秒一次”的下限。

## 3. 构建命令

```powershell
# 1) Native 库与设备端测试（新增 selfcheck.c）
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1 -Abi arm64-v8a -BuildType Release

# 2) APK（versionName 0.5.0, USER_SERVICE_VERSION 4）
cd D:\Project\CodingMe\breezekeys\android
.\build-apk.ps1

# 3) Sender（新增 --keepalive-ms / --ping-ms）
cd D:\Project\CodingMe\breezekeys\sender
cargo test
cargo build --release
```

## 4. 安装 / 升级说明（重要）

- 本机 HUAWEI EMUI 上，`pm install -r` 更新**已安装**的应用会被路由到华为应用市场安全检测（滑块拼图，人工验证）。本次升级的实际过程：
  1. `adb push app-debug.apk /data/local/tmp/wifihid-debug.apk`；
  2. `adb shell pm install -r -t /data/local/tmp/wifihid-debug.apk`；若屏幕出现“风险提示 → 继续安装”，点“继续安装”；随后可能出现应用市场安全验证页，需要人工完成一次滑块（或在验证页退出后等待 `pm install` 自行返回 `Success`）；
  3. 如更新反复被拦截：`pm uninstall com.codingme.wifihid` 后重新 `pm install -r -t`（全新安装通常直接成功）。**卸载会更换应用 uid，需要重新授权 Shizuku**（见第 5.0 节）。
- 由于 `USER_SERVICE_VERSION` 从 3 升到 4，首次绑定新版本时 Shizuku 会 `destroy()` 旧 UserService 进程并启动新进程（旧的 `UhidUserService.destroy()` 会先 `nativeStop()` 再退出，不会残留虚拟设备）。
- 升级后确认：`adb shell dumpsys package com.codingme.wifihid | grep versionName` → `versionName=0.5.0`。

## 5. 手工验证步骤与预期信号

### 5.0 授权（重装后首次）

打开 App → 状态卡“权限 未授权” → 点“授权 Shizuku” → Shizuku 弹窗“要允许 wifi-hid 无线键鼠使用 Shizuku吗？”→ 点“始终允许”。状态卡变为“权限 已授权”。

### 5.1 环境自检

App 内点“环境自检”（或在启动服务前自动执行）。期望状态卡：

```text
环境自检    通过：/dev/uhid 可读写
            /dev/uhid 可读写（uid=2000，节点权限 0660）。
```

同时 logcat：`adb logcat -s wifi-hid-native:V` → `selfcheck: /dev/uhid 可读写（uid=2000，节点权限 0660）。`。
失败时该行为红色“未通过（代码 N）”，下方显示 2.1 节对应的详细中文提示；随后点“启动服务”会直接提示 `环境自检未通过：...` 且不创建任何设备。

设备端原生自检（adb）：

```powershell
adb -s <device>:5555 push native\build\arm64-v8a\uhid_proto_tests /data/local/tmp/
adb -s <device>:5555 shell "chmod 755 /data/local/tmp/uhid_proto_tests; /data/local/tmp/uhid_proto_tests"
```

期望末段：`[proto_tests] selfcheck code=0: /dev/uhid 可读写（uid=2000，节点权限 0660）。` 与 `[proto_tests] PASS: 700 checks`（Phase 5 当时的输出为 339 checks；`phase5.ps1` 已改为断言 ≥ 339 的动态匹配）。

### 5.2 ROM 启动引导

App 滚到底部 → “兼容与启动引导”卡片 → 点“查看 ROM 启动引导”：弹出可滚动对话框，标题“Shizuku 与 ROM 启动引导”，依次包含 通用要求 / MIUI / HyperOS / ColorOS / realme UI / OriginOS / Funtouch OS / EMUI / HarmonyOS / 原生 Android / 无线调试安全选项 / 常见问题；点“知道了”关闭。截图见 `tools\verify\.runtime\phase5_rom_guide.png`。完整文本也见 `docs/rom-setup.md`。

### 5.3 端口冲突与重试

```powershell
# 1) 用 Phase 2 的守护进程占住 37650 端口
adb -s <device>:5555 push native\build\arm64-v8a\uhid_daemon /data/local/tmp/
adb -s <device>:5555 shell "echo '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef' > /data/local/tmp/p5_daemon.psk; chmod 600 /data/local/tmp/p5_daemon.psk; nohup /data/local/tmp/uhid_daemon --port 37650 --psk-file /data/local/tmp/p5_daemon.psk > /data/local/tmp/p5_daemon.log 2>&1 < /dev/null &"
# 2) App 点“启动服务”
```

期望状态卡出现提示框（截图 `phase5_port_conflict.png`）：

```text
启动失败：端口绑定失败（bind(0.0.0.0:37650): Address already in use）
```

桥接状态仍为“已停止”，按钮可再次点击。释放端口后重试：

```powershell
adb -s <device>:5555 shell "for p in $(pidof uhid_daemon); do kill -TERM $p; done"
```

再点“启动服务” → 进入“运行中”并显示二维码。

### 5.4 连接冲突 / 接管（应用宿主服务实测）

从 App 界面二维码下方取得 URI 中的 PSK 写入 `tools\verify\.runtime\phase5.psk`，然后：

```powershell
$py = "C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe"
& $py tools\proto_probe.py --host 192.168.2.125 --port 37650 --psk-file tools\verify\.runtime\phase5.psk takeover
```

期望：

```text
[probe] session A holds key 'a' (no release sent)
[probe] TAKEOVER PASS: session B took over; session A closed after 0.151s; B ping rtt=4.13/59.80ms
```

含义：会话 A 鉴权并按住 `a`；会话 B 鉴权通过瞬间，服务端对 A 执行全零 → `UHID_DESTROY` → `close`（0.14~0.2 秒），随后按 B 的 `DEV_CONFIG` 重建虚拟设备，B 的 PING 正常。回到 App 向下滚动到“运行统计”，`会话接管` 变为 `1`（截图 `phase5_takeover_stats.png`）。

### 5.5 保活锁

启动服务后：

```powershell
adb -s <device>:5555 shell "dumpsys power | grep -i wifihid"
adb -s <device>:5555 shell "dumpsys wifi | grep -i wifihid"
adb -s <device>:5555 shell "dumpsys activity services com.codingme.wifihid | grep -E 'KeepAliveService|isForeground'"
```

期望：

```text
  mLock:xxxxxxxx PARTIAL_WAKE_LOCK  'wifihid:bridge' ACQ=-5s... (uid=10260 pid=9655)
    WifiLock{wifihid:bridge type=4 uid=1000 workSource=WorkSource{10260}}
  * ServiceRecord{... com.codingme.wifihid/.service.KeepAliveService}
    isForeground=true foregroundId=1001 ...
```

（`type=4` 即 `WIFI_MODE_FULL_LOW_LATENCY`。）熄屏一段时间后可能出现 `Force Released WakeLocks ... 'wifihid:bridge'`（EMUI 行为），见 2.2 节。

### 5.6 熄屏 15 秒延迟复测

```powershell
adb -s <device>:5555 shell "input keyevent KEYCODE_SLEEP; sleep 2; dumpsys power | grep -m1 mWakefulness="   # Asleep
$exe = "D:\Project\CodingMe\breezekeys\sender\target\release\wifihid-sender.exe"
& $exe --uri "<界面 URI>" hold --seconds 15 --config 0 --ping-ms 250
```

期望末行类似：`[hold] held 15.0s: n=60 last=7.0ms avg=11.7ms min=4.0ms max=95.0ms`（对照 `--ping-ms 1000` 的 avg≈86 ms / max≈213 ms）。测试完 `input keyevent KEYCODE_WAKEUP` + 上滑解锁。

### 5.7 停止服务（锁释放）

App 点“停止服务” → “已停止”，`ps -ef` 中 `:service` 消失、`:37650` 不再 LISTEN；再次执行 5.5 节两条 dumpsys 命令应**不再包含** `wifihid:bridge` 的已持有锁与 `WifiLock{wifihid:bridge}`。

### 5.8 自动验证脚本

```powershell
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase5.ps1 -Serial <device>:5555
```

脚本步骤：设备端 `uhid_proto_tests`（339 项 + 自检 code=0）→ 唤醒/解锁/打开 App（自动关闭上次遗留的引导对话框）→ 必要时授权 Shizuku → 停掉正在运行的桥接 → 点“环境自检”并断言“通过：/dev/uhid 可读写”+“uid=2000”文本 → 打开 ROM 引导对话框，断言标题与 HyperOS/ColorOS，滚动后断言后段章节，关闭 → 用 `uhid_daemon` 占住 37650，点“启动服务”，断言出现“端口绑定失败”提示，杀掉 daemon 后重试成功 → 断言 `:service` 为 shell 用户、端口 LISTEN、KeepAliveService 前台、持有 `PARTIAL_WAKE_LOCK 'wifihid:bridge'` 与 `WifiLock{wifihid:bridge type=4}` → 读取 URI，用 `proto_probe.py takeover` 验证接管，滚动读取 App 统计断言“会话接管 ≥ 1” → 熄屏 15 秒，`hold --ping-ms 250` 断言 avg ≤ 30 ms、max ≤ 160 ms → 回 App 点“停止服务”，断言进程退出、端口关闭、持有的 WakeLock 与 WifiLock 均已释放、界面 PSK 清除。脚本不安装 APK（安装/升级流程见第 4 节）。

环境要求：app 版本 0.5.0 已安装并已获 Shizuku 授权；Shizuku 正在运行；`native\build\arm64-v8a\{uhid_proto_tests,uhid_daemon}` 与 `sender\target\release\wifihid-sender.exe` 已构建。

## 6. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `pm install -r` 更新时卡在应用市场安全验证/滑块 | 华为 EMUI 对通过 adb/pm 更新已安装应用做应用市场风险检测 | 在手机上完成一次滑块验证，或等 `pm install` 返回；仍被拦截时 `pm uninstall com.codingme.wifihid` 后全新 `pm install -r -t`（之后需重新授权 Shizuku） |
| 升级后按钮点“启动服务”提示“尚未授予 Shizuku 权限” | 卸载重装后应用 uid 改变，旧授权失效 | 点“授权 Shizuku” → 弹窗点“始终允许” |
| UI 一直显示旧版本 / 自检行不存在 | 旧 APK 未替换成功 | `dumpsys package com.codingme.wifihid \| grep versionName` 应为 0.5.0；检查安装命令输出 `Success` |
| 环境自检 未通过（代码 2，Permission denied） | 当前 shell 身份或 SELinux 不允许打开 `/dev/uhid` | `adb shell "ls -lZ /dev/uhid; getenforce"`；换用允许 shell(uid 2000) 访问 uhid 的设备/内核，或 root 启动 Shizuku |
| 环境自检 未通过（代码 1，节点不存在） | 内核未启用 `CONFIG_UHID` 或 ROM 移除节点 | 该设备无法使用本方案；`adb shell "ls /dev/uhid; zcat /proc/config.gz 2>/dev/null \| grep UHID"` |
| 环境自检 长期停在“未检测” | 尚未绑定 UserService（需要 Shizuku 权限与 binder） | 点“环境自检”或“启动服务”触发绑定；确认 Shizuku 已运行并授权 |
| 引导对话框打开时 `uiautomator dump` 偶发失败 | 对话框遮挡主界面且系统辅助功能服务在动画期间无法进入 idle | 脚本已加入重试与遗留对话框清理；手工验证不受影响 |
| 端口冲突后重试仍失败 | 占用端口的进程未退出 | `adb shell "netstat -an \| grep 37650"` 查看占用者；杀掉 `uhid_daemon` 或在“启动设置”更换端口 |
| `dumpsys power` 出现 `Force Released WakeLocks ... 'wifihid:bridge'` | EMUI 在熄屏后强制回收 partial WakeLock | 正常现象；低延迟由 250 ms PING 保活保证（见 2.2 节） |
| 熄屏延迟仍偏高（avg > 30 ms） | 使用了 `--keepalive-ms 0` 或 `--ping-ms 1000`；或 Wi-Fi 信号弱 / 路由器节能 | 使用 `capture` 默认 250 ms；检查 Wi-Fi 信号、关闭路由节能/AP 隔离 |
| `phase5.ps1` 报 `Expected app versionName 0.5.0` | 设备上仍是旧 APK | 先按第 4 节升级并确认版本 |
| 脚本报 `App UI does not show the Shizuku connection` | 屏幕锁定/引导对话框残留/Shizuku 未运行 | 解锁手机并确认 `pidof shizuku_server`；重新运行脚本（会自动清理遗留对话框） |

## 7. 真机实测记录（2026-12-22）

环境：HUAWEI BKL-AL20（Android 10 / API 29，EMUI 10.0.0.179，adb 无线 `<device>:5555`，`wlan0=192.168.2.125`）；Shizuku v13.6.0（`shell` 身份，pid 20622）；App `com.codingme.wifihid` 0.5.0（`USER_SERVICE_VERSION=4`）。

| 项目 | 结果 | 证据 |
|---|---|---|
| Native 构建（含 `selfcheck.c`） | 通过 | `libuhidbridge.so` 193,592 字节、`uhid_proto_tests` 110,000 字节；`-Wall -Wextra -Werror` 零警告 |
| 设备端 `uhid_proto_tests` | 通过 | `[proto_tests] selfcheck code=0: /dev/uhid 可读写（uid=2000，节点权限 0660）。` + `[proto_tests] PASS: 339 checks`（Phase 5 当时；Phase 6 起为 700 checks） |
| APK 0.5.0 构建与安装 | 通过 | `app-debug.apk` 23,143,614 字节；升级（`pm install -r -t`）过程中遇到 EMUI 应用市场验证，最终 `Success`；`versionName=0.5.0` |
| 重新授权 | 通过 | 重装后“权限 未授权” → 点“授权 Shizuku” → Shizuku 弹窗（始终允许 / 拒绝）→ 点“始终允许” → “已授权” |
| UI 环境自检 | 通过 | 点“环境自检”后状态卡显示 `通过：/dev/uhid 可读写` 与 `/dev/uhid 可读写（uid=2000，节点权限 0660）。`（截图 `phase5_selfcheck.png`）；UserService 进程 `shell ... com.codingme.wifihid:service` |
| ROM 启动引导对话框 | 通过 | 标题“Shizuku 与 ROM 启动引导”，顶部可见 通用要求 / MIUI / HyperOS / ColorOS，滚动后可见 无线调试安全选项 / 常见问题（截图 `phase5_rom_guide.png`）；“知道了”关闭 |
| 端口冲突提示与重试 | 通过 | `uhid_daemon` 占用 37650 时点“启动服务” → UI 提示框 `启动失败：端口绑定失败（bind(0.0.0.0:37650): Address already in use）`（截图 `phase5_port_conflict.png`）；杀掉 daemon 后再次点击 → “运行中”，`:service`（shell）与 `LISTEN :37650` 正常 |
| 保活锁 | 通过 | `dumpsys power`：`mLock:... PARTIAL_WAKE_LOCK 'wifihid:bridge' ACQ=... (uid=10260 pid=9655)`；`dumpsys wifi`：`WifiLock{wifihid:bridge type=4 uid=1000 workSource=WorkSource{10260}}`；`KeepAliveService isForeground=true` |
| 接管（应用宿主服务） | 通过 | `proto_probe.py takeover`：`session A holds key 'a'` → `TAKEOVER PASS: session B took over; session A closed after 0.151s; B ping rtt=4.13/59.80ms`；App 统计 `会话接管=1`（截图 `phase5_takeover_stats.png`） |
| 熄屏 15 秒延迟（250 ms keepalive） | 通过 | 两次实测：avg 10.2 ms / max 138 ms（`phase5.ps1`）、avg 11.7 ms / max 95 ms（手工 `hold --ping-ms 250`）；对照 1 秒 PING：avg 86.4 ms / max 213 ms；100 ms：avg 6.6 ms / max 10 ms |
| 停止服务与锁释放 | 通过 | 点“停止服务” → “已停止”，`:service` 进程退出、`:37650` 关闭，`dumpsys power/wifi` 中不再有已持有的 `wifihid:bridge` 锁，界面无 URI/PSK 文本；EMUI 在熄屏时留下的 `Force Released WakeLocks` 历史行被脚本识别为 WARN 信息 |
| 自动脚本 `tools\verify\phase5.ps1 -Serial <device>:5555` | 通过 | 11 项检查全部 PASS，结尾 `[verify] PHASE 5 PASS: hardening checks succeeded on <device>:5555` |

## 8. 已交付能力总览与已知边界

### 8.1 五个阶段能力一览

| 阶段 | 交付 | 真机验证 |
|---|---|---|
| Phase 1 | `uhid_smoke_test`：纯 Native 双 `/dev/uhid` 冒烟（63B 键盘 / 79B 鼠标描述符） | ✅ `ok` 打字 + 80px 鼠标正方形 + `dumpsys input` 双设备 |
| Phase 2 | `uhidcore` 库 + `uhid_daemon`：流式协议、HMAC-SHA256、`poll` reader 线程、5s 心跳看门狗、全零释放、接管、`KBD_LED` 回传；`proto_probe.py`；339 项设备端单测 | ✅ 10/10 网络级用例 + 强杀/静默/接管/SIGTERM |
| Phase 3 | Android App（Compose）+ Shizuku UserService（`IUhidBridge.aidl`、`UhidUserService`、`KeepAliveService`、QR/PSK） | ✅ 14 项自动检查：`shell` 子进程、PSK 二维码、打字、后台、熄屏 8s 唤醒、UI 停止、PSK 轮换 |
| Phase 4 | Rust + tokio Host Sender：URI/PSK、心跳 RTT、100Hz 鼠标合并（按键即时 Flush）、Windows LL 钩子 + Raw Input / Linux evdev 捕获、键位映射与 IME 扫描码回退 | ✅ 37 项单测 + 真机：`ping`/`type`/`test`、`capture` 键盘（`nihao`、中文候选条）、鼠标正方形/突发合并/按键/滚轮/横向滚轮/后退前进、强杀释放、冻结后 5s 超时释放 |
| Phase 5 | `/dev/uhid` 自检与提示、端口冲突友好报错、ROM 引导、接管复测、WifiLock + WakeLock、250 ms 保活心跳（熄屏延迟 86→~11 ms） | ✅ 11 项自动检查通过 |

### 8.2 已知边界与安全说明

- **传输未加密**：Wire Protocol v1 为明文 TCP；PSK 仅用于 HMAC-SHA256 挑战-应答鉴权（防止未授权控制），不提供击键内容机密性。仅在可信局域网使用；不要在公共 Wi-Fi 使用。
- **UID 依赖**：依赖 Shizuku 以 shell（uid 2000）或 root 运行；若目标 ROM 禁止 shell 访问 `/dev/uhid`（自检代码 2）或移除节点（代码 1），本方案无法绕过（需更换设备/内核或 root）。
- **键位范围**：键盘描述符按规范限定 Usage `0x00..0x65` 与 6KRO；媒体键、F13–F24、小键盘逗号不转发；同时按下超过 6 个非修饰键会被丢弃并提示。
- **鼠标**：相对位移、5 键、垂直/横向滚轮；指针到屏幕边缘后由 Android 钳位（计数不丢失）；Windows 上为 Raw Input 计数（1:1，可用 `--mouse-scale` 缩放）；不做绝对坐标定位。
- **Windows 捕获**：依赖交互式桌面会话（全局钩子 + Raw Input 消息循环）；默认忽略注入事件（自动化测试用 `--allow-injected`）；需要管理员权限的窗口（UAC 提升界面）中的输入不会经过普通完整性级别的钩子。
- **Linux 捕获**：evdev 后端已通过 `x86_64-unknown-linux-gnu` 类型检查，但未在 Linux 实机运行；需要 root 或 `input` 组权限。
- **macOS**：未实现系统捕获（`capture` 会返回明确的不支持错误）；脚本化 `ping/type/mouse/test/hold` 可用。
- **EMUI 特性**：熄屏后强制回收 partial WakeLock；锁屏约 30 秒自动灭屏；通过 adb/pm 更新已安装应用可能触发应用市场滑块验证。这些均不影响已建立连接的输入（250 ms 保活心跳 + UserService 独立进程 + 5 秒服务端超时释放）。
