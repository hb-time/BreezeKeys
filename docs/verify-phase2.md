# Phase 2 验证手册：Native 守护核心（TCP + 协议 + HMAC + 双线程 UHID）

## 1. 目标与验收标准

把 Phase 1 的 UHID 能力抽象为可复用的 Native 库 `uhidcore`（Phase 3 的 JNI `.so` 直接链接它），并提供可独立运行的守护程序 `uhid_daemon`：

| 验收项 | 标准 |
|---|---|
| 完整帧解析器 | 跨 TCP 分段 / 多帧流水线 / 错误 Magic、Version、Type、Length 立即拒绝（`uhid_proto_tests` 339 项 + 网络级 selftest；Phase 6 增加密码学用例后为 700 项） |
| HMAC-SHA256 鉴权 | RFC 4231 测试向量通过；错误 PSK 返回 `AUTH_RESULT(0x01)` 并断开；3 秒未应答断开；鉴权前任何 HID / `DEV_CONFIG` / `PING` 均被拒绝 |
| 动态开关设备 | `DEV_CONFIG` 1→2→0→3 时 `dumpsys input` 中键盘/鼠标设备独立出现与消失；只开鼠标时软键盘保持显示 |
| 双线程 `poll` UHID | 每个已打开设备一个 reader 线程，消费 `START/OPEN/OUTPUT/GET_REPORT/CLOSE/STOP`；`UHID_OUTPUT` LED 掩码以 `KBD_LED` 回传发送端 |
| 5 秒心跳看门狗 | 鉴权后 5 秒无 `PING` 断开并释放设备；客户端强制杀进程 / EOF 立即走释放流程 |
| 防卡键销毁 | 所有结束路径统一：全零 8B/7B 报告 → `UHID_DESTROY` → reader join → `close(fd)`；结束后 `dumpsys input` 无 `Shizuku Virtual` 设备 |
| 单跳 & `TCP_NODELAY` | 监听与已接受套接字均设置 `TCP_NODELAY=1`；协议解析与 `/dev/uhid` 写入全部在守护进程内完成 |
| 接管策略 | 新连接鉴权通过后自动重置并接管旧会话（旧会话先全零释放，再关闭） |

## 2. 新增 / 变更文件

| 文件 | 作用 |
|---|---|
| `native/include/uhidbridge/crypto.h` `native/src/crypto.c` | 自包含 SHA-256、HMAC-SHA256、常量时间比较、hex 编解码、安全清零 |
| `native/include/uhidbridge/rand.h` `native/src/rand.c` | CSPRNG（`getrandom`，ENOSYS 回退 `/dev/urandom`；失败即拒绝，不降级到 `rand()`） |
| `native/include/uhidbridge/log.h` `native/src/log.c` | 线程安全分级日志（默认写 stderr；PSK/Nonce/报告载荷永不打印） |
| `native/include/uhidbridge/protocol.h` `native/src/protocol.c` | Wire Protocol v1：帧构造、类型/长度白名单、流式解析器 |
| `native/include/uhidbridge/net.h` `native/src/net.c` | 非阻塞监听/接受、`SOCK_CLOEXEC`、`TCP_NODELAY`、对端地址格式化 |
| `native/include/uhidbridge/uhid_device.h` `native/src/uhid_device.c` | 单设备生命周期 + `poll()` reader 线程 + `GET_REPORT` 全零应答 + LED 回调 |
| `native/include/uhidbridge/status.h` `native/include/uhidbridge/server.h` `native/src/server.c` | 单事件循环服务端：accept/鉴权/会话/接管/看门狗/设备按需开关/LED 转发/统一释放 |
| `native/tools/uhid_daemon.c` | Phase 2 独立守护进程（`--port --psk-file [--bind] [--bus] [--verbose]`） |
| `native/tests/uhid_proto_tests.c` | 设备端单元测试（加密向量、帧构造、流式解析、异常帧、CSPRNG） |
| `native/CMakeLists.txt` | `uhidcore` 扩展为完整静态库；新增 `uhid_daemon`、`uhid_proto_tests` 目标 |
| `tools/proto_probe.py` | 仅标准库的独立协议探针 / 异常注入器（第二实现，交叉校验协议） |
| `tools/verify/phase2.ps1` | Phase 2 全自动真机验证脚本 |
| `docs/protocol-v1.md` | Wire Protocol v1、会话状态机、超时、安全模型 |

## 3. 构建命令（Windows）

```powershell
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1 -Abi arm64-v8a -BuildType Release
```

期望产物（`native\build\arm64-v8a\`）：

```text
uhid_smoke_test   ~90 KB
uhid_daemon       ~174 KB
uhid_proto_tests  ~102 KB
libuhidcore.a
```

全部以 `-Wall -Wextra -Werror` 编译；`uhidcore` 仅依赖 libc（无 OpenSSL、无 libc++）。

## 4. 手工验证步骤（ADB）

### 4.1 部署与启动

```powershell
adb -s <device>:5555 push native\build\arm64-v8a\uhid_proto_tests /data/local/tmp/
adb -s <device>:5555 push native\build\arm64-v8a\uhid_daemon /data/local/tmp/
adb -s <device>:5555 shell "chmod 755 /data/local/tmp/uhid_proto_tests /data/local/tmp/uhid_daemon"

# 生成 32 字节随机 PSK（64 个十六进制字符），推送到设备并限制权限
python -c "import secrets; print(secrets.token_hex(32))" > tools\verify\.runtime\phase2.psk
adb -s <device>:5555 push tools\verify\.runtime\phase2.psk /data/local/tmp/wifihid_test.psk
adb -s <device>:5555 shell "chmod 600 /data/local/tmp/wifihid_test.psk"
```

> PSK 同时用于 PC 侧探针，必须与设备上的文件一致。`tools\verify\.runtime\` 已加入 `.gitignore`。

```powershell
# 设备端单元测试
adb -s <device>:5555 shell "/data/local/tmp/uhid_proto_tests; echo RC=$?"

# 后台启动守护进程（uid=2000 shell）
adb -s <device>:5555 shell "nohup /data/local/tmp/uhid_daemon --port 37650 --psk-file /data/local/tmp/wifihid_test.psk > /data/local/tmp/uhid_daemon.log 2>&1 < /dev/null &"
adb -s <device>:5555 shell "cat /data/local/tmp/uhid_daemon.log; ps -ef | grep uhid_daemon | grep -v grep"

# 查看手机 Wi-Fi IP（PC 侧探针的目标地址）
adb -s <device>:5555 shell "ip -4 addr show wlan0 | grep 'inet '"
```

期望日志：

```text
[daemon] uhid_daemon starting (pid=14431, uid=2000, bus=0x06, psk=32 bytes)
[uhid][INFO] listening on 0.0.0.0:37650 (bus=0x06, TCP_NODELAY=1)
[daemon] LISTENING port=37650
```

### 4.2 PC 侧探针（`proto_probe.py`，需 Python 3；本机便携路径 `C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe`）

以下用 `$py`、`$psk`、`$host` 代指：

```powershell
$py   = "C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe"
$psk  = "D:\Project\CodingMe\breezekeys\tools\verify\.runtime\phase2.psk"
$host = "192.168.2.125"    # 手机 wlan0 IPv4
$probe = "D:\Project\CodingMe\breezekeys\tools\proto_probe.py"

# 鉴权 + RTT
& $py $probe --host $host --port 37650 --psk-file $psk ping --count 6

# 一条命令跑完网络级全部用例（约 25 秒）
& $py $probe --host $host --port 37650 --psk-file $psk selftest

# 打字（先在手机上打开“设置 → 搜索”并聚焦输入框）
& $py $probe --host $host --port 37650 --psk-file $psk type --text ok --settle 1.6

# 鼠标正方形（可加 --drag / --click 并配合开发者选项“指针位置”观察）
& $py $probe --host $host --port 37650 --psk-file $psk mouse --drag --step-pause 0.08

# 完整场景：鉴权 + DEV_CONFIG=3 + 打字 "ok" + 鼠标正方形 + PING
& $py $probe --host $host --port 37650 --psk-file $psk full --settle 1.6 --count 5

# 单个异常用例
& $py $probe --host $host --port 37650 --psk-file $psk badpsk
& $py $probe --host $host --port 37650 --psk-file $psk preauth --what kbd
& $py $probe --host $host --port 37650 --psk-file $psk malformed --where active --kind badlen
& $py $probe --host $host --port 37650 --psk-file $psk auth-timeout
& $py $probe --host $host --port 37650 --psk-file $psk takeover
& $py $probe --host $host --port 37650 --psk-file $psk silent --key a
& $py $probe --host $host --port 37650 --psk-file $psk led
```

### 4.3 期望信号

**`ping`**（RTT 单位毫秒；`TCP_NODELAY` 生效后通常 2~10ms）：

```text
[probe] auth+PING PASS  rtt_ms=8.79,3.36,3.36,3.28,4.24,4.47
```

**`selftest`**（10 项全部 PASS，退出码 0）：

```text
[selftest] PASS  auth + PING/PONG (TCP_NODELAY, echoed timestamps) rtt_ms min=4.78 avg=8.60 max=14.78
[selftest] PASS  DEV_CONFIG dynamic toggle 1 -> 2 -> 0 -> 3 kbd -> mouse -> none -> both, session stayed alive
[selftest] PASS  wrong PSK rejected AUTH_RESULT=FAIL + close
[selftest] PASS  pre-auth HID/DEV_CONFIG/PING rejected KBD_REPORT@0.005s, DEV_CONFIG@0.006s, PING@0.003s
[selftest] PASS  malformed frames rejected in active session active badlen + badmagic closed and released
[selftest] PASS  100 pipelined PING frames in one TCP send 100 pipelined PING frames -> 100 matching PONGs
[selftest] PASS  frame split across TCP segments (5/4/5 bytes) KBD_REPORT split 5/4/5 bytes parsed, session alive (ping 4.11ms)
[selftest] PASS  auth timeout (~3s) closed after 3.01s
[selftest] PASS  takeover by newly authenticated session old session closed after 0.202s
[selftest] PASS  silent client heartbeat timeout (~5s) heartbeat timeout closed after 5.08s
[selftest] SUMMARY: 10/10 checks passed
```

**动态开关（另一个终端在 `hold` 期间执行）**：

```powershell
# 终端 A（保持 4 秒，每秒 PING 一次）
& $py $probe --host $host --port 37650 --psk-file $psk hold --config 1 --seconds 4
# 终端 B（约 1.5 秒后）
adb -s <device>:5555 shell "dumpsys input | grep -E '^  Device [0-9]+: Shizuku Virtual'"
```

| `--config` | `dumpsys input` 期望 | 说明 |
|---|---|---|
| `1` | `Shizuku Virtual Keyboard` 1 个，无鼠标 | 不创建鼠标设备 |
| `2` | `Shizuku Virtual Mouse` 1 个，无键盘 | 正在显示软键盘时仅开鼠标，`dumpsys input_method` 中 `mIsInputViewShown=true` 保持不变 |
| `0` | 无任何 `Shizuku Virtual` 设备 | 两个设备均销毁 |
| `3` | 键盘、鼠标各 1 个 | 同时启用 |

**强制杀客户端（模拟断连）**：

```powershell
# 终端 A：鉴权 + 只开键盘 + 按下 'a' 不释放，保持 20 秒
& $py $probe --host $host --port 37650 --psk-file $psk hold --config 1 --key-down a --seconds 20
# 终端 B：确认按键按下
adb -s <device>:5555 shell "dumpsys input | grep -E 'Shizuku Virtual Keyboard|KeyDowns: [1-9]'"
# 终端 B：强杀 PC 侧探针进程后立即查看设备端日志
adb -s <device>:5555 shell "tail -n 10 /data/local/tmp/uhid_daemon.log; dumpsys input | grep -c 'Shizuku Virtual'"
```

期望设备端日志（严格顺序）：

```text
[uhid][INFO] session 192.168.2.204:64587 closed: recv failed: Connection reset by peer
[uhid][INFO] Shizuku Virtual Keyboard: neutral 8-byte report sent
[uhid][INFO] Shizuku Virtual Keyboard: UHID_DESTROY sent
[uhid][INFO] Shizuku Virtual Keyboard: fd closed
```

且 `dumpsys input | grep -c 'Shizuku Virtual'` 输出 `0`。

**静默心跳超时（5 秒）**：

```powershell
& $py $probe --host $host --port 37650 --psk-file $psk silent --key a --wait 8
```

期望：

```text
[probe] KEY_HELD usage=0x04; now silent (no PING)
[probe] SILENT PASS: server closed the connection 5.08s after auth (heartbeat timeout)
```

同时设备端日志出现 `heartbeat timeout (>5s without PING)`，随后两条 `neutral ... report sent` 与 `UHID_DESTROY`。

**键盘 LED 回传（`UHID_OUTPUT` → `KBD_LED`）**：

```powershell
& $py $probe --host $host --port 37650 --psk-file $psk led --settle 1.2 --wait 3
```

期望（探针会自动再按一次 Caps Lock 使其恢复关闭状态）：

```text
[probe] LED PASS: received KBD_LED masks ['0x2', '0x0']; caps_lock=off
```

设备端日志对应：

```text
[uhid][INFO] forwarded KBD_LED mask=0x02 to 192.168.2.204:xxxxx
```

> 部分 ROM 的输入栈不会为虚拟键盘驱动 LED 输出；此时探针输出 `LED INCONCLUSIVE`，验证脚本仅给出 WARN 而不判失败。

**服务优雅退出（SIGTERM）**：

```powershell
adb -s <device>:5555 shell "pidof uhid_daemon"          # 取 PID
adb -s <device>:5555 shell "kill -TERM <pid>"
adb -s <device>:5555 shell "tail -n 16 /data/local/tmp/uhid_daemon.log; dumpsys input | grep -c 'Shizuku Virtual'"
```

期望日志尾部：

```text
[daemon] signal received; stopping server and releasing devices
[uhid][INFO] session ... closed: server stopping
[uhid][INFO] Shizuku Virtual Keyboard: neutral 8-byte report sent
[uhid][INFO] Shizuku Virtual Mouse: neutral 7-byte report sent
[uhid][INFO] Shizuku Virtual Keyboard: UHID_DESTROY sent
[uhid][INFO] Shizuku Virtual Keyboard: fd closed
[uhid][INFO] Shizuku Virtual Mouse: UHID_DESTROY sent
[uhid][INFO] Shizuku Virtual Mouse: fd closed
[uhid][INFO] server stopped (port 37650)
[daemon] stats: connections=.. auth_ok=.. ... device_errors=0
[daemon] stopped cleanly
```

退出码 0，`grep -c` 为 `0`，`ps` 中无 `uhid_daemon`。

### 4.4 自动脚本（推荐）

```powershell
cd D:\Project\CodingMe\breezekeys

# 完整验证（会重新构建、推送、生成新 PSK、启动/停止设备端守护进程）
.\tools\verify\phase2.ps1 -Serial <device>:5555

# 已有构建产物时可跳过构建
.\tools\verify\phase2.ps1 -Serial <device>:5555 -SkipBuild

# 只做协议/设备/释放相关检查，不做 UI 打字检查（无需打开“设置 → 搜索”）
.\tools\verify\phase2.ps1 -Serial <device>:5555 -SkipBuild -SkipUi

# 验证后保留守护进程在设备上继续运行
.\tools\verify\phase2.ps1 -Serial <device>:5555 -SkipBuild -KeepDaemon
```

脚本步骤：设备端单测 → 生成 PSK 并推送 → 读取 `wlan0` IP → 以 shell 身份后台启动守护进程 → 局域网 `ping` 探针 → `selftest` → （可选）打开“设置 → 搜索”并清空输入框 → `DEV_CONFIG` 1/2/0/3 逐个 `dumpsys input` 断言 + 仅鼠标时软键盘保持显示 → Caps Lock LED 转发（并恢复关闭）→ （可选）预热一次硬件键盘接入后由探针 `full` 打字 `ok`、画鼠标正方形、PING，断言 EditText 文本恰为 `ok` 并保存截图 `tools\verify\.runtime\phase2_typed_ok.png` → 按住 `a` 强杀探针进程并断言释放顺序 → 按住 `a` 且双设备在线时 `SIGTERM` 守护进程并断言优雅释放 → 清理（清空输入框、回到桌面、停止守护进程）。

期望结尾：

```text
[verify] PHASE 2 PASS: all automated checks succeeded on <device>:5555
```

脚本需要：`adb`（`-Serial` 在连接多台设备时必填）、Python 3、本机与手机在同一局域网且手机 `wlan0` 可达。

## 5. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `ping` 探针超时 | PC 与手机不在同一网段；手机防火墙/AP 隔离；守护进程监听在 `127.0.0.1` | `adb shell "ip -4 addr show wlan0"` 确认 IP；确认启动未带 `--bind 127.0.0.1`；在 PC 上 `Test-NetConnection <host> -Port 37650` |
| 连接后立即被关闭，日志 `authentication failed` | PC 与设备上的 PSK 不一致（例如重新生成了 PSK 但未重新推送守护进程读取的旧文件） | 重新推送 PSK 文件并重启 `uhid_daemon`（或直接使用 `phase2.ps1` 的 freshen 流程） |
| `auth timeout` 不是约 3 秒，或 `silent` 不是约 5 秒 | 设备负载过高 / 探针计时受 PC 睡眠影响 | 重复一次；`server.c` 中 `AUTH_TIMEOUT_MS=3000`、`HEARTBEAT_TIMEOUT_MS=5000` |
| `DEV_CONFIG=1` 时 `dumpsys input` 仍显示鼠标设备 | 上一次会话未结束（旧客户端仍活着，会先于新 `hold` 的 `DEV_CONFIG` 存在） | 确认 `selftest` 已结束且设备端日志最后是 `fd closed`；脚本每次 `hold` 结束后会轮询等待设备清零 |
| 鼠标设备已创建但 `dumpsys input` 没列出 | 设备刚创建、InputReader 尚未扫描（通常 < 1s） | 脚本在 `HOLD_READY` 后等待 300ms；手工检查请等 1 秒再抓 |
| 打字检查得到 `k`/`okok` 等非 `ok` | 焦点不在输入框；EMUI + 搜狗输入法在“硬件键盘接入”瞬间重建输入视图吞键或重复；Caps Lock 处于开启 | 脚本已内置预热 + 清空 + 最多 2 次尝试；确保“设置 → 搜索”的搜索框可见且无其它弹窗 |
| 打字检查 `EditText` 一直是占位符（没有字） | 输入框未聚焦，或点击了返回/其他控件 | 手工打开“设置 → 搜索”点击输入框后重跑；或先只用 `-SkipUi` 验证非 UI 部分 |
| 仅鼠标会话后软键盘被隐藏 | 键盘设备被意外创建；或测前软键盘本就未显示 | 确认 `dumpsys input` 中无 `Shizuku Virtual Keyboard`；先在手机上点开输入框让软键盘出现再测 |
| 强制杀探针后日志出现 `neutral ... report sent` 但 `UHID_DESTROY` 没出现 | 守护进程被旧版本覆盖 / 非当前二进制 | 重新 `build-android.ps1` 并 `adb push` 覆盖 `/data/local/tmp/uhid_daemon` |
| Windows 上手工重定向后 `phase2.ps1` 报 `probe hold never became ready` | 旧版脚本用 `File.ReadAllText` 读被 `Start-Process` 独占的重定向文件 | 当前脚本已改用 `FileShare.ReadWrite` 打开，无需处理；若自行改写脚本请保留该做法 |
| `LED INCONCLUSIVE` | ROM 不产生 `UHID_OUTPUT` | 不是服务端错误；`server.c` 的转发逻辑由 `KBD_LED` 日志行验证（本机 HUAWEI 实测可收到 `0x2`/`0x0`） |
| 设备端日志出现 `device_errors` 增长或 `failed to create virtual ...` | `/dev/uhid` 权限被收回 / 设备数超限 | 参考 `docs/verify-phase1.md` 的 `/dev/uhid` 权限排查；关闭占用虚拟 HID 的其它工具 |
| 启动时报 `bind(0.0.0.0:37650): Address already in use` | 旧守护进程仍存活 | `adb shell "pidof uhid_daemon"` 后 `kill -TERM <pid>`；`phase2.ps1` 启动前会自动清理 |
| 报 `PSK file must contain 64 hex characters or 32 raw bytes` | PSK 文件被截断或含额外内容 | 用 `python -c "import secrets; print(secrets.token_hex(32))"` 重新生成 |

## 6. 真机实测记录（2026-12-22）

设备：HUAWEI BKL-AL20，Android 10 / API 29，EMUI 10.0.0.179，`<device>:5555`（adb 无线），手机 `wlan0 = 192.168.2.125`，PC 侧 `192.168.2.204`，同一 Wi-Fi 局域网。

| 项目 | 结果 | 证据 |
|---|---|---|
| 交叉编译（`-Wall -Wextra -Werror`） | 通过 | `uhid_daemon` 173,920 B、`uhid_proto_tests` 102,400 B、`uhid_smoke_test` 90,256 B |
| `uhid_proto_tests`（设备端） | 通过 | `[proto_tests] PASS: 339 checks`（Phase 2 当时的用例数；Phase 6 增加 RFC 8439 / KDF / 篡改用例后为 **700 checks**，见 `docs/verify-phase6.md`）（RFC 4231 TC1/2/3/6/7、流式 SHA-256、hex、常量时间比较、帧构造、逐字节/分块解析、8 类畸形帧、CSPRNG） |
| 守护进程 `ps -ef` | 通过 | `shell 14431 1 ... uhid_daemon --port 37650 --psk-file /data/local/tmp/wifihid_test.psk`（uid 2000） |
| 局域网鉴权 + `PING/PONG` | 通过 | `rtt_ms=8.79,3.36,3.36,3.28,4.24,4.47`；`PONG` 原样回显 8 字节时间戳 |
| `selftest` 10 项网络级用例 | 通过 | 10/10（见第 4.3 节）；错误 PSK、鉴权前 `KBD_REPORT`/`DEV_CONFIG`/`PING`、活动会话畸形帧、100 帧流水线、5/4/5 字节拆帧、3.01s 鉴权超时、0.202s 接管、5.08s 心跳超时 |
| `DEV_CONFIG` 动态开关 | 通过 | 1 → `keyboard_devices=1 mouse_devices=0`；2 → `0/1` 且软键盘 `mIsInputViewShown=true` 计数 before=1 during=1；0 → `0/0`；3 → `1/1`；会话结束后归零 |
| LED 回传 | 通过 | `received KBD_LED masks ['0x2', '0x0']; caps_lock=off`；守护进程日志 2 条 `forwarded KBD_LED` |
| 打字 + 鼠标 + PING（探针 `full`） | 通过 | 预热一次接入后，`full --settle 1.6 --count 5`：Settings 搜索框 EditText `text == "ok"`（截图 `tools\verify\.runtime\phase2_typed_ok.png` 可见 `ok` 与搜狗候选栏 `ok/OK/okay/Oklahoma/on`），PING `min=2.94 avg=3.40 max=4.52 ms` |
| 按住 `a` 强杀探针进程 | 通过 | 杀前 `KeyDowns: 1 keys currently down`；杀后日志 `Connection reset by peer` → `neutral 8-byte report sent` → `UHID_DESTROY sent` → `fd closed`，`dumpsys` 设备数 0 |
| 键盘设备写入 → 内核 | 通过（`type ok` 专项 + `getevent`） | `getevent -lt`：`KEY_O DOWN`/`UP`、`KEY_K DOWN`/`UP`（Usage `0x70012`/`0x7000e`）；搜索框最终文本 `ok` |
| 按住 `a` + 双设备在线时 `SIGTERM` 守护进程 | 通过 | `signal received` → 会话 `server stopping` → `neutral 8-byte` + `neutral 7-byte` → 两次 `UHID_DESTROY` + `fd closed` → `stopped cleanly`；退出后设备数 0、无残留进程；统计行 `device_errors=0` |
| 自动脚本 `tools\verify\phase2.ps1 -Serial <device>:5555 -SkipBuild` | 通过 | 全部检查 PASS，退出码 0，`PHASE 2 PASS` |

**实测注意点**

1. **首次接入的 IME 重建窗口**：本机 EMUI + 搜狗输入法在虚拟键盘首次出现时会重建输入视图，极短窗口内最早按键可能被吞或重复；验证脚本与探针在打字前做一次“预热接入”，之后 `ok` 稳定。此现象属于输入法行为（Phase 1 已记录），Phase 4 将用真实物理键盘继续验证中文候选条。
2. **`screencap` 不含硬件光标**：鼠标正方形通过 `getevent` 的 `REL_X/REL_Y` 序列与探针输出验证；需要可视校验时使用 `pointer_location` + `--drag`（见 `docs/verify-phase1.md`）。
3. **Windows PowerShell 5.1 + `Start-Process` 重定向文件**：子进程运行期间读取其 stdout 需以 `FileShare.ReadWrite` 打开，脚本已按此实现。

## 7. 本阶段硬性约束核对

| 红线 | Phase 2 落实 |
|---|---|
| 禁止跨进程传按键 | 网络收包 → 协议解析 → `uhid_device_send_input` 全在同一守护进程的 Native 事件循环线程内完成；无 Binder/AIDL 参与 |
| 禁止 Java/Kotlin 手拼 `uhid_event` | `uhid_device.c` 直接 `#include <linux/uhid.h>` 并整结构体 `write(fd, &ev, sizeof(ev))`；Kotlin 侧（Phase 3）不出现任何 `uhid_event` 结构 |
| 双 `/dev/uhid` 独立描述符 | 每个设备独立 `open("/dev/uhid", O_RDWR \| O_CLOEXEC)` + 独立 `UHID_CREATE2` + 独立 reader 线程（`pthread_create`） |
| 强制消费内核回包 | reader 线程 `poll(fd, wake_pipe)` 持续读取，处理 `UHID_START/OPEN/OUTPUT/GET_REPORT/CLOSE/STOP`；`GET_REPORT` 在写锁内回复全零报告；`UHID_OUTPUT` LED 经唤醒管道回传为 `KBD_LED` |
| 防卡键强制复位 | `disable_devices()` / `drop_active()`：全零 8B/7B → 15ms → `UHID_DESTROY` → join reader → `close(fd)`；覆盖 EOF、reset、协议违规、心跳超时、接管、`DEV_CONFIG` 关闭、写失败、服务停止 |
| `TCP_NODELAY=1` | `net_listen_tcp()` 与 `net_accept_one()` 均 `setsockopt(IPPROTO_TCP, TCP_NODELAY, 1)` |
| HMAC-SHA256 鉴权 | 32B `getrandom` Nonce、`HMAC-SHA256(PSK, Nonce)`、常量时间比较、3s 超时；未鉴权只接受 `AUTH_RESPONSE` |
| 5 秒心跳看门狗 | `HEARTBEAT_TIMEOUT_MS=5000`，仅 `PING` 续期；超时立即走 `drop_active()` |
