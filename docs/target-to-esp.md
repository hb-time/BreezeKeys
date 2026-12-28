# PC 目标 → ESP：贴边/分区切换意图（UDP 37653）

目标：让 PC 目标端（`wifihid-target` / `wifihid-sender serve`）能把“切换到上一台/下一台”
或“切到光标所在的分区”的意图直接发给 ESP32-C3，不需要手机 App，也不改动 Wire Protocol v1。

## 1. 为什么不是新的 Wire Protocol 消息

Wire Protocol v1 的两个端（ESP 固件、Android 桥接 App、Rust sender）都对未知消息类型
**fail closed**。新增客户端→服务端消息会让旧手机桥接 App 在收到未知帧时断开 ESP 会话；
新增服务端→客户端消息会破坏旧 ESP/旧 sender。为了保持所有旧端点可用，切换意图走一条
独立的、可选的带外通道：

```text
PC target ── UDP 37653 / HMAC-SHA256 ──> ESP32-C3
ESP        ── TCP 37650 (Wire Protocol v1，不变) ──> PC target
```

ESP 只在收到来自**当前活动、已配对主机 IP** 的合法意图时才切换；旧的 ESP/手机/目标
完全不受影响（它们只是不监听/不发送该 UDP 数据报）。

## 2. 数据报格式（44 字节，小端）

| 偏移 | 长度 | 内容 |
| --- | --- | --- |
| 0–1 | 2 | magic `0x57 0x53`（`WS`） |
| 2 | 1 | version `0x01`（delta）或 `0x02`（光标位置采样） |
| 3 | 1 | v1：delta `+1` 下一台 / `0xFF`（-1）上一台；v2：pos（0..255，虚拟桌面归一化 X） |
| 4–11 | 8 | timestamp（u64 LE，PC 的 Unix 毫秒） |
| 12–43 | 32 | `HMAC-SHA256(host PSK, bytes[0..12])` |

HMAC 覆盖 magic/version/delta-or-pos/timestamp；PSK 是该 ESP 主机槽位里已有的 32 字节配对 PSK。
C 与 Rust 实现共享同一测试向量（见 `esp/host/wh_core_tests.c`、
`sender/src/target/switch_intent.rs`），避免两端格式漂移。

## 3. ESP 侧校验与切换

`esp/src/core/wh_switch.c` 负责解析/校验；`wh_esp_main.c` 的 `edge_switch_poll()` 在主循环
（非阻塞 UDP）中处理：

1. 源 IP 必须匹配主机表中 `used + psk_set` 的槽位；同一 IP 可以有多个槽位（一台 PC 的两个端口、
   测试目标），因此逐个用该槽位 PSK 验证 HMAC，验签通过的就是发送方；
2. 该槽位必须是**当前 active 主机**且其 TCP 会话在线（后台主机不能切换）；
3. HMAC 校验通过，时间戳严格大于该槽位上次接受的值（RAM 去重，ESP 重启后清零）；
4. v1 delta：距上次接受 ≥ 300 ms（限速），沿主机表 `index` 方向寻找**最近一台在线**主机
   （跳过离线槽位，不循环）；
5. v2 位置采样：可 10 Hz 接收；按在线主机数 `N` 把虚拟桌面均分成竖区（`ceil(k*256/N)` 为分界），
   只有光标在相邻区（±1）、距分界 ≤ 2 个归一化单位、并连续停留 ≥ 350 ms 才切换；
   切换后 600 ms 冷却；其它位置静默忽略（不占用 rejected 计数）；
6. 切换前向旧主机发送全零 HID 报告释放按键，再 `wh_hosts_use`；
7. 切换只改内存并置 dirty，主循环在停止切换 **1.5 s** 后合并一次 NVS 提交；此前每次切换同步写整张主机表，会在输入循环里造成几十毫秒的顿挫；
8. 日志（脱敏）：`[edge] PC target <ip> requested next -> active host [i] <name>` 或
   `[zone] PC target <ip> parked at seam k/N -> active host [i] <name>`。

失败时只记录原因并忽略：认证失败、重放、限速、无在线邻居、非活动主机。

ESP 增加 `status` 计数：

```text
[status] pc->esp switch intents: accepted=N (zone=Z, samples=S) rejected=M (udp 37653)
```

## 4. PC 目标侧触发

### 4.1 鼠标贴边（Windows，默认开启）

`sender/src/target/edge.rs` 轮询 `GetCursorPos`（16 ms，接近一次屏幕刷新），以**虚拟桌面**左右边界判断：

- `x <= left+1` → 意图 `-1`（上一台）；
- `x >= right-1` → 意图 `+1`（下一台）；
- 触发后失活，光标向内移动 ≥ 8 px 才重新武装；
- 仅当最近 1.5 s 内收到过 ESP 的 HID 报告时才发送（避免本地鼠标在桥接空闲时误切）；
- `TargetShared::request_host_switch` 统一 250 ms 冷却（ESP 侧另有 300 ms 限速，目标端不再重复放大延迟）。

关闭：

```bash
wifihid-target --no-edge-switch
```

Windows 托盘菜单提供「贴边/分区切换：边缘或分界」勾选项，可运行时开启/关闭，不需要重启；
`--no-edge-switch` 只改变启动时的默认值（托盘仍可再打开）。关闭期间光标监视器继续维护
重新武装状态、也不再发送分区采样，因此重新开启不会补发旧触发。脚本/测试可向托盘窗口
（class `WifiHidTargetWnd`）投递 `WM_APP_TOGGLE_EDGE`（`WM_APP+6`）。

托盘菜单同时提供「切换到上一台 / 下一台」，用于不移动光标的验证；
Linux 无通用全局光标 API，暂只提供托盘菜单项。

### 4.2 布局分区（Windows，默认开启）

`edge.rs` 在光标停下（≤1 px 抖动持续 150 ms）后，只要最近 **3 s** 内还收到过 ESP HID 报告，
就以 10 Hz 发送 v2 采样（`pos` = 虚拟桌面归一化 X）。ESP 用**在线**的已配对主机按 `index`
升序均分竖区，离线槽位跳过（与面板的相邻关系一致）；分界在 `ceil(k*256/N)`。切换条件：

- 光标位于 active 区的相邻区（±1）；
- 距分界 ≤ `WH_SWITCH_ZONE_BAND`（2 个归一化单位，约 22 px@2880）；
- 在同一目标区连续停留 ≥ `WH_SWITCH_ZONE_DWELL_MS`（350 ms）。

因此快速划过中线/分界不会切换，必须**在分界处停一下**（约 0.5 s）。采样只在桥接输入后
3 s 内发送，本地鼠标停在中线不会触发；切换后 600 ms 冷却；N < 2 不分区。
托盘开关和 `--no-edge-switch` 同时控制贴边与分区两种触发。
主机顺序可在 App 的「主机顺序」里用 GATT `host_swap` 调整，贴边和分区自动使用新的
`index` 顺序。

### 4.3 发送

`TargetShared::request_host_switch` / `report_cursor_position` 从活动会话的 peer 地址取 ESP IP，
使用目标自己的 PSK 生成 HMAC，通过临时 UDP socket 发到 `peer_ip:37653`。没有 ESP 会话时
只记录一次 `[pc] host-switch ignored (no connected client)`（贴边）或静默返回（10 Hz 采样），
不产生任何副作用。

## 5. 安全与边界

- 不记录 PSK/HMAC；日志只写 IP、方向、目标槽位。
- 伪造需要同时知道配对 PSK；源 IP 还必须是已配对的活动主机。
- 重放：时间戳严格递增；v1 意图 300 ms 限速，v2 分区切换 600 ms 冷却；ESP 重启后 RAM
  记录清零（重启窗口内的重放影响仅为一次切换，不涉及输入注入）。
- 旧端点：ESP/手机/旧 sender 不监听/不发送该 UDP 数据报，Wire Protocol 不变。
- 主机表顺序 = `index` 升序；贴边跳过离线槽位、到边界不循环；分区只按在线主机数均分。
- 切换只改变活动目标，已建立的 TCP 会话保持（与 App 的 `use` 相同）。

## 6. 验证

- C：`wh_switch_build/verify` 与 `wh_switch_build_pos/verify_pos` 主机测试（固定 v1/v2 HMAC
  向量、错误 PSK、篡改 delta/pos/时间戳、长度/魔数、±1 编码），以及
  `wh_switch_zone/seam_zone` 的 2/3 分区边界与 band 测试；`wh_core_tests` 352 checks。
- Rust：`switch_intent` v1/v2 同向量测试、`EdgeLatch` 左右边界/重新武装/虚拟桌面偏移测试、
  `cursor_pos` 归一化测试；`cargo test` 67 lib + 2 + 1 通过。
- Rust 集成测试 `tests/edge_intent.rs`：本地 UDP socket 扮演 ESP，目标确实发出 44 字节
  数据报，测试独立重算 HMAC 并校验。
- **Windows 目标二进制端到端（mock ESP 客户端 + 真实光标）**：用真实
  `wifihid-target.exe --port 37777 --psk-hex ... --no-inject` 启动，Python 客户端完成
  AUTH/DEV_CONFIG 并发一个鼠标报告；把光标移到虚拟桌面右边缘（1440×900，虚拟桌面
  0..2879），目标日志：

  ```text
  [edge] screen-edge switching armed (0..=2879 px, re-arm 8 px)
  [pc] client 127.0.0.1:63914 authenticated (HMAC-SHA256, 32-byte PSK)
  [pc] DEV_CONFIG keyboard=on mouse=on
  [pc] host-switch next -> 127.0.0.1:37653 (edge)
  [edge] cursor at screen edge -> switch next (intent sent)
  ```

  独立 UDP 收包校验：44 字节、`WS`/v1、delta=+1、HMAC 与 PSK 重算一致（PASS）。
  说明贴边检测、1.5 s 输入门槛、冷却、peer→UDP 发送链路均可工作。
- `cargo test` 67 lib + 2 + 1 通过；ESP32-C3 固件 `firmware.bin` 1,555,184 B（RAM 23.1%、
  Flash 84.7%），`wh_core_tests` 352 checks / 0 failures。
- **真机闭环（ESP32-C3 / COM3，2026-12-24）**：USB 烧录合并后的 0.10.0 固件
  （`Wrote 1549376 bytes ... at 0x00020000`，即 `ota_0`），启动后串口出现
  `[edge] PC->ESP host-switch intents listening on UDP 37653 (HMAC-SHA256)`。

  PC（`192.168.2.204`）为活动主机 `[1]`，ESP（`192.168.2.244`）同时连接主机 `[2]`，
  从 ESP 发一个鼠标报告后再把光标移到虚拟桌面右边缘：

  ```text
  [edge] PC target 192.168.2.204 requested next -> active host [2] PC at uptime=9749 ms
  [status] active host [2] 192.168.2.205:37650 name=PC paired=yes
  [status] connected hosts: [1](encrypted) [2]*(encrypted)
  [status] pc->esp switch intents: accepted=1 rejected=0 (udp 37653)
  ```

  PC 目标日志对应：

  ```text
  [pc] host-switch next -> 192.168.2.244:37653 (edge)
  [edge] cursor at screen edge -> switch next (intent sent)
  ```

  左边缘（`delta=-1`）同样被固件验签接受，但主机 `[0]` 未配对、`[1]` 之前没有
  在线邻居，因此按设计不切换：

  ```text
  [edge] no online host before of [1]; staying on [1]
  ```

  伪造/重放/限速均被拒绝（同一次会话内发送 4 个数据报）：

  ```text
  [edge] rejected intent from 192.168.2.204 (authentication failed)   # 错误 PSK
  [edge] no online host before of [1]; staying on [1]                  # 合法上一台
  [edge] rejected replayed intent from 192.168.2.204                  # 同一时间戳重放
  [status] pc->esp switch intents: accepted=0 rejected=3 (udp 37653)  # +300 ms 限速
  ```

  说明：`rejected=3` = 错误 PSK 1 + 重放 1 + 300 ms 限速 1（限速分支不打印日志）。
  测试脚本只使用本机配对 PSK，日志未输出密钥；`[2]` 是同一 LAN 的另一台已配对 PC，
  仅用于提供“下一台在线主机”。

- **当前固件复测（ESP32-C3 / COM3，2026-12-25）**：在中文文本固件（`firmware.bin`
  1,554,080 B，0.10.0）与目标端 0.6.0 上重复贴边闭环。主机 `[1]` 为活动、`[3]` 为在线
  邻居，ESP 收到一次 HID 输入后把光标移到虚拟桌面右边缘：

  ```text
  [pc] host-switch next -> 192.168.2.244:37653 (edge)
  [edge] cursor at screen edge -> switch next (intent sent)
  [status] active host [3] 192.168.2.204:37651 name=EDGE-MOCK paired=yes
  [status] connected hosts: [1](encrypted) [3](plaintext)
  [status] pc->esp switch intents: accepted=2 rejected=0 (udp 37653)
  ```

  没有 ESP 输入时移动光标，目标端按 1.5 s 门槛拒绝：
  `[pc] host-switch ignored (no recent ESP input)`；左边缘 `delta=-1` 仍被固件验签接受，
  但 `[1]` 之前没有在线主机，串口打印
  `[edge] no online host before of [1]; staying on [1]`。
  托盘「贴边切换」取消勾选后，同一手势不再产生 `host-switch` 日志、ESP 活动主机不变；
  重新勾选后立即恢复（`accepted` 计数递增）。

- **分区切换真机闭环（2026-12-25，当前 0.10.0 固件 / 目标端 0.6.0）**：主机 `[1]`（目标端）
  与 `[3]`（在线邻居）按 `index` 升序分成 2 个竖区，分界在归一化 pos 128（约 x=1440）。
  通过 GATT 发一个字符后把光标停在 x=1445（右侧分区，距分界 1 单位）约 0.5 s，ESP 切到 `[3]`：

  ```text
  [status] active host [3] 192.168.2.204:37651 name=EDGE-ZONE paired=yes
  [status] pc->esp switch intents: accepted=1 (zone=1, samples=8) rejected=0 (udp 37653)
  ```

  重复一次并抓串口日志：

  ```text
  [zone] PC target 192.168.2.204 parked at seam 2/2 -> active host [3] EDGE-ZONE at uptime=175113 ms
  ```

  反向：活动 `[3]` 时由 `[3]` 的 PSK 以 10 Hz 发送 pos=127（左侧分区，距分界 1 单位），
  ESP 验签后切回 `[1]`（串口行被状态输出打断，未完整捕获）：

  ```text
  [zone] PC target 192.168.2.204 parked at seam 1/2 -> active host ...
  [status] active host [1] 192.168.2.204:37650 name=LIPO-DEV-MAC paired=yes
  [status] pc->esp switch intents: accepted=4 (zone=4, samples=25) rejected=0 (udp 37653)
  ```

  说明：目标端只在光标停下（≥150 ms）且最近 3 s 有 ESP 输入时发 10 Hz 采样；快速划过
  中线/分界不触发；离线主机不占分区；切换后 600 ms 冷却；采样在其他位置静默忽略。

