# 07. Phase B 实现证据（2026-12-26）

> 仅本地提交，未 push。构建使用工作区外的便携 JDK：
> `D:\Project\CodingMe\.jdk17\jdk-17.0.21.1+2`（不进入仓库）。

## 1. 已完成（P0）

| 项 | 实现 | 证据 |
| --- | --- | --- |
| v2 Tokens / Theme | `Color.kt` 新增 `ActionOrange #B84B00`、`IndicatorOrange #C45100`、v2 中性/语义色；`Theme.kt` 白色主按钮改用 `ActionOrange`，提供深色方案与 6/8/12/16 圆角 | `design/tools/check_tokens.py`：**all design token checks passed** |
| Tokens 源同步 | `design/tokens.json` 升级到 v2；Bridge `Theme.kt` 的深色 pageBg/surface/border 同步 | 同上 |
| 统一状态模型 | `model/BreezeUiState.kt`：ControlLink / Network / Input / Target / Active / Availability + `DataFreshness.Stale` + `toBreezeUiState()` + `validateSimulatorState()` | `BreezeUiStateTest` 6/6 |
| 首页重构 | `DashboardScreen` 去掉 S1/S3 Hero；首次设置清单 / 日常控制（活动目标 + 快速切换 + 紧凑链路 + 详情入口）；BLE 断开显示「控制连接断开 · 最近状态」并禁用切换 | 源码 + 构建；真机截图 **BLOCKED**（见下） |
| 主机图标 | `HostsScreen` 移除按主机名猜测 OS，统一 `Devices` 通用图标 | 源码 |
| 主机详情 | 主机列表仅保留状态与动作；地址/总线/加密/RTT/配对/错误下沉到「详情」对话框（通用图标，不猜 OS） | 源码 + 构建 |
| 深色主题迁移 | 新增 `BreezeColors`/`BreezeTheme.colors`；全部控制端页面（Dashboard/Hosts/Keyboard/Wifi/Scan/Settings/QuickSwitch/Firmware/Common）改用自适应 token；`WifiHidControlTheme` 跟随系统深浅色，`MainActivity` 取消强制浅色系统栏 | 源码 + `BreezeColorsTest` 2/2 |
| 语音/文案安全 | 文字输入卡显示锁定目标「发送至 X（锁定）」；图标/进度由 `BrandOrange` 改 `ActionOrange/IndicatorOrange` | 源码 |
| 输入页顺序 | 物理键盘状态/扫描移到页面首位，远程文字作为次级工具下沉；主机 RTT 徽章改为石墨字 + 柔橙底（白字橙底不再使用） | 源码 |
| Bridge 凭据遮盖 | 配对卡默认显示 `PSK •••• … 后四位`，不再展示完整 URI/PSK；复制按钮复制完整 URI 并 Toast「含敏感密钥」 | 源码 + `:app:compileDebugKotlin` |
| Windows 配对窗 | 窗口限制在工作区 85% 高度并居中（150%/200% 与小屏不越界）；点击复制后 2 秒内联「已复制配对信息（含敏感密钥）」 | 源码 + 窗口 Rect 实测 |

## 2. 构建与测试（本机实际输出）

```text
gradlew :control:testDebugUnitTest :control:assembleRelease :app:compileDebugKotlin
BUILD SUCCESSFUL
BreezeColorsTest:      tests=2  failures=0   (light/dark WCAG contrast)
BreezeUiStateTest:     tests=6  failures=0
ControlProtocolTest:   tests=27 failures=0
QuickSwitchLayoutTest: tests=6  failures=0
control-release.apk: 4,340,068 bytes

cargo test
67 passed (lib) + 2 + 1 integration, 0 failed
cargo build --release: Finished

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

## 4. 未完成 / BLOCKED

| 项 | 状态 | 原因 |
| --- | --- | --- |
| Android 真机安装、360×720dp/1.3x 截图、首次设置/陈旧态实测 | **BLOCKED** | `adb` 设备 `farmer-3:5555` 已离线（TCP 5555 不通），需用户在手机重新开启无线调试/USB 调试 |
| Wi-Fi 错误密码真机复测 | BLOCKED | 需同一手机与可控 AP；代码中失败分支已用 `StepState.Error`（无 spinner），`started=false` 后保留密码 |
| 深色主题实机 | **BLOCKED** | 主题已跟随系统并完成全页面 token 迁移；`BreezeColorsTest` 验证浅/深对比度；因 ADB 离线无法截取深色实机图 |
| 主机详情/低频信息下沉 | 完成 | 列表只保留状态/动作；地址/总线/加密/RTT/配对/错误进入「详情」对话框 |
| 输入页机型引导折叠、配对草稿保护 | 未完成 | Phase C |
| Linux 托盘 / Windows 多 DPI 截图 / OTA 离线态 | BLOCKED/未完成 | 需授权桌面/隔离设备；Phase C |

## 5. 变更文件

```text
android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Color.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Theme.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/components/Common.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/DashboardScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/HostsScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/ui/screens/KeyboardScreen.kt
android/control/src/main/java/com/codingme/wifihid/control/model/BreezeUiState.kt
android/control/src/main/java/com/codingme/wifihid/control/model/DeviceState.kt
android/control/src/main/java/com/codingme/wifihid/control/vm/ControlViewModel.kt
android/control/src/test/java/com/codingme/wifihid/control/BreezeUiStateTest.kt
android/app/src/main/java/com/codingme/wifihid/ui/Theme.kt
android/app/src/main/java/com/codingme/wifihid/ui/ControlScreen.kt
sender/src/target/win_tray.rs
design/tokens.json
docs/ui_v2/**
```

## 6. 下一步

1. 恢复 Android ADB（用户操作）后：安装 `control-release.apk`，在 360×720dp/1.3x 下截图首页（日常/陈旧/首次设置）。
2. Phase C：主机详情下沉、输入/配对细节、Bridge 状态重排、深色迁移、Linux/Windows 桌面验收、OTA 离线态。
