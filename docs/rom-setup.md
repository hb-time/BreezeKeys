# ROM 启动与保活引导（Shizuku + wifi-hid）

本应用依赖 **Shizuku** 以 `uid 2000 (shell)`（或 root）身份运行一个 Native 服务进程（UserService）来访问 `/dev/uhid`。不同厂商 ROM 对「无线调试启动 Shizuku」、后台保活、第三方 APK 安装的限制差异很大，本文汇总各 ROM 的关键设置；App 内「兼容与启动引导」卡片提供了同一份内容（`ui/RomGuide.kt`）。

## 1. 通用要求与步骤

1. Android 10 及以上；手机与电脑连接**同一个 Wi-Fi**（建议 5 GHz，关闭路由器的 AP 隔离 / 访客网络）。
2. 安装并启动 **Shizuku**（本仓库使用 v13.6.0），确保 `pidof shizuku_server` 存在（`ps -ef` 中用户为 `shell`）。
   - Android 11+：开发者选项 → 无线调试 → 使用配对码配对设备 → 在 Shizuku 中选择「通过无线调试启动（配对）」。
   - Android 10 或已连接 adb：可执行 `adb shell sh /sdcard/Android/data/moe.shizuku.privileged.api/start.sh`，或在 Shizuku 启动器中直接启动。
3. 打开 wifi-hid → 点「授权 Shizuku」→ 在 Shizuku 弹窗点「始终允许」。
4. 点「环境自检」确认显示 **通过：/dev/uhid 可读写（uid=2000，节点权限 0660）**。
5. 点「启动服务」→ 用 Host Sender 扫/粘贴二维码 URI 连接；运行期间保持 Shizuku 与 wifi-hid 在后台存活。

## 2. 各 ROM 要点

| ROM | Shizuku 启动 | 保活 / 权限 | 安装 APK 注意 |
|---|---|---|---|
| **MIUI / HyperOS（小米、红米）** | 开发者选项开启「USB 调试（安全设置）」（允许通过 USB 调试修改权限或模拟点击），否则 Shizuku 无法以 shell 运行；「无线调试」配对后在 Shizuku 内选择无线调试启动 | 关闭「监控 ADB 安装应用」或允许「USB 安装」；应用管理中将 Shizuku 与 wifi-hid 设为「省电策略：无限制」并允许自启动 | 安装被拦截时关闭「安全守护/纯净模式」或使用 `adb push` + `pm install` |
| **ColorOS / realme UI（OPPO、一加、realme）** | 开发者选项打开「USB 调试（安全设置）」与「禁止权限监控」（若有） | 「应用管理 → wifi-hid → 耗电管理」选择「允许完全后台行为」；允许自启动 | 系统「应用安装校验 / 纯净模式」可能拦截：暂时关闭后再安装，或用 `adb push` + `pm install` |
| **OriginOS / Funtouch OS（vivo、iQOO）** | 开发者选项开启「USB 调试（安全设置）」；部分机型需要登录 vivo 账号并插入 SIM 卡 | 电池设置中把 Shizuku 与 wifi-hid 设为「允许高耗电 / 后台高耗电」 | 同上；无线调试端口重启后会变化，需在 Shizuku 内重新配对 |
| **EMUI / HarmonyOS（华为、荣耀）**（本机实测 BKL-AL20 / Android 10） | 开发者选项打开「仅充电模式下允许 ADB 调试」（视版本）；已有 5555 端口 adb 连接时 Shizuku 启动器会自动启动 | 「应用启动管理」设为手动管理并全部允许；锁屏休眠约 30 秒，建议接入电源或调长休眠；系统在熄屏后会强制回收 partial WakeLock（见 §4） | **`adb install` / `pm install` 更新已有应用会被路由到华为应用市场安全检测（滑块验证，需要人工完成）**；全新安装通常可直接成功。被拦截时在手机上完成一次滑块验证，或 `adb push` 后 `pm install -r -t` 并留意安装器「继续安装」弹窗 |
| **原生 Android / Pixel / 其它** | 开发者选项 → 无线调试 → 使用配对码配对设备；在 Shizuku 中选择无线调试启动 | 关闭对 Shizuku 与 wifi-hid 的电池优化 | 无特殊限制 |
| **ROM 不识别 `BUS_VIRTUAL`** | — | 在「启动设置」打开「使用 BUS_USB 回退」（`BUS_USB 0x03`） | — |

## 3. 无线调试安全选项提示

- Android 11+ 每次「使用配对码配对设备」后旧的无线调试端口会失效，需要在 Shizuku 中重新启动服务；部分 ROM 在重启手机后需要重新配对。
- 开发者选项中的「USB 调试（安全设置）」「禁止权限监控」属于高权限开关，仅在可信设备上临时开启。
- **安全边界**：Wire Protocol v1 默认是明文 TCP；32 字节 PSK 只用于 HMAC-SHA256 挑战-应答鉴权，不加密击键与鼠标内容。请只在可信局域网使用，不要在公共 Wi-Fi / 访客网络下运行。需要内容机密性时，在 App「启动设置」打开**启用会话加密（ChaCha20-Poly1305）**（URI 追加 `enc=1`，需新版 Sender）；开启后鉴权通过即切换为每连接独立密钥的加密记录层，详见 `docs/verify-phase6.md`。
- 服务只监听局域网（默认 `0.0.0.0:37650`），每次「启动服务」生成新的 PSK，停止后旧 PSK 立即失效。

## 4. 保活、锁与熄屏延迟

- 运行期间 `KeepAliveService` 显示常驻前台通知，并申请：
  - `WifiManager.WifiLock(WIFI_MODE_FULL_LOW_LATENCY, "wifihid:bridge")`（`dumpsys wifi` 中 `WifiLock{wifihid:bridge type=4 ...}`）；
  - `PowerManager.PARTIAL_WAKE_LOCK("wifihid:bridge")`（`dumpsys power` 中 `PARTIAL_WAKE_LOCK 'wifihid:bridge'`）。
- 本机 EMUI 实测：熄屏后系统会强制回收 partial WakeLock（`dumpsys power` 出现 `Force Released WakeLocks ... 'wifihid:bridge'`），但 `WifiLock` 保持注册。
- **真正的熄屏低延迟手段是更密的轻量心跳**：Host Sender 的 `capture` 默认以 **250 ms** 间隔发送 `PING`（`--keepalive-ms`，0 表示仅用 2 秒常规心跳）；`hold` 可用 `--ping-ms 250` 复现。实测同样熄屏 15 秒：
  - 1 秒一次 PING：avg 86.4 ms / max 213 ms（手机 Wi-Fi 进入省电，单包被 AP 缓存到 DTIM）；
  - 250 ms 一次 PING：avg **10~12 ms** / max 95~138 ms（偶发单次），绝大多数样本 4~10 ms。
- 本应用只负责让输入数据尽快送达 `/dev/uhid`；即使系统把应用进程冻结或杀死，UserService（`daemon=true`，独立 shell 进程）仍继续运行；发送端 5 秒心跳超时后服务端会自动释放所有按键并销毁虚拟设备。

## 5. 常见问题速查

| 现象 | 处理 |
|---|---|
| App 显示「Shizuku 服务未运行」 | 重新启动 Shizuku（无线调试配对 / adb 启动 / Root）；确认 `pidof shizuku_server` 存在 |
| 点「启动服务」提示「Shizuku 权限…」或按钮不可用 | 点「授权 Shizuku」并在 Shizuku 弹窗点「始终允许」；被拒绝后可在 Shizuku 应用管理里重新授权 |
| 「环境自检」未通过（代码 1：节点不存在） | 内核未启用 `CONFIG_UHID` 或 ROM 移除了 `/dev/uhid`，本方案无法在该设备工作 |
| 「环境自检」未通过（代码 2：Permission denied） | 当前 shell(uid 2000) 无法打开 `/dev/uhid`（节点权限/SELinux 限制），需换用允许 shell 访问 uhid 的设备/内核或 root 启动 Shizuku |
| 「启动失败：端口绑定失败」 | 端口被占用（例如 adb 启动的 `uhid_daemon` 仍在运行）：`adb shell "for p in $(pidof uhid_daemon); do kill -TERM $p; done"`，或在「启动设置」换端口后重试 |
| 「启动失败：虚拟 HID 设备创建失败」 | 在「启动设置」打开「使用 BUS_USB 回退」重试；仍失败参考 `docs/verify-phase1.md` 的 `/dev/uhid` 排障 |
| 新连接把旧连接顶掉（会话接管） | 设计行为：新连接鉴权通过后服务端先对旧会话执行全零释放与设备销毁，再为新会话按 `DEV_CONFIG` 重建设备；统计中「会话接管」+1 |
| 停止服务后二维码/PSK 变了 | 设计行为：每次启动生成新的 32 字节 PSK，旧 PSK 立即失效 |
| 熄屏后鼠标偶发一顿一顿 | 使用 `capture`（默认 250 ms keepalive）；若手动 `--keepalive-ms 0` 则可能出现 30~200 ms 抖动 |
| 只有部分按键生效 | 键盘描述符限定 Usage `0x00..0x65`：媒体键、F13–F24、小键盘逗号不转发；同时按下的非修饰键最多 6 个（6KRO） |

更多协议与架构细节见 `docs/protocol-v1.md`、`docs/verify-phase1.md` ~ `docs/verify-phase5.md`。
