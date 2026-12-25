# 02. 统一连接状态模型（6 维正交）

## 1. 设计红线

- 禁止继续用单一 `MainState`（S1/S1 变体/S2/S3）推导整页能力；`MainState` 仅保留为兼容字段，
  新 UI 不消费它。
- 单一事实来源：首页、网络、输入、主机、快速切换、设置、Bridge 与桌面端共享同一派生结论。
- 管理 BLE 断开 **不等于** 键鼠转发停止；有最近快照时显示 `控制连接断开 · 最近状态`，
  不把已知在线目标改写成「离线」，也不继续标成「实时在线」。
- 不引入任何 GATT/UDP/Wire Protocol 字段；全部模型由现有状态与事件派生。

## 2. 六个维度

### 2.1 ControlLink（手机 ↔ ESP BLE 管理连接）

| 新状态 | 由现有数据映射 | 说明 |
| --- | --- | --- |
| `PermissionRequired` | `bleError`/扫描页权限拒绝 | 明确缺失权限；`permanentlyDenied` 时给系统设置入口 |
| `BluetoothOff` | 平台回调（需补） | 蓝牙关闭 |
| `Disconnected(reason)` | `ble == Disconnected`、`bleError` | 不携带设备能力结论 |
| `Scanning` | `bleScanning` | |
| `Connecting(name)` | `BleLinkState.Connecting` | |
| `Connected(name/id/fw/rssi)` | `BleLinkState.Connected` + `device.fw` + `bleRssi` | |
| `Reconnecting(attempt)` | `BleLinkState.Reconnecting` + 重连计数（需补） | |
| `OfflineOtaInProgress(startedAt)` | OTA 事件 + BLE 主动断开（需补） | 禁止伪造进度/失败 |

### 2.2 Network（ESP Wi-Fi 与实际可用性）

| 新状态 | 由现有数据映射 |
| --- | --- |
| `Unconfigured` | `wifi.phase == Unprovisioned` |
| `Scanning` | `wifiScanning` |
| `Connecting(ssid, stage)` | `WifiPhase.Connecting` / `ObtainingIp` |
| `Connected(ssid, ip, rssi, usable)` | `wifi.connected && ip != null`；`usable` 取 ESP 状态（当前无独立探测，先沿用 `connected`） |
| `Failed(ssid, stage, reason, draft)` | `WifiPhase.Failed` + `wifi.errorCode/errorMessage`；密码草稿需由 UI 保留 |

**终态硬约束**：`Failed / Cancelled / Timeout / Connected` 进入后，所有“正在连接” spinner 必须
立即停止；失败时保留已输入密码（当前 `HostPairSheet`/`WifiScreen` 表单需改为提升到状态层或
至少不随重建清空）。

### 2.3 Input（物理输入源 + 远程文字能力）

| 子维度 | 现有数据 | 新模型 |
| --- | --- | --- |
| 物理 BLE 键盘 | `keyboard.phase/connected/name` | `PhysicalHidState`（Disconnected/Scanning/Connecting/Connected/Failed） |
| 远程文字固件能力 | `textInput.supported/unicode/maxChars/...` | `VerificationState` + 目标端 Unicode 支持 |
| 文字发送会话 | `textSend.phase/sent/total` | `Sending(lockedTargetId/Name, sent, total)`；补锁定目标快照 |
| 防误投递 | `useHost` 会清队列（已有） | 发送期间目标切换/断链/离线 → `Aborted(reason)`，剩余字符不发送 |

**目标锁定**：发送开始时记录 `targetIndex` + `targetName` 快照；UI 明确「发送至 X」；
运行中比较 `activeHost.index`，一旦不同立即 `host_swap` 式的停止（现有 `useHost` 逻辑保留），
并展示中止原因。

### 2.4 Target（统一主机模型）

现有 `HostEntry` 已含 `index/name/host/port/bus/enc/paired/connected/active/rtt/error`。
新增/补齐：

- `deviceType: DeviceType = UNKNOWN`（协议无 OS 元数据，UI 用通用图标；**禁止正则猜主机名**）。
- `pairingState = Paired | AuthFailed`（由 `paired`/`authFailed` 派生）。
- `connectionState = Online | Offline | Connecting`（由 `connected`/`op` 派生）。
- `orderIndex` 与 `edgeZone`：当前直接使用 ESP 槽位 `index`；排序变更**不得**修改 `active`。
- `diagnostics`：`ip/port/enc/rtt/authFailed/error`，只在详情/诊断展示。

### 2.5 ActiveTarget & Switch

- `activeHostId = activeHost.index`（只有 `active && connected` 才视为当前接收端）。
- 切换事务：点击在线目标 → `Switching(from,to)`（沿用 `HostOp.Switching` + `host_status`），
  成功后以 ESP 快照为准更新 `active`；失败保留/恢复旧目标，展示原因。
- 配对成功/上线**不抢占**：`host_pair` 后保持原 `active`，给「切换到此设备」按钮。

### 2.6 Availability（派生结论）

| 能力 | 条件 |
| --- | --- |
| `canUsePhysicalInputNow` | `ControlLink == Connected` 且 `freshness == Live` 且 `Network.usable` 且 物理键盘 Connected 且 `ActiveTarget` Online |
| `canSwitchTargetNow` | `ControlLink == Connected` 且 `freshness == Live` 且 `Network.usable` 且 存在在线已配对主机 |
| `canSendRemoteTextNow` | `ControlLink == Connected` 且 `freshness == Live` 且 `Network.usable` 且 `ActiveTarget` Online 且 固件支持文本且目标端非 Unsupported |
| `homeMode` | 缺失控制设备/网络/键盘/已配对主机任一 → `FirstTimeSetup`（但允许先无键盘使用远程文字） |
| `severity` | `READY / DEGRADED_WARNING / STALE / BLOCKED_ERROR` |
| `headline/subline` | 对应「键鼠输入已就绪 / 已连接目标 · 未连接物理键盘 / 控制连接断开 · 最近状态 / 设备正在离线升级 / 权限缺失」等 |

**陈旧语义**：

- 保存最近一次有效 ESP 快照时间 `lastStateAt`；
- BLE 断开 → `DataFreshness.Stale(lastStateAt)`，所有页面顶部统一横幅；仅保留只读状态，
  禁用切换/发送（或点击时提示重连），不重写主机在线标记；
- BLE 重连并收到新快照 → `Live`，时间戳更新。

## 3. 与现有代码的落点

| 现有 | 新增（B2） | 说明 |
| --- | --- | --- |
| `model/DeviceState.kt` | `model/BreezeUiState.kt` + `toBreezeUiState()` | 只读适配，不删除旧字段；`MainState` 仅供兼容 |
| `vm/ControlViewModel.kt` | `lastStateAt`、`staleReason`、`textLock`、`switchState`（或复用 `HostOp`） | 事件与重连时更新；不改变命令层 |
| `ui/screens/*` | 只消费 `BreezeUiState` 派生结论（P0 先用于首页/横幅） | 逐步迁移，避免大爆炸式重写 |
| `model/QuickSwitch.kt` | 排序仍用 `index`；拖拽/上移下移走 `host_swap` | 排序不改 `active` |

## 4. 模拟器合法性

- `Simulator` 模式下若 `Network` 未连接/不可用，禁止出现 `Live` 在线主机；
- 允许并建议的边界预设：
  1. 无权限/权限被拒；
  2. BLE 已连 + Wi-Fi 密码错误（终态，无 spinner，密码保留）；
  3. 在线 A（活动）/ 离线 B / 在线 C；
  4. BLE 断开 → Stale 快照（2 分钟前）；
  5. 旧目标端不支持 Unicode；
  6. 离线 OTA 中。

## 5. 单测矩阵（Phase B2）

1. BLE Connected + Wi-Fi usable + 在线活动目标 + 键盘连接 → READY、三能力 true；
2. 同上前提但键盘断开 → DEGRADED_WARNING、物理 false、远程文字 true；
3. BLE 断开但保留快照 → STALE、所有切换/输入 false，文案含「最近状态」；
4. Wi-Fi Failed → 无任何 spinner 条件、密码草稿保留、`canSwitch=false`；
5. 主机 `A(在线,活动) / B(离线) / C(在线)` → `next` 跳到 C、`prev` 跳到 C，B 保留显式重连；
6. 文本发送中 active 变更 → `Aborted(TargetSwitched)`，剩余字符为 0；
7. 模拟器未联网 + 在线主机 → `validateSimulatorState` 失败；
8. `host_pair` 成功 → `activeHostId` 不变，`pendingSwitchTo` 可选。
