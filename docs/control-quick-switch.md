# 控制终端：横屏快速切换面板（0.2.0）

面向「几台主机来回切换」的横屏控制面板。目标是把 ESP32-C3 的已配对主机表变成一张
可滑动的“控制台”，为后续「按布局 + 鼠标贴边直接切换」打基础。

## 1. 入口

| 入口 | 位置 |
| --- | --- |
| 首页快速切换区 | 「快速切换」标题右侧的 **全屏面板** 图标 |
| 主机页 | 「主机 → 切换与管理」顶部的 **打开横屏快速切换面板** 按钮 |

点击后进入横屏（`SCREEN_ORIENTATION_LANDSCAPE`），返回/关闭后自动恢复竖屏。

## 2. 两种布局

| 模式 | 交互 | 说明 |
| --- | --- | --- |
| **单屏**（默认） | 左右滑动，一台机器一页；底部 01/02/03 指示器可点按跳转；卡片内「切换到这里」 | 适合 2–8 台，滑动预览相邻机器 |
| **左右布局** | 所有机器按主机表顺序从左到右并排；点击卡片或按钮立即切换 | 两张完整卡片 + 第三张露出边，横向滚动；这是后续贴边切换的空间模型 |
| **上一台 / 下一台** | 底部两个胶囊按钮，直接对活动主机的左右邻居执行 `use`；到达第一/最后一台时禁用 | 与贴边切换共用 `quickSwitchNeighbor`，不经过滑动 |

两种模式共享同一个排序：`index` 升序的已配对主机（`quickSwitchHosts`）。卡片显示：

- 槽位号 01/02/…、主机名、`host:port`；
- 状态 pill：当前活动 / 在线 / 离线 / 认证失败；
- 加密/明文、RTT；切换中显示 `切换中…` 进度；
- 当前活动卡片橙色描边 + 脉冲点；离线卡片给「离线 · 重连并切换」，
  认证失败卡片给「认证失败 · 重新配对」。

布局选择写入 `SharedPreferences`（`quick_switch` / `mode`），下次打开保持。

![左右布局](assets/control-quick-switch-row.png)

![单屏滑动](assets/control-quick-switch-slide.png)

截图来自 `farmer-3` 演示模式（Studio-PC / Office-PC / Media-PC 为模拟主机）。

## 3. 切换路径

面板不发明新的传输：点击卡片最终调用与首页/主机页相同的
`ControlViewModel.useHost(index)` → ESP `use` 命令。因此：

- 离线主机仍弹出既有「目标离线 · 重连并切换」确认框；
- 认证失败仍走「去重新配对」；
- 主机表为空时展示空状态并跳到「发现与配对」；
- 控制 BLE 链路断开时，面板顶部显示「控制链路断开」pill（不再叠加全局横幅）。

## 4. 横屏与生命周期

- `MainActivity` 默认竖屏（manifest `screenOrientation="portrait"`）。
- `ControlApp` 在路由进入 `quick-switch` 时设置 `requestedOrientation = LANDSCAPE`，
  离开时恢复 `PORTRAIT`；`DisposableEffect` 在页面销毁时兜底恢复。
- manifest 增加 `configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden"`，
  旋转不重建 Activity，BLE 控制链路和 ViewModel 不中断，面板状态保持。
- 面板不显示底部四个 Tab（`showChrome=false`），使用 `WindowInsets.safeDrawing`
  处理刘海/挖孔安全区。

## 5. 与「鼠标贴边切换」共用的模型

`model/QuickSwitch.kt`：

```kotlin
fun quickSwitchHosts(hosts: List<HostEntry>): List<HostEntry>   // index 升序、仅已配对
fun quickSwitchInitialPage(hosts): Int                          // 活动主机所在页
fun quickSwitchNeighbor(hosts, currentIndex, step): HostEntry?  // 左右相邻，边界返回 null
fun quickSwitchSlotLabel(position): String                      // 01/02/…
```

贴边切换已经由 PC 目标端实现（`sender/src/target/edge.rs`：鼠标到达虚拟桌面左右边缘后，
用主机 PSK 签名的 UDP 37653 意图通知 ESP，详见
[`docs/target-to-esp.md`](target-to-esp.md)），不需要 App 参与，也不需要新的 GATT 命令。
它与本面板共用同一份相邻关系：按 `index` 升序、跳过离线槽位、到边界不循环；因此
面板底部的「上一台 / 下一台」和贴边手势不会维护第二套主机顺序。

**分区切换（2026-12-25 新增）**：虚拟桌面按**在线主机数**均分成竖区（`index` 升序，离线
主机不占区），光标停在相邻分界处约 0.5 s（距分界 ≤2 个归一化单位、停稳 ≥350 ms）即切到
该区主机；快速划过分界不会切换。实现方式、采样频率与安全门槛见
[`docs/target-to-esp.md`](target-to-esp.md) §4.2。托盘菜单的「贴边/分区切换」勾选项同时
控制两种触发。

### 5.1 主机顺序与调整

面板、贴边、分区都按**主机表槽位号 `index` 升序**。槽位由 ESP 在发现/配对时分配（最小空闲
槽），可在「主机 → 切换与管理」底部的「主机顺序 · 贴边/分区」用上移/下移调整：

- 每次点击发送 GATT `host_swap`（`from` / `to`），与相邻主机交换槽位；
- ESP 同时交换表项、TCP 会话、认证/错误状态、RTT 节流和重放时间戳，`active` 跟随原主机，
  因此换位不会改变当前注入目标；
- 回复携带最新 snapshot，App 直接刷新列表；贴边、分区和面板自动使用新顺序；
- 离线主机也留在顺序列表里，但贴边/分区切换会跳过它。

槽位号在 NVS 持久化；删除主机后该槽位空闲，新配对的机器会占用最小空闲槽。

在「左右布局」里还可以**长按卡片拖动**：按住约 0.35 s 后左右拖，松手与目标卡片交换槽位；
提示行显示「长按卡片拖动 · 松手与目标卡片交换顺序」。拖拽同样走 `host_swap`，快切面板、
贴边和分区立即跟随。单屏模式请用主机管理页的顺序列表。

多显示器上下/异形布局可在后续把 `step` 扩展为方向枚举，并在 `QuickSwitch.kt` 内
增加二维坐标；当前实现保持左右一维，避免提前引入未验证的布局协议。

## 6. 验证

```bash
cd android
./gradlew :control:testDebugUnitTest :control:assembleRelease
```

- 新增 `QuickSwitchLayoutTest` 6 项：模式 wire 解析/回退、主机过滤排序、活动页选择、
  左右邻居与边界、单主机无邻居、槽位标签；
- `:control:testDebugUnitTest` 21 项（15 项既有协议测试 + 6 项新布局测试）全部通过；
- `:control:assembleRelease` R8 构建成功（约 4.24 MB），新路由/图标未被裁剪；
- 真机 `farmer-3`（HUAWEI BKL-AL20，Android 10 / EMUI 10）安装最终 0.2.0（2026-12-24 09:55）：
  首页/主机页入口可见，面板强制横屏；单屏滑动、左右布局、指示器跳转、活动高亮均正常；
  在左右布局点击 Office-PC 的「切换到这里」后，ESP 主机状态变为 `活动 02 / 3`，返回首页
  后活动主机同步为 Office-PC；返回键恢复竖屏（1080×2280），BLE 控制链路未重建。
- 「上一台/下一台」真机测试：活动 01 时点「下一台」→ `活动 02 / 3`（Office-PC 变为活动），
  点「上一台」→ 回到 `活动 01 / 3`；01 时「上一台」为禁用态，符合边界行为。
- 截图（演示模式，三台模拟主机）：
  [`assets/control-quick-switch-row.png`](assets/control-quick-switch-row.png)、
  [`assets/control-quick-switch-slide.png`](assets/control-quick-switch-slide.png)。
- PC 目标端贴边切换（Windows，默认开启）在 2026-12-25 复测：右边缘触发后 ESP 活动主机
  切到下一台在线主机（`accepted=2`），托盘「贴边切换」取消勾选后同一手势不再切换，
  重新勾选恢复；细节见 [`docs/target-to-esp.md`](target-to-esp.md) §6。
- PC 目标端分区切换在 2026-12-25 真机验证：2 台在线主机、分界在 50%；停在 x=1445 约
  0.5 s 切到 `[3]`，反向 `pos=127` 切回 `[1]`；`zone=4, samples=25, rejected=0`。
- 主机顺序（2026-12-25，firmware 0.10.0）：GATT `host_swap {from:1,to:2}` 后
  `active_host=2`，`[1]` 变为离线 PC、`[2]` 为活动 LIPO-DEV-MAC，目标端 TCP 会话与 RTT
  保持（`rtt_ms=5`）；再 `{from:2,to:1}` swap 回，`active=1`、会话继续。
- App control 0.5.0（farmer-3）真机：「切换与管理」底部「主机顺序 · 贴边/分区」显示
  `01 LIPO-DEV-MAC / 02 PC`；对 02 点「上移」后变为 `01 PC / 02 LIPO-DEV-MAC（活动）`，
  ESP `list` 同步变为 `[1] PC`（离线）/ `[2]* LIPO`（在线），目标端会话保持；再点一次恢复。
- 顺序持久化：交换后 `device_reboot`，重启后 `list` 仍为 `[1] PC` / `[2]* LIPO`，
  再 swap 回 `[1]* LIPO` / `[2] PC`。
- 「左右布局」长按拖拽（control 0.5.0，farmer-3）：提示行可见；从 01 拖到 02（右移）后
  列表变为 `01 PC / 02 LIPO-DEV-MAC（活动）`，ESP `[1] PC` / `[2]* LIPO`；反向拖回恢复
  `[1]* LIPO` / `[2] PC`。拖拽复用同一个 `host_swap`。

### 已知限制

- 主机表上限仍是 ESP 的 8 个槽位；
- Android 16 大屏设备可能忽略应用的方向请求（面板仍可用，只是不强制横屏）；
- 贴边切换只覆盖 Windows 目标端和**虚拟桌面最外侧**左右边缘；多显示器内部边界、上下方向
  和 Linux 目标端仍走托盘菜单；切换要求最近 1.5 s 内有 ESP 输入，并有 800 ms 冷却；
- 分区是**等宽竖区**，按在线主机数划分，不跟随显示器的物理排布；停在分界约 0.5 s 才切换，
  快速划过不会切换；N<2 时不分区。

## 7. 改动文件

| 文件 | 作用 |
| --- | --- |
| `model/QuickSwitch.kt` | 模式、持久化 key、排序/初始页/相邻关系等纯函数 |
| `ui/screens/QuickSwitchScreen.kt` | 横屏面板（Header + Pager/Row + 卡片 + Footer） |
| `ui/ControlApp.kt` | `quick-switch` 路由、方向切换、入口接线 |
| `ui/screens/DashboardScreen.kt` | 首页「全屏面板」入口 |
| `ui/screens/HostsScreen.kt` | 主机页「打开横屏快速切换面板」入口 |
| `AndroidManifest.xml` | `configChanges`（旋转不重建 Activity） |
| `ble/MockEspTransport.kt` | 演示模式种子 3 台主机（Studio/Office/Media-PC），便于离线演示 |
| `test/.../QuickSwitchLayoutTest.kt` | 6 项布局逻辑单测 |
| `build.gradle.kts` | 控制终端 0.1.0 → 0.2.0（versionCode 2） |
