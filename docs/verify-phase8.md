# Phase 8 — BreezeKeys Control Terminal（独立 Android 控制终端）

> 后续变更：固件 0.10.0 已改为 A/B OTA（双 1.75 MB 槽位、otadata、回滚），
> 本文记录的 1,328,992 B / factory 2 MB 分区为 **0.9.0 当时** 的验证快照。
> 当前分区、迁移与 OTA 验收见 [`docs/ota.md`](ota.md)。

> 目标：在不依赖 Wi-Fi、SoftAP、板载屏幕/编码器的前提下，用一台 Android 手机通过 **BLE GATT** 控制 ESP32-C3：
> 连接控制设备 → 配网（2.4G）→ 连接 BLE 键盘 → 发现/配对主机 → 即时切换 → 维护。
> 交付形态：**选项 B —— 独立 Android App（Kotlin + Jetpack Compose Material 3 + MVVM/StateFlow）** + GATT 协议规范。
> 真机验证：HUAWEI BKL-AL20（Android 10 / API 29，1080×2160，`<device>:5555`），2026-12-22 ~ 12-23。

> 命名：产品现名 **BreezeKeys**；本记录写于更名前，截图/历史日志中的“WiFiHID”为当时名称；技术标识 `wifihid` 未变。

## 1. 交付物

| 交付物 | 位置 | 说明 |
|---|---|---|
| 独立控制 App | `android/control/`（`com.codingme.wifihid.control`，v0.1.0，minSdk 29 / targetSdk 35） | 与现有 `com.codingme.wifihid` 宿主 App 同工程、独立 APK；通过 `settings.gradle.kts` 增加 `:control` 模块 |
| Release APK（R8） | `android/control/build/outputs/apk/release/control-release.apk` | **3.9 MB**（未混淆 debug 为 61 MB，`material-icons-extended` 的 dex 占 ~58 MB；R8 + `shrinkResources` 后 3.9 MB）。当前用 debug keystore 签名（开发验证用，发布前需换正式 keystore） |
| ESP32-C3 GATTS 控制服务固件 | `esp/src/ctrl/wh_gatts.c/.h` + `esp/src/wh_esp_main.c`（`BLE GATT control terminal` 段） | `firmware.bin` **1,328,992 B**；RAM 17.8%（58,336 B）/ Flash 65.4%（1,328,590 / 2,031,616 B）；真实 BLE 联调记录见 §9 |
| GATT 协议规范 | [`docs/control-gatt.md`](control-gatt.md) | UUID、MTU 分片、命令/事件/快照 JSON、错误码、时序与 ESP 固件实现清单 |
| 单元测试 | `android/control/src/test/.../ControlProtocolTest.kt` | 15 个 JVM 单测全部通过 |
| 自动化真机流程 | `tools/verify/phase8.ps1` + `tools/verify/phase8_control_flow.py` | 构建 + 单测 + 真机 31 项 UI 流程断言 |
| 截图 | `tools/verify/.runtime/ctrl_*.png` / `ctrl_real_*.png` | 27 张演示模式（§7.4）+ 7 张真实 BLE（§9.5） |

## 2. 设计规范落地（HB Design Tokens）

**颜色**（`ui/theme/Color.kt` → `HbColors`）：

| Token | 值 | 使用 |
|---|---|---|
| 主品牌琥珀蜜橙 | `#FF8000` | CTA、活动主机描边/呼吸点、斜切几何色块、选中态 |
| 活力浅橙 | `#FF9F2A` | 斜切辅助色、日志 TX 标签 |
| 深炭黑 | `#1E1E24` | 标题/正文、Hero 主状态卡、GATT 日志面板、Toast |
| 纯白 | `#FFFFFF` | 卡片、反白文字 |
| 琥珀深橙 | `#E06D00` | Pressed/强调描边 token |
| 暖橙浅底 | `#FFF3E6` | 活动主机高亮底、选中容器、徽章底、Logo 光晕 |
| 石墨灰 / 浅灰蓝 | `#5A5A66` / `#8E8E99` | 次级文字 / 占位与时间戳 |
| 柔和灰 / 页面副底 | `#E5E6EB` / `#F7F8FA` | 1px 描边 / 全局背景 |
| Success / Warning / Error | `#10B981` / `#F59E0B` / `#EF4444`（浅底 `#ECFDF5` / `#FFFBEB` / `#FEF2F2`） | 在线 / 重连与认证失效 / 错误与危险操作 |

**字体**（`ui/theme/Type.kt`）：
- `Fredoka`（可变字体，`FontVariation.weight(700/600)`）：品牌字标、页面大标题、Hero 状态码 `S1/S2/S3`、数字徽标。
- `Plus Jakarta Sans`（可变字体 600/500）：英文标签、状态胶囊、端口/延迟等数值标签。
- `Noto Sans SC`：中文正文使用系统 Noto Sans CJK（`FontFamily.Default`，不内置多 MB CJK 字体）。
- `JetBrains Mono`（可变字体 400/500）：IP:端口、MAC、BLE 地址、PSK 掩码、GATT 日志。
- 三个西文字体以 `res/font/*_variable.ttf` 打包（共约 0.5 MB）。

**品牌标志**：`ui/components/HbLogo.kt` 以 Compose Canvas 绘制「深炭黑极简几何树懒单手拉着琥珀蜜橙气球 + 气球内圆润纯白 HB 字标」，透明背景；顶栏 / 扫描空态（`HbEmptyLogo` 带 `#FFF3E6` 光晕）/ 设置页头部复用。启动图标使用 `res/drawable-xxxhdpi/ic_launcher_foreground.png` 与 `res/drawable/ic_launcher_monochrome.xml`，源文件见 `design/logo`（后续资产整理后改为 `design/logo` 品牌图标与背景 `#FF8000`，见 `design/README.md`）。无 3D、无渐变、无弥散投影；`#FF8000` 仅用于按钮/色块/徽章，不在大面积橙色上排小号正文。

**通用组件**（`ui/components/`）：`HbCard`、`PrimaryButton`（按压/按下色、loading）、`SecondaryButton`、`MiniButton`、`IconActionButton`、`IconBadge`、`PillBadge`（圆点/图标）、`PulseDot`（呼吸点）、`SignalBars`（RSSI 4 格）、`SkeletonList`（骨架屏）、`BleStatusCapsule`、`TopBarBrand`、`ScreenHeader`、`SectionLabel`、`EmptyState`、`ConfirmDialog`、`ToastHost`、`BleReconnectBanner`、`InfoRow`、`QrScannerSheet`。

## 3. 状态模型（`model/DeviceState.kt`）

- **正交 BLE 控制态** `BleLinkState`：`未连接 / 连接中 / 已连接 ESP / 断线自动重连中 / 连接失败`（顶栏胶囊 + 非扫描页顶部警示条 + 手动「立即重连」）。
- **设备主状态** `DeviceState.mainState`：`S1`（未配网·未连接键盘）、`S1 变体`（未配网·已连接键盘）、`S2`（已配网·未连接键盘）、`S3`（已配网·已连接键盘）；由 `wifi.provisioned` + `keyboard.connected` 推导，不单独存储，快照恢复后自动一致。
- **主机生命周期 5 态** `HostPhase`：未发现 → 已发现未配对 → 已配对离线 → 已配对在线（非活动）→ 已配对在线（活动）；另有 `AuthFailed`（认证失败）。
- **过渡/错误子状态**：Wi-Fi `Connecting / ObtainingIp / Failed(wrong_password|ap_not_found|timeout)`；键盘 `Connecting / Failed(timeout|not_hid)`、`kbdScanning / kbdScanDone / kbdCandidates`；主机 `HostOp { Pairing, Connecting, Switching, Disconnecting }`、`hostScanning / hostScanDone / discoveredHosts`、`authFailed`、`offlinePrompt`。它们以行内进度、骨架屏、底部抽屉、弹窗或 Toast 呈现，不替代主状态。

## 4. 信息架构（7 大页面 + 全局组件）

底部悬浮 4-Tab：**首页 / 配网 / 键盘 / 主机**；右上角设置入口（所有 Tab 页）；扫描连接页与设置页不显示底部栏。

| # | 页面 | 实现 | 关键内容 |
|---|---|---|---|
| 1 | BLE 设备扫描与连接 | `ui/screens/ScanScreen.kt` | HB 标志+字标；「真实 BLE / 演示设备」分段切换；扫到 `wifihid-ctrl` 设备卡片（名称/短 ID/地址/RSSI 信号格）；连接中步骤卡（连接→发现服务→订阅 Notify→MTU 247）；已连接卡片（进入控制台/断开）；空态、错误重试；Android 12+ `BLUETOOTH_SCAN/CONNECT` 与 Android 10/11 定位权限说明 + Just Works 安全提示；权限按需动态申请 |
| 2 | Dashboard 首页 | `ui/screens/DashboardScreen.kt` | 顶栏（HB 标志 + BLE 胶囊 + 设置）；深炭黑 Hero 卡 + 橙色几何斜切，显示 `S1 / S1 变体 / S2 / S3` 与下一步 CTA；Wi-Fi 卡（SSID/IP/RSSI 或去配网）；键盘卡（B.O.W/电量/RSSI 或去连接）；活动主机卡（IP:端口、ChaCha20-Poly1305、RTT、在线 x/y；S2 显示「无输入源」警示条）；快速切换条（已配对主机横向卡片：活动=浅橙底+2px 橙描边+呼吸点，在线白底，离线置灰） |
| 3 | Wi-Fi 配网页 | `ui/screens/WifiScreen.kt` | 已连接卡片（SSID/IP/RSSI + 重新配网/忘记网络）；已配网失败卡片；未配网引导；2.4G 热点列表（信号格/加密锁/开放标记，加载骨架屏/空态）；底部抽屉密码输入（明文/密文切换、示例/错误提示、IME Done 提交）；分步进度（连接热点→获取 IP→完成）；成功视图（IP/RSSI）；失败视图（原因 + 重试/取消）；忘记网络二次确认 |
| 4 | BLE 键盘配对与管理 | `ui/screens/KeyboardScreen.kt` | 操作指引卡（让键盘进入 BLE 配对模式 + 不支持经典蓝牙说明）；开始扫描（loading）；扫描骨架屏/无结果空态；候选卡片（名称/地址/RSSI/HID 或非 HID 标识，非 HID 不可连接）；连接中/失败（超时/非 HID）行内提示与重新扫描；已连接卡片（名称/地址/RSSI/电量 86%、断开、忘记、醒目「重新配对」）；确认弹窗（BOW 地址轮换说明） |
| 5 | 主机发现与配对 | `ui/screens/HostsScreen.kt`（发现 Tab） | 未配网提示（去配网）；局域网主机扫描卡（UDP 37652）；「扫码 / 粘贴 URI · 手动 PSK 配对」入口；扫描骨架屏/空态/结果卡片（名称、IP:端口、已发现未配对/已配对离线/在线/认证失败徽章、ChaCha20/明文、RTT、bus）；配对底部抽屉：方式 ① 扫码（CameraX + ZXing core 实时识别）或粘贴/输入 `wifihid://` URI（自动解析 host/port/psk/bus/enc，展示解析预览，非法时明确报错）；方式 ② 手动输入（主机/端口/名称/64 位 hex PSK，实时校验 `n/64`、加密开关、bus 选择）；「配对并连接」/「仅配对」；配对中 loading、错误条；认证失败行内高亮 + 「重新配对」 |
| 6 | 快速切换与主机管理 | `ui/screens/HostsScreen.kt`（切换与管理 Tab） | 深炭黑摘要条（当前活动主机、RTT、在线/离线计数）；在线主机、离线主机分组卡片；活动=橙色浅底+2px 描边+活动中徽章；点击在线非活动 → `use <idx>` →「切换中…」→ Toast「已切换到 xxx」，旧会话保持在线；离线 → 「目标离线」弹窗（重连并切换）；认证失败 → 警示条 +「重新配对」；每台支持连接/断开/重新配对/删除（二次确认） |
| 7 | 设置与诊断 | `ui/screens/SettingsScreen.kt` | 头部 HB 标志+设备名+固件+BLE 胶囊+断开 BLE；诊断信息（设备名/固件/BLE 链路/MAC/当前 IP/剩余 Flash 767 KB（app 分区 2 MB）/剩余 Heap 145 KB/运行时间/当前活动连接列表）；维护（重启 ESP、恢复出厂设置，均二次确认并说明释放会话与清空 NVS）；**演示与异常注入**（仅演示模式：配网结果 4 项、键盘扫描 2 项、键盘连接 3 项、主机发现 2 项、主机认证 2 项、模拟 BLE 断线 4 秒自动重连、恢复默认）；**GATT 通信日志**（深炭黑面板，TX 橙 / RX 绿 / SYS 灰，等宽字体，密码/PSK 脱敏，最近 16 条，可清空） |

**全局组件**：`BleReconnectBanner`（断线/重连中横幅 + 立即重连，除扫描页外全局显示，含设置页）；行内 loading/骨架屏；统一 `ConfirmDialog`（离线/认证失败/忘记/删除/重启/恢复出厂）；`ToastHost`（底部炭黑胶囊，约 2.3 s）。

## 5. 代码结构与架构

```text
android/control/
├─ build.gradle.kts                 # compose + navigation-compose 2.8.5 + lifecycle-viewmodel-compose + camera 1.4.1 + zxing core；release R8
├─ proguard-rules.pro
└─ src/main/
   ├─ AndroidManifest.xml           # BLE 权限、Android 10/11 定位、相机；独立 applicationId
   ├─ res/font + res/drawable       # Fredoka / Plus Jakarta Sans / JetBrains Mono 可变字体；HB 图标
   └─ java/com/codingme/wifihid/control/
      ├─ MainActivity.kt            # edge-to-edge（强制浅色状态栏图标）+ ControlApp
      ├─ model/DeviceState.kt       # 正交 BLE 态、S1~S3、主机 5 态+认证失败、扫描/过度子状态、MockScenarios
      ├─ model/HostUri.kt           # wifihid:// URI 解析/构造、64 hex PSK 校验
      ├─ ble/BleGattProtocol.kt     # ControlGatt(UUID/MTU)、FrameCodec 分片、FrameAssembler 重组、CommandCodec、IncomingParser、StateCodec
      ├─ ble/BleTransport.kt        # 传输抽象 + BleDevice
      ├─ ble/RealBleTransport.kt    # 真实 BLE GATT Client（扫描过滤/CCCD/MTU 247/分片写队列/通知重组/0.5–5s 退避重连）
      ├─ ble/MockEspTransport.kt    # 协议级 ESP32-C3 模拟器 + 故障注入（与真机相同的 JSON 帧）
      ├─ vm/ControlViewModel.kt     # 单一状态源：命令 id/超时/脱敏日志、事件分发、快照合并、配对/离线/恢复出厂事件
      └─ ui/
         ├─ ControlApp.kt           # NavHost 7 路由 + 悬浮底栏 + 断线横幅 + 离线/认证失败弹窗 + Toast + 恢复出厂导航
         ├─ theme/{Color,Type,Theme}.kt
         ├─ components/{HbLogo,Common,QrScanner}.kt
         └─ screens/{Scan,Dashboard,Wifi,Keyboard,Hosts,Settings}Screen.kt
```

**关键设计**

- **单状态源 + 传输无关**：`ControlViewModel` 只与 `BleTransport` 交换换行分隔的 JSON 帧（`incoming: SharedFlow<String>`、`send(frame): Boolean`）。真实 BLE 与模拟器走**同一套**编码/解析/状态机代码，因此演示模式验证的就是真机逻辑。
- **MTU 分片**：`RealBleTransport` 连接后请求 MTU 247（每片 244 B，失败回退 20 B）；写队列串行（Write with Response 优先、30 次重试、900 ms 回调兜底）；通知带行缓冲，超 16 KB 丢弃并恢复；`FrameAssembler` 有专门单测覆盖任意切分/CRLF/超长帧。
- **自动重连**：意外断连后 `Reconnecting` 并 0.5 s / 2 s / 3 s…（≤5 s）退避重连；重连成功自动发 `get_state` 全量恢复界面；期间横幅「立即重连」可打断退避；断线清空在途命令与行内 ops。
- **Mock ESP32-C3**：模拟两台广播设备（`wifihid-ctrl-A720` / `-3F1C`，RSSI 微动）、配网 2 步时序、键盘/主机扫描与连接耗时、主机表 0–7 槽位、RTT、切换 320 ms、重启/恢复出厂时 BLE 掉线重连。场景开关在设置页「演示与异常注入」。
- **离线切换**：对离线/认证失败主机点击切换时前端拦截，仪表盘快速切换条同样处理；「重连并切换」= `host_connect` → 等待 `connected` → `use`（`pendingUseIndex`）。
- **恢复出厂**：确认后发送 `factory_reset`；设备重启断线重连后收到「未配网且主机表为空」快照 → 清空整个回退栈并重建 Dashboard（回到顶部），Toast 提示回到 S1。
- **日志脱敏**：`wifi_connect.password`、`host_pair.psk` 写入 GATT 日志前替换为 `••••••`；URI 解析预览的 PSK 仅显示 `00010203…1e1f (64)`。

## 6. 构建、安装与运行

```powershell
# 1) JVM 单测 + Release APK（R8，约 3.9 MB）
cd D:\Project\CodingMe\breezekeys\android
$env:JAVA_HOME = "C:\Users\<user>\AppData\Local\Android\jdk17"
.\gradlew.bat :control:testDebugUnitTest :control:assembleRelease --console=plain
# 产物：control\build\outputs\apk\release\control-release.apk

# 2) 安装到真机（HUAWEI/EMUI 注意审批弹窗，见 §8）
adb -s <device>:5555 install -r control\build\outputs\apk\release\control-release.apk

# 3) 一键验证（单测 + 构建 + 真机 UI 流程 31 项）
.\tools\verify\phase8.ps1 -Serial <device>:5555
```

首次打开进入「扫描连接」页，默认**真实 BLE**模式（扫描广播 `wifihid-ctrl` 的设备）；点击「演示设备」切换为内置 ESP32-C3 模拟器（自动开始扫描，无需任何权限）。真实 BLE 模式首次扫描会申请 `BLUETOOTH_SCAN`/`BLUETOOTH_CONNECT`（Android 12+）或定位权限（Android 10/11）。

## 7. 验证记录

### 7.1 单元测试（JVM，`:control:testDebugUnitTest`）

`ControlProtocolTest`：**15 tests / 0 failures / 0 errors**（2026-12-23，耗时 0.073 s）：

| 分组 | 用例 |
|---|---|
| HostUri（5） | 手机二维码 URI 解析；缺省端口/virtual/明文；`build→parse` 往返（含 name=PC-Target、usb、enc=1）；非法 scheme/长度/端口/空串拒绝；PSK 与端口校验 |
| GATT/分片（4） | 服务/写/通知/CCCD UUID；`chunkSize(23)=20`、`(247)=244`、`(515)=512`；长 `host_pair` 帧按 MTU 247/23 分片且仅末片含 `\n`；`FrameAssembler` 以 1/7/13/2/64/5/31/1/100 字节不规则切片重组 3 帧 |
| 重组边界（3） | 与 `FrameCodec.chunk(…, 23)` 配套；CRLF 与连续 `\n`；超长帧丢弃后恢复正常且不污染下一帧 |
| JSON 编解码（3） | `CommandCodec`（id/cmd/args、无参数）；`IncomingParser`（ok/error/event/非 JSON）；完整 S3 快照解析（2 主机：virtual+加密+活动、usb+明文+认证失败+null RTT） |
| 扫描结果解析（1） | 非法 Wi-Fi/键盘/主机项忽略；合法项字段映射（地址大写、HID 标记、端口默认） |

### 7.2 真机自动化流程（`tools/verify/phase8_control_flow.py`，演示设备）

设备：HUAWEI BKL-AL20（Android 10，1080×2160，480 dpi，`<device>:5555`）。`tools/verify/phase8.ps1` 结果：**31 PASS / 0 FAIL**（两次完整运行：修复恢复出厂导航后 31/31）。

| 流程 | 断言（全部 PASS） |
|---|---|
| 启动 | 默认真实 BLE 扫描页（空态 + 权限/安全说明）；切「演示设备」→ 自动扫出 `wifihid-ctrl-A720`；连接 → Dashboard **S1** |
| A 首次配网（S1→S2） | 开始配网 → 2.4G 列表（LabNet-2.4 -52 dBm 等 4 项）→ 底部抽屉输入密码（`••••••••`，明文切换可用）→ IME Done 提交 → 分步进度 → **配网成功**（SSID/IP `192.168.2.244`/RSSI -55）→ 完成 → Dashboard **S2**（`已配网 · 未连接键盘`） |
| B 连接键盘（S2→S3） | 连接 BLE 键盘 → 操作指引 → 开始扫描 → 3 个候选（B.O.W `C5:6C:8A:1F:20:9A` -45 dBm / HID；Bluetooth Keyboard；Mi Band 8 非 HID 不可连接）→ 连接 B.O.W → 已连接卡片（地址/信号 -45 dBm/电量 86%）→ Dashboard **S3** |
| C 发现并配对主机 | S3 Hero「切换主机」→ 管理 Tab 空态 → 去发现主机 → 扫描局域网 → 发现 3 台（`局域网主机 · 3`，含 PC-Target）→ 配对 BKL-AL20（URI 模式：`wifihid://192.168.2.125:37650/?psk=…&bus=virtual&enc=1` → 解析预览 → 配对并连接）→ 在线·活动中；配对 PC-Target（`192.168.2.204`）→ 在线·非活动（可切换） |
| D 日常切换（S3） | 点击 PC-Target「切换」→ Toast「已切换到 PC-Target」→ PC-Target 在线·活动中、BKL-AL20 仍在线可切回 → 首页活动主机为 PC-Target |
| E 离线目标 | 管理 Tab 断开当前活动主机 PC-Target → 进入离线主机组；首页快速切换条显示「离线 · 点击重连」→ 点击 → 弹窗「目标离线」→「重连并切换」→ 自动 `host_connect` 后 `use` 成功（活动主机 PC-Target） |
| F 恢复出厂 | 设置 → 恢复出厂设置 → 二次确认弹窗（说明释放会话/清空 NVS）→「清空并重启」→ 设备重连并回到 **S1**（`未配网`），Dashboard 顶部重建 |

### 7.3 补充手工验证（同一轮真机）

- **错误/过渡态注入**（设置页「演示与异常注入」）：配网「密码错误」→ 抽屉显示「配网失败 · 密码错误，请检查后重试」+ 步骤条第 1 步红叉 + 重试/取消（`ctrl_20_wifi_failed.png`）；切回「连接成功」重试成功（`ctrl_21_wifi_success_sheet.png`）。键盘连接「连接超时」→ 行内错误卡「连接失败：B.O.W · 连接超时，请确认键盘处于 BLE 配对模式并靠近设备」+ 重新扫描（`ctrl_23_keyboard_timeout.png`）；切回「连接成功」后从候选中连接 B.O.W 成功（`ctrl_24_keyboard_connected.png`）。主机认证「PSK 已轮换」→ `host_connect` 后卡片显示「认证失败」徽章 + 警示条「认证失败：PSK 已轮换，需重新配对」+「重新配对 / 需要新的 PSK」（`ctrl_26_host_auth_failed.png`）；快速切换条离线/失效主机点击 → 全局弹窗「认证失败 · 需重新配对」→「去重新配对」跳到发现页并打开预填的配对抽屉（`ctrl_28_auth_failed_dialog.png`）；切回「认证正常」重新走 URI 配对 → PC-Target 恢复在线并可切换。
- **URI 校验错误态**：输入非法 URI（PSK 非 64 hex）→ 行内红字「URI 无效：URI 中缺少合法的 64 位十六进制 PSK」，按钮禁用；合法 URI → 绿色预览卡（主机 `192.168.2.125:37650`、PSK `00010203…1e1f (64)`、`virtual`、`enc=1 · 加密会话`）（`ctrl_12_pair_uri_parsed.png`）。
- **BLE 断线自动重连**：设置页点击「模拟 BLE 断线 4 秒后自动重连」→ 顶部出现橙色警示条「BLE 控制连接断开，正在自动重连…」+「立即重连」（`ctrl_18_ble_reconnecting.png`），4 秒后自动恢复并重新 `get_state`，警示条消失，界面数据保持。
- **导航修复复测**：主机（发现/管理 Tab，滚动后）→ 底栏「首页」→ 正确回到 Dashboard（修复 `restoreState` 还原旧主机页的问题）；Hero「切换主机」→ 管理 Tab；「去重新配对」→ 发现 Tab；HostCard 徽章改 `FlowRow` 并将删除按钮移至操作行后，`ChaCha20`/`30 ms` 徽章不再被裁切（`ctrl_15_hosts_manage.png`）。
- **GATT 日志面板**：设置页底部深炭黑面板显示 `TX #n wifi_connect {"ssid":…,"password":"••••••"}`、`RX result …`、`SYS` 等最近条目，密码/PSK 已脱敏（`ctrl_17_settings_demo_log.png`）。

### 7.4 截图（`tools/verify/.runtime/`）

| 文件 | 内容 |
|---|---|
| `ctrl_01_scan_real.png` | 扫描连接页（真实 BLE 模式，未发现设备空态 + HB 空态标志 + 权限/Just Works 说明） |
| `ctrl_02_scan_demo.png` | 演示模式扫描到两台 `wifihid-ctrl-*` 设备 |
| `ctrl_03_dashboard_s1.png` / `ctrl_29_dashboard_s2.png` / `ctrl_14_dashboard_s3.png` | 首页 Hero 三种主状态（S1 / S2 / S3） |
| `ctrl_04_wifi_list.png` | Wi-Fi 配网页 2.4G 热点列表 |
| `ctrl_20_wifi_failed.png` / `ctrl_21_wifi_success_sheet.png` | 配网抽屉：密码错误失败视图（步骤条第 1 步红叉、原因、重试/取消）/ 配网成功（SSID、IP、RSSI） |
| `ctrl_07_keyboard_idle.png` / `ctrl_22_keyboard_scan.png` / `ctrl_23_keyboard_timeout.png` / `ctrl_24_keyboard_connected.png` | 键盘页：指引 / 扫描候选（HID 与非 HID）/ 连接超时失败 / 已连接 B.O.W |
| `ctrl_09_hosts_discover.png` | 主机发现与配对 Tab（3 台发现结果） |
| `ctrl_12_pair_uri_parsed.png` | 配对抽屉 URI 解析预览（PSK 掩码、enc=1） |
| `ctrl_11_hosts_paired.png` / `ctrl_13_hosts_switched.png` | 配对后（BKL 活动、PC 在线）与切换后（PC 活动、BKL 仍在线） |
| `ctrl_15_hosts_manage.png` / `ctrl_27_dashboard_quick_switch.png` | 切换与管理 Tab；首页快速切换条（活动/离线卡片） |
| `ctrl_26_host_auth_failed.png` / `ctrl_28_auth_failed_dialog.png` / `ctrl_30_offline_dialog.png` | 认证失败行内状态 / 认证失败弹窗 / 目标离线弹窗 |
| `ctrl_16_settings.png` / `ctrl_17_settings_demo_log.png` | 设置与诊断页（头部/诊断/连接列表）与演示注入 + GATT 日志面板 |
| `ctrl_18_ble_reconnecting.png` | BLE 断线自动重连顶部警示条 |
| `ctrl_31_factory_confirm.png` / `ctrl_32_dashboard_s1_after_reset.png` | 恢复出厂二次确认弹窗 / 恢复后回到 S1 |
| `ctrl_13b_reconnected_switched.png` | 「重连并切换」完成后的快速切换条（PC-Target 活动） |

## 8. 已知边界与下一步

1. **ESP32-C3 侧 GATT 控制服务已实现并完成真实 BLE 联调（2026-12-23，见 §9）**：固件侧 `CONFIG_BT_GATTS_ENABLE=y`，新增 `esp/src/ctrl/wh_gatts.c/.h` 与 `esp/src/wh_esp_main.c` 控制协议段，已烧录到实体板并经控制 App 真实 BLE 连接验证（扫描/连接/MTU 247/真实快照/真实 2.4G 扫描/真实 `wifi_connect`/真实主机配对+加密连接+切换/真实 `kbd_scan`）。仍保留的联调边界见 §9.4：BOW 需处于配对模式才能通过 GATTC 成功 attach（非配对模式下尝试连接会触发 Phase 7 既有的 15 s `bt_open` 看门狗重启）；手机桥接服务联调时未运行，手机侧 host 在线会话未在真实模式下复测。
2. **相机扫码路径**：`QrScannerSheet` 使用 CameraX Preview + ImageAnalysis + ZXing `PlanarYUVLuminanceSource` 实时解码，相机权限与降级 UI 已实现；本轮真机验证走了「粘贴/输入 URI」路径并验证了解析与配对，未用实体二维码跑相机取景（需后续补一次带屏二维码实测）。
3. **Just Works 配对**：第一版控制服务无 MITM 防护，界面上已明示；后续升级 LE Secure Connections + Bonding，并对写特征加加密/授权要求。
4. **抽屉与软键盘**：配对抽屉手动模式在软键盘弹出时会覆盖底部按钮，抽屉内容可滚动（`verticalScroll + imePadding`）；后续可将主/次按钮固定在抽屉底部（`Scaffold.bottomBar` 或 `navigationBarsPadding` 布局）以进一步优化。
5. **Release 签名**：`release` 当前复用 debug keystore 仅为真机验证；分发前替换为正式 keystore。Debug 变体 61 MB 仅因 `material-icons-extended`，Release（R8）3.9 MB；如介意编译耗时/体积可后续换成自绘图标集。
6. **EMUI/HarmonyOS 安装提示**：`adb install` 或 `pm install` 会依次弹出系统「风险提示 → 继续安装」与华为应用市场「安全提示 → 勾选已了解 → 继续安装」，多次安装可能触发滑块验证；验证时可临时 `pm disable-user --user 0 com.huawei.appmarket` 绕过应用市场扫描页，安装后 `pm enable com.huawei.appmarket` 恢复。
7. **输入法**：`adb shell input text` 在搜狗输入法（中文/9 键或英文）下会改写开头字符（`00010203…` 变成 `food…`），导致 URI/PSK 校验失败；验证时临时切到系统拉丁输入法（`ime set com.huawei.ohos.inputmethod/com.android.inputmethod.latin.LatinIME`），完成后已恢复原输入法。App 自身输入框逻辑不受此影响（真实用户键盘输入正常）。

## 9. ESP32-C3 GATTS 控制服务与真实 BLE 联调（2026-12-23）

### 9.1 固件构建与烧录

- 配置：`esp/sdkconfig.defaults` 由 `CONFIG_BT_GATTS_ENABLE=n` 改为 `=y`（GATTC 保持开启，`CONFIG_BT_CTRL_BLE_MAX_ACT=6`、BTC 8192 / BTU 6144 不变）；删除旧 `sdkconfig.esp32c3` 由 PlatformIO 重新生成（注意 `sdkconfig.defaults` 必须保持纯 ASCII，否则 kconfgen 在 GBK locale 下报 `UnicodeDecodeError`）。
- 代码：`esp/src/ctrl/wh_gatts.c/.h`（GATTS 传输）+ `esp/src/wh_esp_main.c` 的 `BLE GATT control terminal` 段（`ctrl_task` / 命令队列 / 快照对比 / 事件）；`esp/src/CMakeLists.txt` 加入 `ctrl/wh_gatts.c` 与 `ctrl` include；详细实现见 `docs/control-gatt.md` §7。
- 构建产物（PlatformIO `env:esp32c3`，ESP-IDF 5.4）：

| 指标 | 数值 |
|---|---|
| `firmware.bin` | **1,328,992 B**（较纯 HID 固件 1,245,936 B 增加约 83 KB） |
| 静态 RAM | **17.8%**（58,336 / 327,680 B；较之前 15.3% / 50,208 B +8.1 KB） |
| Flash（PIO 统计） | **65.4%**（1,328,590 / 2,031,616 B；app 分区剩余约 702 KB） |
| GATTS 句柄 | `service started (write=0x002a notify=0x002c cccd=0x002d)` |
| 广播名 | `wifihid-ctrl-<MAC4>`（MAC `02:00:00:00:00:01` 末两字节） |

- 烧录命令：`pio run -e esp32c3 -t upload --upload-port COM3`（实体板 COM3 原生 USB Serial/JTAG）。
- 启动串口摘要：`wh-gatts: service started (write=0x002a notify=0x002c cccd=0x002d)` → `[ctrl] BLE GATT control service "wifihid-ctrl-<MAC4>" advertising (service 77696669-6869-6400-6374-726c00000001)` → Wi-Fi 自动连接 `LabNet-2.4` 获取 `192.168.2.244` → `[ctrl] wifi connected: 192.168.2.244` → 自动连接 NVS 中的活动主机 `[1] PC-Target`（`transport=ChaCha20-Poly1305 encrypted records`）。

### 9.2 真实 BLE 链路验证（控制 App ↔ ESP32-C3 ↔ PC 目标）

测试环境：HUAWEI BKL-AL20（Android 10，`<device>:5555`，蓝牙开启、定位权限已授予）运行控制 App 真实 BLE 模式；ESP32-C3 实体板（固件如上，Wi-Fi `192.168.2.244`）；Windows PC `192.168.2.204` 运行 `wifihid-sender.exe --psk-file … serve --port 37650 --name PC-Target`。

| 步骤 | 实测结果 |
|---|---|
| 真实 BLE 扫描 | App 扫描到 **`wifihid-ctrl-<MAC4>`**（`ID <MAC4> · 02:00:00:00:00:01`，-50 dBm）——ESP 广播包（Flags + 完整名称）被 Android 低延迟扫描直接识别（`ctrl_real_01_scan.png`） |
| 真实 GATT 连接 | 点击连接后自动进入 Dashboard，顶栏「已连接 ESP」；ESP 串口：`control terminal connected (conn_id=0, bda=59:76:15:fa:ea:51)` → `control notifications enabled (cccd=0x0001)` → **`MTU = 247`**（修复后的 App 在 CCCD 写完成后才请求 MTU） |
| 真实 `get_state` 快照 | Dashboard 显示 **S2**、Hero 文案「已连接 PC-Target，但尚未连接 BLE 键盘：当前无输入源」；Wi-Fi 卡 `LabNet-2.4 / 192.168.2.244 / RSSI -23 dBm`；活动主机 `PC-Target 192.168.2.204:37650 / ChaCha20-Poly1305 / RTT`（真实 PING/PONG）——均为 ESP 真实 NVS/会话数据（`ctrl_real_02_dashboard.png`） |
| 真实 `wifi_scan` | 进入配网页自动下发 `wifi_scan`；约 5 s 后列出真实 2.4G 热点：`LabNet-2.4 -22 dBm`、`Neighbor-AP-A -46 dBm`、`Neighbor-AP-B -66 dBm`、`Neighbor-AP-C -68 dBm` …（`ctrl_real_03_wifi_scan.png`） |
| 真实 `wifi_connect` | 选 `LabNet-2.4` → 抽屉输入 `test-pass-1234`（IME Done 提交）→ ESP 保存 NVS 并 `wifi_apply` 重新关联/DHCP → 抽屉显示 **配网成功**（SSID `LabNet-2.4`、IP `192.168.2.244`、信号 `-22 dBm`）（`ctrl_real_05_wifi_success.png`）；随后 ESP 自动重连活动主机 `[1] PC-Target`（ChaCha20 加密） |
| 真实主机发现/配对 | 主机发现与配对 Tab 列出 NVS 中 2 台已配对主机（`BKL-AL20`、`PC-Target`）；对 `PC-Target` 点「重新配对」→ 粘贴/输入 `wifihid://192.168.2.204:37650/?psk=…&bus=virtual&enc=1` → 解析预览 → 「配对并连接」→ ESP `host_pair` 更新槽位 1 PSK → `host_connect`；PC 目标日志：`client 192.168.2.244:xxxxx connected` → `authenticated (HMAC-SHA256, 32-byte PSK)` → `switched to encrypted transport (ChaCha20-Poly1305)` → `DEV_CONFIG keyboard=on mouse=on`；App 行内状态变为「在线 / 切换」（`ctrl_real_06_hosts_scan.png`） |
| 真实 `use` 切换 | 点击「切换」→ ESP 释放旧活动主机键鼠并 `wh_hosts_use(1)` + `save_hosts` → `host_status switched`；App 显示 **PC-Target 在线 · 活动中**，实时 RTT **20 ms**（另一次观测 50 ms），`输入已指向此主机`（`ctrl_real_07_host_connected_switched.png`）；ESP 重启后 NVS 中 active=1 自动重连 PC 目标成功 |
| 真实 `kbd_scan` | 键盘页「开始扫描」→ ESP `wh_ble_scan_bounded(5)` 扫到 **21 台** BLE 广播设备并逐条推送 `kbd_scan_item` + `kbd_scan_done`；页面恢复「开始扫描」按钮并可滚动查看全部 21 项；**B.O.W**（当时广播地址 `DD:77:54:C6:6D:33`）被正确标记为 **HID 输入设备**并显示「连接」按钮（`ctrl_real_08_kbd_scan.png`） |

### 9.3 真实联调中发现并修复的问题

| # | 现象 | 根因 | 修复 |
|---|---|---|---|
| 1 | App 连接后一直显示空 S1、收不到任何 Notify | ① App 在 `writeDescriptor(CCCD)` 后立即 `requestMtu()`，Android 同一时刻只允许一个 GATT 操作，MTU 请求被丢弃；② ESP 侧 `esp_ble_gatts_send_indicate()` 在 GATT 操作后返回 `ESP_FAIL`（Bluedroid `L2CA_CheckIsCongest` 瞬时拥塞），原实现只重试 1 次即丢帧 | App：`onDescriptorWrite` 后再 `requestMtu(247)`，`onMtuChanged` 或 800 ms 兜底后进入 Connected（`RealBleTransport.kt`）；ESP：TX 任务对每片 Notify 最多重试 2 s（10 ms 间隔），队列满等待 1.5 s，不因瞬时拥塞丢帧（`wh_gatts.c`） |
| 2 | 真实 `kbd_scan` 结果推送极慢、`kbd_scan_done` 丢失、App 一直「扫描中」 | ① PC-Target 在线时 RTT 每 250 ms 抖动导致 800 B 的 `state` 快照被反复推送（串口日志：`frame len=829 sent in 1681ms retries=84` 等），TX 队列（深度 8）被状态事件占满，后续 `kbd_scan_item/done` 被丢弃；② TX 队列满时 `wh_gatts_send_frame` 立即返回 -1 | ESP：快照对比排除 `uptime/free_heap/rtt_ms`，RTT 仅在 ≥4 s 且变化 ≥10 ms 时补发状态；队列深度 24 + 1.5 s 反压；实测修复后 21 台设备扫描结果与 `kbd_scan_done` 约 9 s 内完整到达 |
| 3 | 一旦 ESP 作为 GATTC 连接 BLE 键盘，手机控制通道失效 | Bluedroid 对 GATTC 发起的链路（`link_role=0`，ESP 为主设备）也会触发 `ESP_GATTS_CONNECT_EVT`（日志出现 `conn_id=1, bda=dd:77:54:c6:6d:33`），原代码覆盖了控制终端的 `conn_id`/`notify_on` | `wh_gatts.c` 只接受 `link_role=1`（slave）且尚未占用时的连接；`ESP_GATTS_DISCONNECT_EVT` 仅在 `conn_id == s_conn_id` 时清理并重启广播 |
| 4 | 真实扫描中 `B.O.W` 被标为「非 HID / 不支持」无法点击连接 | ESP-IDF 5.4 的 `esp_hid_usage_from_appearance()` 恒返回 `GENERIC`，固件原判断 `r->usage == KEYBOARD/MOUSE` 永远为假 | 固件改用 BLE `appearance` 的 HID 类别（`0x03C0–0x03CF`）判定 `is_hid`（`bt_scan_slot_t` 增加 `rssi/is_hid`） |
| 5 | ESP 重启/重连后，键盘页保留旧候选与「扫描中」状态 | App 断线清理未重置扫描结果 | App `clearTransientOnLinkDown()` 清空 `kbdCandidates` 并复位 `kbdScanDone` |

> 说明：`sdkconfig.defaults` 的注释最初含一个非 ASCII 破折号，重新生成 sdkconfig 时 kconfgen 在 GBK locale 下报 `UnicodeDecodeError`；已改为纯 ASCII 注释。

### 9.4 真实模式下的边界 / 未完成项

1. **B.O.W 需在配对模式才能 attach**：真实 `kbd_scan` 能发现并正确标记 B.O.W；本次尝试在 B.O.W 未重新进入配对模式时点击「连接」，ESP GATTC `esp_hidh_dev_open` 未返回，10 s 时控制层上报 `kbd_status failed(timeout)`，15 s 时既有 `bt_open` 看门狗重启设备（Phase 7 既有保护，App 随后自动重连并恢复状态）。真实 BLE 键盘从控制 App 连接成功（S2→S3）需先长按 BOW 配对键使其进入配对模式，再在 App 中扫描并连接——留待下一轮物理按键配合复测；该路径的 HID 数据转发在 Phase 7 已通过串口验证。
2. **手机侧 host（BKL-AL20 桥接服务）**：真实联调时宿主 App 的 Shizuku 桥接服务未运行，故 ESP 对槽位 0（192.168.2.125:37650）一直是 `connect(): Connection reset by peer` 离线；真实加密主机链路由 PC 目标（`Serve` + ChaCha20-Poly1305 + HMAC-SHA256 鉴权）完整验证。
3. **控制通道安全**：当前为无配对/无加密的 GATT（Just Works 语义），未启用 LE Secure Connections；协议/固件升级路径见 `control-gatt.md` §6。
4. **真实模式 `host_scan` 发现**：PC 目标 `serve` 运行期间已发起真实 `host_scan`；由于 PC-Target 已在主机表内（同 `192.168.2.204:37650`），列表去重后仍显示 2 台已配对主机，未能在 UI 上单独区分「本次 UDP 应答」与既有记录；UDP 37652 应答链路本身已在 Phase 7 验证，本轮通过真实 `host_pair` + `host_connect` 连接成功反向确认地址/端口可达。
5. **电池电量**：真实键盘的 HID Battery 上报未接入，快照中 `battery` 为 `null`（界面显示「未上报」）。
6. **MTU / 分片**：真实链路协商到 MTU 247（244 B/片），`kbd_scan` 21 条事件与大快照均已通过分片/重组验证；`FrameAssembler` 对真实 BLE 通知链路的字节流重组与模拟器共用同一实现。

### 9.5 真实 BLE 截图（`tools/verify/.runtime/`）

| 文件 | 内容 |
|---|---|
| `ctrl_real_01_scan.png` | 真实 BLE 扫描连接页：扫到 `wifihid-ctrl-<MAC4>`（ID <MAC4> · 02:00:00:00:00:01 · -50 dBm · 权限已授权） |
| `ctrl_real_02_dashboard.png` | 真实设备 Dashboard S2：Wi-Fi `LabNet-2.4 / 192.168.2.244 / -23 dBm`、活动主机 `PC-Target`、已配对 2 台 |
| `ctrl_real_03_wifi_scan.png` | 真实 2.4G 热点扫描结果（`LabNet-2.4 -22 dBm`、`Neighbor-AP-A`、`Neighbor-AP-B`、`Neighbor-AP-C` 等） |
| `ctrl_real_05_wifi_success.png` | 真实 `wifi_connect` 成功：SSID `LabNet-2.4`、IP `192.168.2.244`、信号 `-22 dBm` |
| `ctrl_real_06_hosts_scan.png` | 主机发现与配对 Tab（真实 NVS 主机表：BKL-AL20、PC-Target） |
| `ctrl_real_07_host_connected_switched.png` | 真实 `host_connect` + `use` 后：`PC-Target` 在线·活动中、`ChaCha20`、`20 ms`、输入已指向此主机 |
| `ctrl_real_08_kbd_scan.png` | 真实 `kbd_scan` 的 21 台 BLE 设备列表（B.O.W 标记为 HID 输入设备，其余非 HID 置灰） |
