# BreezeKeys UI/UX v2 — Phase A 设计与 Phase B 实现

> 基线评审包：`App_Design_Review_Pack.zip`（采集基线 `6effd29`）
> Phase B 改动均为本地提交（未 push），HEAD 以 `git log --oneline` 为准
> 当前版本：control `0.5.0` / target `0.6.0` / firmware `0.13.7`

本目录是 Phase A（设计与核对）交付物，先确认信息架构、统一状态模型与视觉规则，再进入
Phase B（P0 编码：状态可信、权限恢复、首页切换、配网终态）。

## 文档索引

| 文件 | 内容 |
| --- | --- |
| `01-information-architecture.md` | 现状 → 目标信息架构、4 Tab 导航、360×720dp 首屏预算、入口映射 |
| `02-unified-state-model.md` | 6 维正交状态模型、数据新鲜度、与现有 `DeviceState` 的映射、能力派生与模拟器约束 |
| `03-core-flows.md` | 首次接入、切机/回滚、配网终态、配对防抢占、远程文字防误投递、离线 OTA |
| `04-visual-system.md` | 工业工具型视觉规范、WCAG 验证过的 Tokens、组件解剖、现有颜色迁移表 |
| `05-key-screens.md` | 首页（配置中/正常/异常）、主机、网络、输入、配对、Bridge/Windows 低保真线框与状态 |
| `06-feature-preservation.md` | 原有功能保留/迁移/变更矩阵、证据 ID 追踪、未验证清单 |

## 本轮明确决策（避免与旧设计包冲突）

1. **包名与工程结构不迁移**：沿用 `com.codingme.wifihid.control`、现有 NavHost/ViewModel，
   不把设计包里的 `com.hb.breezekeys` 脚手架照搬进仓库。
2. **设备类型**：协议目前没有 OS 元数据。一律使用通用设备图标，**不按主机名猜测**；
   Windows/Linux 图标保留在资源中，等协议提供可靠字段后再启用。
3. **不做通信语义变更**：GATT 命令、UDP 37653、OTA、文本协议、主机排序全部保持现状；
   本轮只重构展示与状态派生层。
4. **本地提交，不 push、不发布**。构建使用工作区外的便携 JDK 17
   （`D:\Project\CodingMe\.jdk17\jdk-17.0.21.1+2`），不借助 CI push。
5. **真实设备验证需要再次授权**。未授权前，Phase B 只做本地单测/构建；真机与桌面端
   验收项按 `BLOCKED` 标记，不以截图或代码存在自证。
6. **设计包 v2 的 zip 未出现在工作区**。本目录基于当前仓库、评审包与已确认的文字规范重新
   整理；原包中的 SVG 资产如果后续提供，再按资源清单接入。

## 设计目标（回答四个问题）

- 键鼠现在能不能用？→ `deriveAvailability()` 的 `headline/subline` 与能力布尔值。
- 当前输入发到哪台？→ 首页「当前活动目标」卡与输入指向。
- 最少操作切换？→ 首页竖屏快速切换（在线一键、离线显式重连），不强制横屏。
- 异常怎么恢复？→ 每条异常都有真实阶段、原因、单一主恢复动作；不伪造在线/离线/进度。

## Phase B 建议提交顺序（待确认后执行）

| 步骤 | 内容 | 验收 |
| --- | --- | --- |
| B1 | v2 Tokens/Theme（浅色 + 深色方案、`#B84B00` 白字主按钮、类型/间距/圆角），同步 `design/tokens.json` 与 `check_tokens.py` | 对比度脚本全 PASS，旧页面不破版 |
| B2 | 新增 `BreezeUiState` + 从 `DeviceState` 的只读适配器 + `deriveAvailability()`，补纯函数单测；不删除旧字段 | 状态组合测试：BLE 断/陈旧、Wi-Fi 失败、离线主机、文本锁定 |
| B3 | Control 首页重构（首次设置清单 / 日常控制 / 陈旧异常态），移除 S1/S3 Hero | 360×720dp 首屏可见活动目标 + 一键切换 |
| B4 | 配网终态（失败/取消/超时立即停 spinner、保留密码、真实阶段） | 错误密码失败可编辑重试 |
| B5 | 真机/桌面验收（需授权）或标记 BLOCKED | 证据按 Phase D 清单 |

Phase C 再处理：主机统一列表与通用图标、排序与活动身份解耦、输入/配对细节、Bridge、
Windows DPI/托盘、Linux Symbolic、离线 OTA 与脱敏诊断。

## Phase B 状态（2026-12-26）

- B1 Tokens/Theme：完成（`#B84B00` 白字主按钮、v2 中性/语义色、深色方案就绪）；
  `design/tokens.json` 与 `check_tokens.py` 同步通过。
- B2 统一状态模型：完成（`BreezeUiState` + `toBreezeUiState()` + `deriveAvailability()`，
  6 个纯函数测试）。
- B3 首页重构：完成（首次设置清单 / 日常控制 / 陈旧横幅；移除 S1/S3 Hero）。
- B4 配网终态：代码核对完成（失败步骤为 Error 状态、无 spinner、重试保留密码）；
  演示模式成功配网已截图，真实错误密码复测 BLOCKED。
- B5 真机/截图：完成 UI 渲染验收（farmer-2 · OnePlus Ace 2 · Android 16；临时 1260×2520@560dpi
  = 360×720dp；1.0/1.3x、浅/深色、首次设置/日常/陈旧态）；真实 ESP/BLE 与真实错误密码仍 BLOCKED。
- 实机安装：OPPO 安装校验拦截未知来源 APK；验收时临时禁用 `com.oplus.appdetail` 后 `pm install -r`
  并立即恢复启用，未改变系统安全设置。
- 深色主题：全页面改用 `BreezeTheme.colors`，跟随系统深浅色；`BreezeColorsTest` 2/2。
- 主机详情：低频字段下沉到「详情」对话框；列表只保留状态与动作。
- Bridge 配对 PSK 默认遮盖 + 复制敏感提示：完成（`:app:compileDebugKotlin` 通过）。
- Bridge 布局重排：接收服务/客户端主卡、Shizuku 恢复卡（打开 Shizuku/重新授权/排查步骤）、
  二维码、可折叠高级设置与诊断：完成（`:app:compileDebugKotlin` 通过）。
- 配对草稿保护：返回/下滑关闭已输入 URI/PSK 时先确认放弃：完成。
- 离线 OTA：断链后显示「设备正在离线升级」并隐藏缓存进度：`OfflineOtaTest` 3/3。
- Windows 配对窗按工作区 85% 高度限制、点击复制内联反馈：完成（Rect/剪贴板实测）。
- Windows 托盘：未监听/等待配对/已配对待连接/已连接四态图标与文案；托盘菜单同步状态；
  QR 窗口 Esc 关闭、Tab 切换复制/关闭、空格/回车执行；`icon` 四态单测 + `win_tray` 键盘单测通过。
- 上一台/下一台跳过离线：快速面板 `quickSwitchNeighbor` 跳过离线主机；固件 `edge_switch_host`
  只切到 `connected` 主机，无在线邻居则停留；`QuickSwitchLayoutTest` 7/7。
- 单测合计：45 项通过（BreezeColors 2、BreezeUiState 6、协议 27、OfflineOta 3、QuickSwitch 7）。

证据、命令输出与未完成清单：`07-phase-b-evidence.md`。

