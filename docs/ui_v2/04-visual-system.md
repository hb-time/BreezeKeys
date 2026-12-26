# 04. 视觉设计系统（工业工具型 v2）

## 1. 方向

精密、克制、可靠。品牌橙只做强调，不做大面积背景；信息密度高于装饰；状态与恢复动作
优先于卡片堆叠。保留 HB 斜线元素，但不得遮挡文字或与内容争夺注意力。

## 2. 颜色 Tokens 与对比度（WCAG 2.1 实测）

| Token | 值 | 典型搭配 | 对比度 | 用途 |
| --- | --- | --- | --- | --- |
| `brand.orange` | `#FF8000` | 配石墨 `#1E1E24` | **6.59:1** | 活动指示条、斜线角饰、深色模式高亮；**禁止白字正文** |
| `action.primary` | `#B84B00` | 配白字 `#FFFFFF` | **5.19:1** | 浅色主按钮（白字） |
| `action.pressed` | `#8F3A00` | 白字 | **7.57:1** | 主按钮按下 |
| `accent.indicator` | `#C45100` | 白底非文字 | **4.64:1** | 选中描边/图标（≥3:1 非文字） |
| `neutral.canvas` | `#F4F5F7` | 石墨主字 | **15.20:1** | 页面画布 |
| `neutral.surface` | `#FFFFFF` | 石墨主字 | **16.58:1** | 卡片/列表 |
| `neutral.border` | `#E2E4EA` | — | — | 统一 1dp 边界 |
| `text.primary` | `#1E1E24` | 白 | 16.58:1 | 主文字 |
| `text.secondary` | `#525560` | 白 / 画布 | 7.43 / 6.81:1 | 说明 |
| `text.muted` | `#646875` | 白 | **5.56:1** | 12–13sp 辅助（仍 ≥4.5） |
| `status.success` | `#166534` on `#ECFDF5` | — | **6.77:1** | 在线/就绪 |
| `status.warning` | `#92400E` on `#FEF3C7` | — | **6.37:1** | 陈旧/重连/权限 |
| `status.error` | `#B91C1C` on `#FEF2F2` | — | **5.91:1** | 认证失败/危险 |
| `dark.text.primary` | `#F3F4F6` on `#1E1E24` | — | **15.07:1** | 深色主文字 |
| `dark.text.secondary` | `#A1A5B2` on `#1E1E24` | — | **6.74:1** | 深色次级 |

硬性规则：白字只能配 `#B84B00` / `#8F3A00`；`#FF8000` 上只能用 `#1E1E24`；
所有正文 ≥4.5:1，非文字边界/图标 ≥3:1。

## 3. 现有 `HbColors` → v2 迁移表

| 现有 | 新 Token | 动作 |
| --- | --- | --- |
| `BrandOrange #FF8000` | `brand.orange` | 保留，仅强调 |
| `OrangeLight #FF9F2A` | `orangeSoftBorder #F29D52` | 替换（装饰描边）或删除 |
| `DeepOrange #E06D00` | `action.primary #B84B00` | **主按钮改用深橙** |
| `OrangeWash #FFF3E6` | `#FFF4EB` | 选中底色 |
| `Charcoal #1E1E24` | `text.primary` | 保留 |
| `Graphite #5A5A66` | `text.secondary #525560` | 替换（提高对比） |
| `Muted #8E8E99` | `text.muted #646875` | 替换（当前偏浅） |
| `Border #E5E6EB` | `#E2E4EA` | 替换 |
| `Background #F7F8FA` | `#F4F5F7` | 替换 |
| `Success #10B981` | `#166534` on `#ECFDF5` | 文字加深（原值对比不足） |
| `Warning #F59E0B` | `#92400E` on `#FEF3C7` | 文字加深 |
| `Error #EF4444` | `#B91C1C` on `#FEF2F2` | 文字加深 |

`PrimaryButton`、`MiniButton(primary=true)`、主行动图标背景改为 `action.primary`；
`BrandOrange` 继续用于活动指示条、斜线、徽章点、深色高亮。

## 4. 字体与排版

| 级别 | 字号/行高 | 字重 | 用途 |
| --- | --- | --- | --- |
| 页面标题 | 20/28 | 600 | 顶栏/一级页 |
| 区块标题 | 16/22 | 600 | 卡片组标题 |
| 卡片标题 | 15/20 | 600 | 目标名/主机名 |
| 正文 | 15/22 或 14/20 | 400 | 说明/表单 |
| 辅助 | 13/18 | 400 | 提示 |
| 紧凑标签 | 12/16 | 500 | 状态徽章（**不低于 12sp**） |
| 等宽日志 | 12/16 | 400 | GATT/诊断 |

长名称、SSID、错误信息允许 2 行 + Ellipsis 或自然换行；不写死卡片高度；1.3x 字体缩放不裁切。

## 5. 间距、尺寸、圆角、动效

- 4dp 网格；页面左右 16dp；区块间距 12dp；卡片内 14dp。
- 触控目标 ≥48dp；主按钮 48dp；列表行 ≥56dp；顶栏 56dp；底栏 64dp。
- 图标 20dp（导航 24dp），线宽 1.75dp。
- 圆角：6/8/12/16dp；不滥用 pill。
- 动效仅 150–200ms 的状态过渡（切换、横幅、Sheet），可随时被输入打断；禁止常驻装饰动画。

## 6. 组件解剖

1. `ControlLinkBadge`：品牌旁的状态胶囊；在线/重连/陈旧/权限，点击进入控制设备页。
2. `StatusBanner`：4 态（Info/Warning-Stale/Error/Offline-OTA），一句原因 + 单一恢复按钮。
3. `ActiveTargetCard`：最高权重；左侧 3dp 状态条（橙/琥珀/灰）+ 通用设备图标 + 名称 +
   `输入源 → 目标` + 可用结论；点击进详情。
4. `QuickSwitchTile`：活动（唯一高亮 + `当前接收输入`）、在线（一键切换）、离线（显式重连）、
   认证失败（重新配对）；>4 台局部滚动。
5. `LinkStrip`：Wi-Fi / 键盘 / 远程文字 三格紧凑数据条，点击分别进对应 Tab。
6. `MaskedSecret`：PSK 默认遮盖，48dp 显示切换；复制提示敏感。
7. `DangerConfirmDialog`：对象、后果、主取消/次确认。
8. 空状态：一句结论 + 单一行动，不堆叠说明卡。

## 7. 布局与无障碍红线

- `Scaffold` insets + 顶/底 padding；表单页 `imePadding()`；禁止固定像素宽高。
- 深色模式：`BreezeColors`/`BreezeTheme.colors` 已覆盖全部控制端页面，主题跟随系统；
  系统栏使用 `enableEdgeToEdge()` 自动深浅图标。实机深色截图仍 BLOCKED（ADB）。
- 每页最多一层卡片嵌套；低频信息（IP/端口/RTT/PSK/删除）下沉到详情/诊断。
- 状态色不得只靠颜色区分，必须配文字/图标。

## 8. Tokens 交付与同步

- 代码：`ui/theme/Color.kt`、`Theme.kt`、`Type.kt` 扩展为 v2（浅色 + 深色）。
- 设计源：更新 `design/tokens.json` 与 `design/tools/check_tokens.py`，保证 CI/本地脚本
  校验的色值与代码一致（`python design/tools/check_tokens.py` 全 PASS）。
