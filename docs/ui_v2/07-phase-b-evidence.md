# 07. Phase B 实现证据（2026-12-26）

> 仅本地提交，未 push。构建使用工作区外的便携 JDK：
> `D:\Project\CodingMe\.jdk17\jdk-17.0.21.1+2`（不进入仓库）。

## 1. 已完成（P0）

| 项 | 实现 | 证据 |
| --- | --- | --- |
| v2 Tokens / Theme | `Color.kt` 新增 `ActionOrange #B84B00`、`IndicatorOrange #C45100`、v2 中性/语义色；`Theme.kt` 白色主按钮改用 `ActionOrange`，提供深色方案与 6/8/12/16 圆角 | `design/tools/check_tokens.py`：**all design token checks passed** |
| Tokens 源同步 | `design/tokens.json` 升级到 v2；Bridge `Theme.kt` 的深色 pageBg/surface/border 同步 | 同上 |
| 统一状态模型 | `model/BreezeUiState.kt`：ControlLink / Network / Input / Target / Active / Availability + `DataFreshness.Stale` + `toBreezeUiState()` + `validateSimulatorState()` | `BreezeUiStateTest` 6/6 |
| 首页重构 | `DashboardScreen` 去掉 S1/S3 Hero；首次设置清单 / 日常控制（活动目标 + 快速切换 + 紧凑链路 + 详情入口）；BLE 断开显示「控制连接断开 · 最近状态」并禁用切换 | 源码 + 构建 + `evidence/360dp-*.png` |
| 主机图标 | `HostsScreen` 移除按主机名猜测 OS，统一 `Devices` 通用图标 | 源码 |
| 主机详情 | 主机列表仅保留状态与动作；地址/总线/加密/RTT/配对/错误下沉到「详情」对话框（通用图标，不猜 OS） | 源码 + 构建 |
| 主机发现与配对 | 主机 Tab：`host_scan` 去重列表 + 「扫描局域网」+「扫码 / 粘贴 URI · 手动 PSK」；`HostUri` 解析 host/port/psk/bus/enc/name | 源码 + `ControlProtocolTest` 27/27（含 HostUri） |
| 深色主题迁移 | 新增 `BreezeColors`/`BreezeTheme.colors`；全部控制端页面（Dashboard/Hosts/Keyboard/Wifi/Scan/Settings/QuickSwitch/Firmware/Common）改用自适应 token；`WifiHidControlTheme` 跟随系统深浅色，`MainActivity` 取消强制浅色系统栏 | 源码 + `BreezeColorsTest` 2/2 |
| 语音/文案安全 | 文字输入卡显示锁定目标「发送至 X（锁定）」；图标/进度由 `BrandOrange` 改 `ActionOrange/IndicatorOrange` | 源码 |
| 输入页顺序 | 物理键盘状态/扫描移到页面首位，远程文字作为次级工具下沉；主机 RTT 徽章改为石墨字 + 柔橙底（白字橙底不再使用）；未连接时的机型配对步骤默认折叠，保留「查看配对步骤」 | 源码 |
| Bridge 凭据遮盖 | 配对卡默认显示 `PSK •••• … 后四位`，不再展示完整 URI/PSK；复制按钮复制完整 URI 并 Toast「含敏感密钥」 | 源码 + `:app:compileDebugKotlin` |
| Bridge 状态重排 | `接收服务` 主卡（运行状态 / 监听地址 / 当前客户端 / 48dp 启动停止）→ 条件出现 `Shizuku 恢复`（打开 Shizuku / 重新授权 / 排查步骤 / 环境自检）→ 配对二维码 → 可折叠 `高级设置` → 可折叠 `诊断`（复制脱敏诊断 / 环境自检）→ 统计 | 源码 + `:app:compileDebugKotlin` |
| Bridge 对比度 | 浅色主行动改为 `#B84B00`：白字 5.19:1；停止键白字 `#B91C1C` 6.47:1；深色 `#FF9F2A`/石墨 8.09:1；危险底 `#FCA5A5`/`#450A0A` 8.51:1 | 源码计算 |
| 配对草稿保护 | 配对弹窗：IME `imePadding()`；返回/下滑关闭时若已输入 URI/PSK/主机信息，先弹「放弃配对草稿？」确认，避免误丢粘贴内容 | 源码 + 构建 |
| 脱敏诊断复制 | 设置页「复制脱敏诊断」输出设备固件/分区/链路/主机数/OTA 状态等，不含 MAC / IP / PSK / 主机地址 | 源码 + 构建 |
| 离线 OTA | `OtaInfo.offlineInProgress(connected)`：BLE 在下载/校验/重启/自检阶段断开时显示「设备正在离线升级」，隐藏缓存百分比与进度条（无假进度），重连后读取结果 | `OfflineOtaTest` 3/3 + 构建 |
| Windows 配对窗 | 窗口限制在工作区 85% 高度并居中（150%/200% 与小屏不越界）；点击复制后 2 秒内联「已复制配对信息（含敏感密钥）」 | 源码 + 窗口 Rect 实测 |
| Windows 托盘 4 态 | `TrayIconState` 四态徽标：未监听(灰) / 等待配对(橙) / 已配对待连接(琥珀) / 已连接(绿)；菜单标题与 tooltip 同步四态文案 | 源码 + `icon` 单测 + `cargo test` |
| Windows QR 键盘 | QR 窗口取得焦点；Esc 关闭；Tab 在「复制 / 关闭」间切换；空格或回车执行当前动作；单击窗口仍复制并显示 2 秒反馈 | `win_tray` 单测 1/1 |
| 上一台/下一台跳过离线 | 快速面板 `quickSwitchNeighbor` 只返回 `connected` 邻居；固件 `edge_switch_host` 只选 `g_conns[i].connected`，没有在线邻居时停留原主机 | `QuickSwitchLayoutTest` 7/7（新增离线跳过用例）+ 源码核对 |

## 2. 构建与测试（本机实际输出）

```text
gradlew :control:testDebugUnitTest :control:assembleRelease :app:compileDebugKotlin
BUILD SUCCESSFUL
BreezeColorsTest:      tests=2  failures=0   (light/dark WCAG contrast)
BreezeUiStateTest:     tests=6  failures=0
ControlProtocolTest:   tests=27 failures=0
OfflineOtaTest:        tests=3  failures=0   (no fake progress on BLE drop)
QuickSwitchLayoutTest: tests=7  failures=0
control-release.apk: 4,340,068 bytes

cargo test
69 passed (lib) + 2 + 1 integration, 0 failed
  (incl. icon 4-state badge + QR keyboard shortcut unit tests)
cargo build --release: Finished (temp target dir; the live target exe is locked)

python design/tools/check_tokens.py
all design token checks passed
```

## 3. Windows 配对窗口实测（DPI 200% 逻辑坐标）

```text
qr_rect=480,100 480x700   # PowerShell DPI-unaware: 物理 960x1400
work=0,0 1440x900         # 逻辑 2880x1800，85% = 1530 > 1400
fits_85pct=True inside=True
clipboard=wifihid://192.168.2.204:37650/?psk=...   # 点击 QR 窗口后复制成功
```

## 4. Android 真机 UI 截图（farmer-2 · 演示模式）

设备：OnePlus Ace 2（PHK110），Android 16，物理 1240×2772 @560dpi。
临时 `wm size 1260x2520`（精确 360×720dp），系统 `font_scale` 分别 1.0 / 1.3，浅色/深色各一组；
截图后已恢复 `wm size reset`、`font_scale 1.0`，`com.oplus.appdetail` 已重新启用。

| 场景 | 文件 |
| --- | --- |
| 360×720dp · 深色 · 首次设置（1.0） | `docs/ui_v2/evidence/360dp-dark-setup.png` |
| 360×720dp · 深色 · 日常控制（1.0） | `docs/ui_v2/evidence/360dp-dark-daily.png` |
| 360×720dp · 浅色 · 日常控制（1.0） | `docs/ui_v2/evidence/360dp-light-daily.png` |
| 360×720dp · 1.3x · 深色 · 首次设置 | `docs/ui_v2/evidence/360dp-13x-dark-setup.png` |
| 360×720dp · 1.3x · 深色 · 日常控制 | `docs/ui_v2/evidence/360dp-13x-dark-daily.png` |
| 360×720dp · 1.3x · 深色 · 陈旧态 | `docs/ui_v2/evidence/360dp-13x-dark-stale.png` |
| 360×720dp · 1.3x · 浅色 · 日常控制 | `docs/ui_v2/evidence/360dp-13x-light-daily.png` |

说明：

- 截图中的 `wifihid-ctrl-A720/3F1C`、`Studio-PC/Office-PC`、`LabNet-2.4` 均为内置演示模拟器数据，
  不连接真实 ESP/BLE；真实硬件行为仍未验证。
- 1.3x 验收中修复：扫描卡片设备名改为全宽两行、链路条 SSID 单行省略、SetupRow 详情允许两行、
  Stale 时快速切换文案改为「在线 · 重连后可切换」（不再暗示可点击）。
- 安装过程：OPPO `com.oplus.appdetail` 对未知来源安装弹出 `InstallGuideActivity` + 滑块验证；
  自动化验收时临时 `pm disable-user --user 0 com.oplus.appdetail`，`pm install -r` 成功后立即
  `pm enable com.oplus.appdetail`。没有关闭系统安全设置，禁用状态未保留。
- 底部浮层导航会覆盖页面底部滚动内容；截图中的首屏核心信息（活动目标、快速切换、链路）完整可见，
  更下方的卡片可滚动查看。

## 5. 未完成 / BLOCKED

| 项 | 状态 | 原因 |
| --- | --- | --- |
| 真实 ESP/BLE 硬件与真实 Wi-Fi 错误密码 | **BLOCKED** | 本轮截图使用 farmer-2 + 内置演示模拟器；真实 ESP/BLE 与可控 AP 尚需硬件/授权 |
| Wi-Fi 错误密码真机复测 | **BLOCKED** | 演示模式已验证成功配网；真实错误密码需可控 AP 与真实 ESP |
| 深色/浅色实机 | 完成 | farmer-2 已截取 1.0/1.3x 浅深色；`BreezeColorsTest` 2/2 |
| 主机详情/低频信息下沉 | 完成 | 列表只保留状态/动作；地址/总线/加密/RTT/配对/错误进入「详情」对话框 |
| 配对草稿保护 | 完成 | 返回/下滑关闭前确认是否放弃已输入的 URI/PSK；IME 已 `imePadding()` |
| 离线 OTA 状态 | 完成 | 断链后只显示离线升级提示与最近阶段，不显示缓存百分比；`OfflineOtaTest` 3/3 |
| 输入页机型引导折叠 | 完成 | 未连接时的配对步骤默认折叠，保留「查看配对步骤 / 收起步骤」 |
| Windows 托盘键盘 / 多 DPI 实机 | **BLOCKED** | 四态图标与 QR 键盘逻辑已单测；真实按键事件、100/150/200% 截图需授权桌面会话；运行中的 target 进程锁定 release exe |
| Linux 托盘 | **BLOCKED** | 需授权 Linux 桌面会话；Symbolic 图标与 StatusNotifierItem 只能在真实会话验收 |

## 6. 变更文件

```text
android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Color.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Theme.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/components/Common.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/DashboardScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/HostsScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/KeyboardScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/ScanScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/model/BreezeUiState.kt
android/control/src/main/java/com/codingme/wifihid/control/model/DeviceState.kt
android/control/src/main/java/com/codingme/wifihid/control/model/QuickSwitch.kt
android/control/src/main/java/com/codingme/wifihid/control/vm/ControlViewModel.kt
android/control/src/test/java/com/codingme/wifihid/control/BreezeUiStateTest.kt
android/control/src/test/java/com/codingme/wifihid/control/BreezeColorsTest.kt
android/control/src/test/java/com/codingme/wifihid/control/OfflineOtaTest.kt
android/control/src/test/java/com/codingme/wifihid/control/QuickSwitchLayoutTest.kt
android/app/src/main/java/com/codingme/wifihid/ui/Theme.kt
android/app/src/main/java/com/codingme/wifihid/ui/ControlScreen.kt
sender/src/target/icon.rs
sender/src/target/mod.rs
sender/src/target/win_tray.rs
esp/src/wh_esp_main.c
design/tokens.json
docs/ui_v2/**
```

## 7. 下一步

1. 真实硬件：连接 farmer-1/3/4 或 ESP32-C3，用真实 BLE/Wi-Fi 复测错误密码、主机详情、离线 OTA、配对草稿与陈旧态。
2. 桌面端：Bridge 实机布局核对、Windows 托盘键盘/四态实机验收、Linux 托盘 / Windows 多 DPI 桌面验收。
3. 未完成的真实硬件/桌面项保持 `BLOCKED`，不伪造结果。
