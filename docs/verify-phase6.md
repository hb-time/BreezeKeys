# Phase 6 验证手册：可选端到端会话加密（ChaCha20-Poly1305）

## 1. 背景与目标

Phase 1~5 的 Wire Protocol v1 是明文 TCP，32 字节 PSK 只用于 `HMAC-SHA256` 挑战-应答鉴权——能防止未授权控制，但同网段的被动嗅探者仍能看到击键与鼠标内容（此前文档明确列为已知边界）。Phase 6 在**不破坏 v1 兼容性**的前提下增加了一层**可选的端到端加密记录层**：

| 验收项 | 标准 |
|---|---|
| 加密原语 | 自包含 C11 ChaCha20 / Poly1305 / AEAD_CHACHA20_POLY1305（RFC 8439）；Rust 侧使用 `chacha20poly1305` crate；Python 侧纯标准库实现（三方独立实现互相校验） |
| 向量校验 | RFC 8439 §2.3.2（ChaCha20 block）、§2.5.2（Poly1305）、§2.8.2（AEAD）全部通过；会话密钥派生在三方实现中产生相同向量 |
| 协商 | 鉴权通过后 `CRYPTO_REQUEST(0x05, mode=1)` → `CRYPTO_ACCEPT(0x06, mode=1)`（最后一个明文帧），之后双向全部使用加密记录 `Magic(57 4B) Version(81) Type(7F) Length Seq Ciphertext Tag(16)` |
| 密钥 | 每连接独立：`PRK=HMAC-SHA256(PSK, "wifihid/v1/session-key"||auth_nonce)`，`Kc2s/Ks2c=HMAC-SHA256(PRK,"c2s"|"s2c"||0x01)`；会话结束清零 |
| 抗篡改/重放 | AAD 覆盖 14 字节记录头（含 64 位序号）；任一方序号必须严格 +1；Tag 错误、AAD 篡改、方向密钥错误、重放记录、加密会话中的明文帧 → 协议违规 → 全零释放 → 关闭 |
| 兼容 | 不协商加密的客户端（旧 Sender、`proto_probe.py`）继续使用 v1 明文；App 端会话加密开关默认关闭，开启后二维码 URI 追加 `&enc=1`；关闭后恢复明文 |
| 真机验证 | 独立守护进程（`uhid_daemon`）与应用内 UserService 两种宿主上：`crypto_probe.py e2e` 6/6、Rust Sender `--uri`（enc=1）加密 `ping`/`test`/`capture`、手机 Settings 搜索框输入 `ok` 与捕获注入 `nihao` 均成功 |

## 2. 新增 / 变更

```text
native/
├─ include/uhidbridge/crypto.h / src/crypto.c   # + chacha20_block, poly1305_mac, chacha20_poly1305_encrypt/decrypt,
│                                               #   crypto_derive_session_keys (HKDF-like, HMAC-SHA256)
├─ include/uhidbridge/protocol.h / src/protocol.c  # + CRYPTO_REQUEST(0x05) / CRYPTO_ACCEPT(0x06) / ENCRYPTED(0x7F),
│                                               #   VERSION_ENCRYPTED(0x81), 记录长度常量
├─ src/server.c                                 # 鉴权成功后派生 rx/tx 密钥；ACTIVE 中处理 CRYPTO_REQUEST→CRYPTO_ACCEPT；
│                                               # conn_queue_encrypted()；feed_encrypted_bytes() 记录解析/解密/序号校验；
│                                               # 协议违规路径复用全零释放
└─ tests/uhid_proto_tests.c                     # + RFC 8439 block/Poly1305/AEAD 向量、空消息与跨块边界、
                                                #   篡改（密文/标签/AAD/密钥）、原地加解密、KDF 跨实现向量、负向用例（339 → 700 checks）

sender/
├─ Cargo.toml                                   # + chacha20poly1305 = "0.10"
├─ src/crypto.rs                                # 新增：SessionKeys、derive_session_keys、seal_record、open_record、record_total_len
├─ src/protocol.rs                              # + CRYPTO_REQUEST/ACCEPT/ENCRYPTED/VERSION_ENCRYPTED 与记录常量；FrameParser::is_empty()
├─ src/client.rs                                # 读写任务透明加密：EnableCrypto → writer 加封；reader 在 CRYPTO_ACCEPT 时切换并严格校验序号；
│                                               # authenticate(encrypt) 完成协商
├─ src/uri.rs                                   # URI 可选参数 enc=1；ConnectTarget.encrypt；uri() 往返包含 enc=1
└─ src/main.rs                                  # 全局 --encrypt；认证日志显示 transport=ChaCha20-Poly1305 encrypted records / plaintext v1

android/app/
├─ build.gradle.kts                             # versionCode 3, versionName 0.6.0, USER_SERVICE_VERSION 5
├─ net/ConnectionUri.kt                         # build(..., encrypt) → 追加 &enc=1
├─ ui/ControlScreen.kt / MainActivity.kt        # 启动设置新增“启用会话加密（ChaCha20-Poly1305）”开关（SharedPreferences 持久化）
├─ ui/RomGuide.kt                               # 安全选项说明补充会话加密
└─ （UserService / AIDL 不变；仅重新打包了含加密能力的新 libuhidbridge.so）

tools/
├─ crypto_probe.py                              # 新增：纯标准库 ChaCha20-Poly1305 + 记录层；vector / e2e 子命令
└─ verify/
   ├─ phase6.ps1                                # 新增：Phase 6 全自动验证
   └─ phase5.ps1                                # 版本检查 0.6.0、设备单测 check 数改为动态断言（仍回归全部加固项）

docs/protocol-v1.md                             # 新增 §2.3 可选加密传输与安全模型更新
```

### 2.1 记录格式与密钥（与 `docs/protocol-v1.md` §2.3 一致）

```text
CRYPTO_REQUEST(0x05) [1]  ->  CRYPTO_ACCEPT(0x06) [1]   （明文，之后切换）
记录: 57 4B | 81 | 7F | Length(u16 LE) | Seq(u64 LE) | Ciphertext | Tag(16)
      Length = 8 + ciphertext_len + 16        整条记录 = 6 + Length（最大 68 字节）
      AAD    = 前 14 字节（Magic..Seq）        Nonce = 0x00000000 || Seq(u64 LE)
      明文   = 恰好一条 v1 帧（6..38 字节）
密钥: PRK  = HMAC-SHA256(PSK, "wifihid/v1/session-key" || auth_nonce)
      Kc2s = HMAC-SHA256(PRK, "c2s" || 0x01)   Ks2c = HMAC-SHA256(PRK, "s2c" || 0x01)
```

KDF 跨实现向量（PSK=`00..1f`，nonce=`00..1f`）：

```text
c2s = 58c0c25e54dc89006c42af719f42a1c75322cd6c2483caaf541f55a8d0ba9096
s2c = ef83ef30baf39c4ff91eb1f5552ad34e3a9b3e549aca910ba9cf48258f09522c
```

### 2.2 失败处理

- 客户端发送篡改记录、错误方向密钥、重放/乱序序号、加密会话内的明文帧、未知 mode → 服务端记 `protocol violation`、`protocol_errors++`，关闭会话并走统一释放：全零 8B/7B → `UHID_DESTROY` → `close(fd)`。
- 服务端发送的记录被客户端校验失败（Tag/序号/头部）→ Sender 以 `encrypted session error: ...` 结束，主循环走“停止捕获 → 释放按键 → `DEV_CONFIG=0` → 关闭”。
- 未实现加密的旧服务端收到 `CRYPTO_REQUEST` 会按未知类型断开；Sender 给出明确错误（`connection closed during encryption negotiation ... server may be an older build`）。

## 3. 构建

```powershell
# Native（uhidcore / libuhidbridge.so / uhid_daemon / uhid_proto_tests）
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1 -Abi arm64-v8a -BuildType Release

# Android App 0.6.0（USER_SERVICE_VERSION=5）
cd D:\Project\CodingMe\breezekeys\android
.\build-apk.ps1

# Rust Sender（新增 chacha20poly1305 依赖）
cd D:\Project\CodingMe\breezekeys\sender
cargo test              # 41 项单元测试（含 RFC 8439 测试、KDF 向量、记录加解密/篡改测试）
cargo build --release
```

`chacha20poly1305` 由 rsproxy 镜像解析（本机 `~/.cargo/config.toml`）。

## 4. 安装 / 升级

- 与 Phase 5 相同：EMUI 上 `pm install -r` 更新已安装应用会进入华为应用市场安全检测（可能要求滑块人工验证）。本次升级过程：`adb push` → `pm install -r -t`（后台）→ 屏幕“风险提示 → 继续安装”→ 应用市场页点选“已了解此应用存在风险”→ 继续安装 → 出现安全验证页后等待，`pm install` 最终返回 `Success`。
- 升级不改变应用 uid，Shizuku 授权保留；`USER_SERVICE_VERSION` 从 4 升到 5，Shizuku 自动销毁旧 UserService 进程并启动带加密能力的新进程。
- 确认：`adb shell dumpsys package com.codingme.wifihid | grep versionName` → `versionName=0.6.0`。

## 5. 手工验证步骤与预期信号

### 5.1 纯算法向量（无需设备）

```powershell
$py = "C:\Users\<user>\AppData\Local\Programs\Python\Python312\python.exe"
& $py tools\crypto_probe.py vector
```

期望：`[crypto_probe] vector PASS: RFC 8439 AEAD+Poly1305 and session KDF vectors match`。设备端：`/data/local/tmp/uhid_proto_tests` 期望 `[proto_tests] PASS: 700 checks`（含 ChaCha20 block、Poly1305、AEAD 向量、48 组长度/边界往返与篡改、KDF 向量、负向用例）。

### 5.2 独立守护进程（37651）+ Python 探针

```powershell
adb -s <device>:5555 push native\build\arm64-v8a\uhid_daemon /data/local/tmp/
python -c "import secrets; print(secrets.token_hex(32))" > tools\verify\.runtime\p6_daemon.psk
adb -s <device>:5555 push tools\verify\.runtime\p6_daemon.psk /data/local/tmp/p6v.psk
adb -s <device>:5555 shell "chmod 755 /data/local/tmp/uhid_daemon; chmod 600 /data/local/tmp/p6v.psk; nohup /data/local/tmp/uhid_daemon --port 37651 --psk-file /data/local/tmp/p6v.psk > /data/local/tmp/p6v.log 2>&1 < /dev/null &"
& $py tools\crypto_probe.py e2e --host 192.168.2.125 --port 37651 --psk-file tools\verify\.runtime\p6_daemon.psk
```

期望 6 项 PASS：

```text
[crypto_probe] PASS  encrypted session: CRYPTO_REQUEST/ACCEPT + ChaCha20-Poly1305 PING/PONG x5 + KBD_REPORT rtt_ms=4.45,4.05,3.55,4.83,2.97
[crypto_probe] PASS  tampered ciphertext rejected, session dropped
[crypto_probe] PASS  record sealed with wrong direction key rejected
[crypto_probe] PASS  replayed record (sequence mismatch) rejected
[crypto_probe] PASS  plaintext frame in encrypted session rejected
[crypto_probe] PASS  v1 plaintext session still works (backward compatible)
[crypto_probe] SUMMARY: 6/6 checks passed
```

设备端日志（`/data/local/tmp/p6v.log`）对应出现：

```text
[uhid][INFO] session ... switched to encrypted transport (ChaCha20-Poly1305, per-session keys)
[uhid][WARN] protocol violation from ...: encrypted record authentication failed
[uhid][WARN] protocol violation from ...: encrypted record sequence mismatch (replay or reorder)
[uhid][WARN] protocol violation from ...: plaintext frame rejected in encrypted session
```

Rust Sender 直连该守护进程：

```powershell
& $exe --host 192.168.2.125 --port 37651 --psk-file tools\verify\.runtime\p6_daemon.psk --encrypt ping --count 3
# [sender] authenticated (HMAC-SHA256, 32-byte PSK, bus=virtual, transport=ChaCha20-Poly1305 encrypted records)
& $exe --host 192.168.2.125 --port 37651 --psk-file tools\verify\.runtime\p6_daemon.psk ping --count 1
# [sender] authenticated (..., transport=plaintext v1)    ← 未加 --encrypt 仍走 v1 明文
```

### 5.3 App 内开启会话加密（二维码 enc=1）

1. App 停止状态 → “启动设置”卡片最下方打开 **启用会话加密（ChaCha20-Poly1305）** 开关。
2. 点“启动服务”→ 二维码下方 URI 末尾带 `&enc=1`：`wifihid://192.168.2.125:37650/?psk=<64 hex>&bus=virtual&enc=1`。
3. Sender 直接使用该 URI（无需额外参数）：

```powershell
& $exe --uri "wifihid://192.168.2.125:37650/?psk=<64 hex>&bus=virtual&enc=1" ping --count 4
# transport=ChaCha20-Poly1305 encrypted records
& $exe --uri "<同一 URI>" test --settle-ms 1600 --pings 4     # Settings 搜索框获得焦点并清空后
```

期望 `[test] PASS: typed "ok", moved mouse 80 px square, closed cleanly`，手机搜索框 `EditText == "ok"`（截图 `tools\verify\.runtime\phase6_encrypted_test_ok.png`）。
logcat：`adb logcat -d -s wifi-hid-native:V | grep 'encrypted transport'` 出现 `switched to encrypted transport (ChaCha20-Poly1305, per-session keys)`。

4. 捕获路径（同样使用加密 URI）：

```powershell
& $exe --uri "<enc=1 URI>" capture --no-mouse --allow-injected --duration 9
# 另一终端注入 nihao 的扫描码
& "D:\Project\CodingMe\breezekeys\tools\verify\win_inject.ps1" -Scan "31,17,23,1E,18"
```

期望手机搜索框 `EditText == "nihao"`（截图 `phase6_encrypted_capture.png`），capture 汇总 `kbd_reports=10`，首行日志为 `transport=ChaCha20-Poly1305 encrypted records`。

5. 关闭开关后重新启动：URI 不带 `enc=`，Sender 自动回到 `transport=plaintext v1`（旧版 Sender 与 `proto_probe.py` 不受影响）。

### 5.4 自动脚本

```powershell
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase6.ps1 -Serial <device>:5555
```

脚本流程：`phase6.ps1` 依次执行——Python 向量 + 设备端 `uhid_proto_tests`（≥700 checks）→ 启动 `uhid_daemon` 37651 跑 `crypto_probe e2e`（6/6）与 Sender `--encrypt`/明文 `ping` → 打开 App、确认 0.6.0 与已授权 → 停止桥接、打开加密开关、启动并断言 URI 以 `&enc=1` 结尾 → Sender 用该 URI `ping`（断言 encrypted records）→ `crypto_probe e2e` 打 37650（6/6）并检查 logcat → Settings 搜索框预热后执行加密 `test`（EditText == `ok`，最多 3 次，兼容 EMUI 首次接入吞键）→ 加密 `capture`（等虚拟键盘挂载稳定 1.5 s 后注入 `nihao`，EditText == `nihao` 且 `kbd_reports=10`，否则清空后重试最多 3 次）→ 停止、关闭加密开关、重启并断言 URI 无 `enc=`、Sender 为 `plaintext v1` → 停止并断言 PSK 清除。

期望结尾：`[verify] PHASE 6 PASS: encrypted transport verified on <device>:5555`。脚本不安装 APK。

## 6. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `encrypted session error: plaintext frame rejected in encrypted session`（Sender 端或探针） | 服务端仍是旧版（`USER_SERVICE_VERSION < 5` / 旧 `libuhidbridge.so`），在 `CRYPTO_ACCEPT` 后继续发明文帧，或自定义客户端在加密协商后仍发明文 | 更新 App 到 0.6.0（或使用新 `uhid_daemon`）；确认 `logcat -s wifi-hid-native` 看到 `switched to encrypted transport` |
| `connection closed during encryption negotiation ... server may be an older build` | 旧服务端不认识 `CRYPTO_REQUEST(0x05)` | 升级服务端，或去掉 URI 的 `enc=1` / `--encrypt` 使用明文 v1 |
| `authentication failed (AUTH_RESULT=0x01)` | PSK 不匹配（App 重启服务后 PSK 轮换） | 从当前二维码重新复制 URI |
| `encrypted record sequence mismatch` | 同一记录被重放，或自定义客户端并行发送导致序号乱序 | 每个方向只用单一写者、序号严格递增；这是防重放保护，属预期拒绝 |
| 加密 `test` 后 EditText 仍为空 | EMUI + 搜狗输入法在虚拟键盘首次接入的瞬间吞键（与加密无关，见 Phase 1/4 记录） | 先聚焦搜索框执行一次 `type --text x` 预热并清空，再执行 `test`；`phase6.ps1` 已自动处理并最多尝试 3 次 |
| 开启开关后 URI 没有 `enc=1` | 修改开关前已启动服务（URI 在启动时由界面状态生成，开关仅停止时可见） | 停止服务 → 打开开关 → 重新“启动服务” |
| `pm install -r` 更新 App 卡在应用市场安全验证 | EMUI 对 adb/pm 更新已安装应用的风控 | 在手机上完成一次滑块验证，或等验证页超时后 `pm install` 返回 `Success`；被拦截时卸载重装（需重新授权） |
| Sender 报 `encrypted record authentication failed` 但服务端也是新版 | KDF 不一致（自建客户端偏离规格） | 对照 `docs/protocol-v1.md` §2.3 的 label/顺序与 KDF 向量；直接用 `tools/crypto_probe.py vector` 自检 |

## 7. 真机实测记录（2026-12-22）

环境：Windows 11 x64（Rust 1.95 + 便携 Python 3.12）；HUAWEI BKL-AL20（Android 10 / API 29，EMUI 10.0.0.179，`<device>:5555`，`192.168.2.125`）；Shizuku v13.6.0（`shell`）；App `com.codingme.wifihid` **0.6.0**（`USER_SERVICE_VERSION=5`）。

| 项目 | 结果 | 证据 |
|---|---|---|
| C 密码学实现编译与向量 | 通过 | `-Wall -Wextra -Werror` 零警告；`uhid_proto_tests` **700 checks PASS**：RFC 8439 §2.3.2 ChaCha20 block、§2.5.2 Poly1305（及空消息）、§2.8.2 AEAD 密文与 Tag、0..48 字节×33 种 AAD 长度的往返/篡改/原地加密、KDF 跨实现向量、改变 nonce/PSK 的负向用例 |
| Rust 发送端单元测试 | 通过 | `cargo test`：**41 passed**（原 37 + crypto 4：KDF 向量、seal/open 往返与序号绑定、篡改检测、头部校验/明文拒绝） |
| Python 探针向量 | 通过 | `crypto_probe.py vector`：AEAD/Poly1305/KDF 全匹配（修复了探针中一处 s2c 期望串笔误） |
| C↔Rust↔Python 互操作 | 通过 | 三方 KDF 向量一致；Python 封装的记录被 C 服务端解密并回 PONG；Rust 发送端与 Python 探针可同时连接同一服务端；Rust `--encrypt` 连接 C `uhid_daemon` 成功 |
| 独立守护进程 37651（`uhid_daemon`，uid 2000 shell） | 通过 | `crypto_probe.py e2e` **6/6**：加密 PING/PONG×5+`KBD_REPORT`（RTT 3.0~4.8 ms）、篡改密文被拒（`encrypted record authentication failed`）、错误方向密钥被拒、重放被拒（`sequence mismatch`）、加密会话内明文帧被拒、明文 v1 仍可用；Rust `--encrypt ping` 输出 `transport=ChaCha20-Poly1305 encrypted records`，不加 `--encrypt` 输出 `transport=plaintext v1`；守护进程日志 15 次 `switched to encrypted transport` |
| APK 0.6.0 安装 | 通过 | 23,159,698 字节；EMUI 升级流程（继续安装→应用市场风险页→安全验证页等待）后 `pm install` 返回 `Success`；`versionName=0.6.0`；Shizuku 授权保留 |
| App 加密开关与 URI | 通过 | 开启“启用会话加密（ChaCha20-Poly1305）”后启动服务，界面 URI 为 `wifihid://192.168.2.125:37650/?psk=<64 hex>&bus=virtual&enc=1` |
| 应用宿主加密会话（Rust Sender） | 通过 | 直接使用 `enc=1` URI：`authenticated (..., transport=ChaCha20-Poly1305 encrypted records)`，`ping` 4 次成功；加密 `test`：`typed "ok"`、`mouse square 80 px`、`PING/PONG n=6 avg=4.0ms`、`test PASS`，Settings 搜索框 `EditText == "ok"`（截图 `phase6_encrypted_test_ok.png`） |
| 应用宿主加密会话（Python 探针） | 通过 | `crypto_probe.py e2e` 打 37650：**6/6**（加密 PING RTT 3.7~5.1 ms；篡改/错密钥/重放/明文注入均被拒；明文 v1 兼容）；logcat `wifi-hid-native`: `switched to encrypted transport (ChaCha20-Poly1305, per-session keys)` 及对应 4 类 `protocol violation` |
| 应用宿主加密 `capture` | 通过 | `capture --no-mouse --allow-injected --duration 9` + 注入扫描码 `nihao`：`transport=ChaCha20-Poly1305 encrypted records`，`kbd_reports=10`，RTT `avg=4.6ms max=9.0ms`（250 ms keepalive），Settings 搜索框 `EditText == "nihao"`（截图 `phase6_encrypted_capture.png`） |
| 关闭开关恢复明文 | 通过 | 关闭后重启：URI 无 `enc=`，Sender `transport=plaintext v1`、PING 正常 |
| 自动脚本 `tools\verify\phase6.ps1 -Serial <device>:5555 -SkipBuild` | 通过 | 9 项 PASS，`[verify] PHASE 6 PASS: encrypted transport verified on <device>:5555` |
| Phase 5 回归（`phase5.ps1`，0.6.0 + 700 checks + `USER_SERVICE_VERSION=5`） | 通过 | 11 项 PASS：on-device tests 700 checks + selfcheck、Shizuku 连接与授权、UI 自检、ROM 引导、端口冲突友好提示与重试、UserService(shell)+LISTEN+前台保活、PARTIAL_WAKE_LOCK、WifiLock(`WIFI_MODE_FULL_LOW_LATENCY`)、接管（0.148 s 关闭旧会话）、熄屏 15 s 延迟（250 ms keepalive：avg=13.4 ms / max=91 ms）、“停止服务”清理进程/端口/锁/PSK；结尾 `[verify] PHASE 5 PASS: hardening checks succeeded on <device>:5555` |

**实测注意点**
1. 加密 `test` / `capture` 首次未落屏是 EMUI + 搜狗输入法“虚拟键盘接入重建输入视图”吞键所致（明文模式同样存在，且每个新连接重新创建虚拟键盘时都可能出现）：先 `type --text x` 预热并清空后加密 `test` 稳定得到 `ok`；`capture` 等待 1.5 s 后注入并最多重试 3 次；`phase6.ps1` 已内置这些处理。最终一次完整运行输出 9 项 PASS + 1 条 WARN（预热键被 IME 首次接入吞掉，随后第一次 `test` 即得到 `ok`）。
2. EMUI 升级 APK 的应用市场风控依旧；脚本不负责安装。
3. RTT 在 Settings/搜狗前台或手机长时间空闲后仍有偶发尖峰（Phase 5 记录）；`capture` 默认 250 ms keepalive 下加密会话 RTT `avg 4.6 ms / max 9.0 ms`。

## 8. 安全性与边界说明

- **已提供**：可选端到端加密（ChaCha20-Poly1305，AEAD 认证）、每连接独立密钥（PSK + 随机 nonce 派生，c2s/s2c 分离）、AAD 绑定记录头（含序号）、严格序号防重放/乱序、失败即全零释放、v1 明文兼容。
- **未提供 / 已知边界**：无前向保密（PSK 泄露可解密历史流量）；无客户端身份区分（同 PSK 新连接仍会按接管策略替换旧会话）；不防流量分析（可观测消息长度与频率）；明文模式（默认关闭加密时）仍不加密内容；不改变 TCP/局域网安全假设（AP 隔离/防火墙问题另计）。开启 `enc=1` 后，窃听者只能看到记录长度与方向，无法读取击键内容或伪造/重放记录。
- **密钥生命周期**：服务端 `crypto_derive_session_keys` 后立即清零 nonce；`free_conn_slot` 清零整个连接槽位（含 rx/tx 密钥）；发送端 `SessionKeys` 实现 `Drop` 清零、writer/reader 任务结束清零本地副本、`authenticate` 成功后清零 PSK。
