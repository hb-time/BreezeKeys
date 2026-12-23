# BLE 键盘自动恢复：真机验收入口（可离线执行）

目标：在 ESP32-C3 上确认“已配对 BLE 键盘休眠后，再次按键唤醒时由固件自动恢复连接，
**不需要控制 App**”，并同时检查卡键释放、快速断开、地址变化与用户取消等边界。

> 设计说明：[`esp-ble-reconnect.md`](esp-ble-reconnect.md)
> 已完成的实测：[`verify-ble-reconnect.md`](verify-ble-reconnect.md)
>
> 本文只描述步骤与判定标准。执行时请**不要把含 MAC/PSK 的完整日志直接贴到公开 issue**；
> MAC 可保留前 3 字节或直接打码。

## 0. 准备

1. 烧录最新固件（`esp/`）：

   ```bash
   pio run -e esp32c3
   pio run -e esp32c3 -t upload --upload-port <PORT>
   ```

2. 串口工具（任选其一，下面用 `tools/` 里的脚本，需要 `pip install pyserial`）：

   ```bash
   python tools/esp_serial.py --port <PORT> --read-sec 3 --cmd "status"
   python tools/esp_reconnect_test.py --port <PORT> --seconds 600 --log reconnect.log
   python tools/esp_ble_cycle_test.py --port <PORT> --cycles 10 --log cycles.log
   ```

3. 确认状态：

   ```text
   [status] ble link: state=waiting auto=on target=xx:xx:xx:xx:xx:xx ...
   [status] ble identity: target is bonded -> ... (RPA-resolution safe)
   ```

   `auto=on` 且 `bonded` 才满足“后台自动恢复”的前提。若刚换过信道/重新配对导致
   `no bond entry`，先用 App 的「重新配对」或串口 `bt scan` + `bt open <idx>` 配对一次。

4. **关闭控制 App**（或至少不要点扫描/连接），确保恢复完全由固件完成。日志中没有
   `[ctrl] kbd_connect` 才说明 App 未参与。

## 1. 休眠 → 按键唤醒（核心场景）

| 步骤 | 操作 |
| --- | --- |
| 1 | 让键盘连接成功（`[bt] keyboard connected`），确认 `status` 显示 `keyboard=connected` |
| 2 | 停止操作，等待键盘自行休眠/断连；串口应出现 `keyboard disconnected (reason=0x13/0x16)` 或 `0x08` |
| 3 | 保持 ESP 上电，不打开 App；在键盘上**按任意键**（必要时先切到 ESP 的信道） |
| 4 | 观察串口 1–2 分钟 |

通过标准（全部满足）：

```text
[bt] link drop handled: reason=0x13 (...) -> state=waiting, auto=on, next scan in 1000 ms
[bt] recovery scan done: N device(s), identity match=yes
[bt] recovery: matching identity found -> connect attempt 1
[bt] keyboard connected: B.O.W
[bt] auto-recovery complete in <N> ms (... arm/drop recovery)
```

- 没有 `[ctrl] kbd_connect`（App 未参与）；
- `identity match=yes`（按地址身份匹配，不是按名称/RSSI）；
- `auto-recovery complete` 给出“断连/arm → 恢复输入”的耗时（实测 10–25 s，取决于键盘
  重新广播的时机与扫描窗口）。

首次按键说明：键盘睡眠时不广播，ESP 无法收到“唤醒它的那一次按键”；恢复后通常从下一键
开始可用。

## 2. 卡键释放

在键盘**已连接**时，用串口（不经过键盘）注入一个非零按键并保持，然后断开 BLE 链路：

```text
keyhold 0200000000000000
bt drop
```

通过标准：

```text
[bt] stuck-key release: all-zero keyboard report -> host[<idx>] rc=0
[bt] link drop handled: reason=0x00 (other) -> state=waiting, auto=on
```

`rc=0` 表示全零报告已写入活动主机会话；目标端按 Wire Protocol v1 对全零报告执行松键。
`bt drop` 的 reason 是 0x00（本机主动关闭）；真实键盘休眠断连会显示 0x13/0x16/0x08。

## 3. 连续快速断开（10 轮）

```bash
python tools/esp_ble_cycle_test.py --port <PORT> --cycles 10 --log cycles.log
```

脚本每轮：`keyhold`（按住）→ `bt drop` → 等固件自动恢复 → 校验释放行。若键盘在几轮后
睡眠，脚本会提示 `waiting for a keyboard wake (press a key)`；此时按一次键，计数会继续
（汇总里的 `sleep pauses` 记录中断次数）。

通过标准：

- `cycles completed: 10 / 10`；
- `panics: 0`、`boots: 1`（`boots>1` 只有在 USB 被重新插拔时才会出现，脚本会提示）；
- `all-zero keyboard releases` ≥ 完成的轮数（键盘自身也可能先发一次全零报告，导致个别
  轮次没有额外释放）；
- `recovery latency` 在 10–35 s 量级（快速轮次通常 ~10 s）。

> B.O.W 在 3–4 轮快速断开后会停止广播进入睡眠；这是外设行为，不是固件停止重连。
> 需要 10 轮连续通过时，请在键盘上保持偶尔按键/触摸。

## 4. 键盘关机 → 开机（地址变化）

1. 关闭键盘电源 30 s 后重新开机；
2. 若键盘**保持同一信道**（同一地址），应自动恢复；
3. 若键盘重新进入配对模式并更换 public 地址，日志会出现：

   ```text
   [bt] recovery: named candidate "B.O.W" at ... but the stored identity differs;
        manual re-pair required (no auto-connect)
   ```

   这是有意设计：不按名称/RSSI 自动连接陌生设备。用 App「重新配对」或串口
   `bt scan` + `bt open <idx>` 重新配对一次，之后恢复自动生效。

## 5. Wi-Fi 断开但 BLE 不断

1. 保持键盘连接；
2. 关闭路由器/AP（不要用 `wifi_forget`，那会擦除凭据）；
3. 预期：串口出现 `wifi disconnected (...)`，目标主机会话关闭；BLE 键盘仍保持连接，
   `status` 显示 `keyboard=connected`；
4. 恢复 AP 后，`[host]` 自动重连，BLE 链路不需要重新配对。

## 6. 用户主动断开 / 忘记

```text
bt disconnect     # 断开并取消自动意图
bt auto           # 应显示 auto=off, state=idle
reboot            # 重启后仍应显示 auto-recovery off
bt auto on        # 需要时手动恢复
```

App 的「断开」「忘记」走同一意图取消逻辑（NVS `bt_auto=false`）。

## 7. 证据记录模板

```text
设备/固件：ESP32-C3 0.9.0，<板卡>，Keyboard=<型号，地址打码>
场景：休眠→按键唤醒 / 卡键释放 / 10 轮快速断开 / 重启 / 地址变化
操作时间：
关键日志：
  [bt] ...
  [bt] ...
结论：通过 / 未通过（原因）
扫描开销：python tools/esp_reconnect_test.py --seconds 600 的 summary
```

## 8. 常见问题

| 现象 | 处理 |
| --- | --- |
| Windows 下 COM 口消失/设备显示 Unknown | ESP32-C3 原生 USB 复位后偶发；拔插 USB 线或按住 BOOT 点 RESET 后松开 |
| 串口每次打开都复位 | 原生 USB Serial/JTAG 的 DTR/RTS 行为；用 `tools/esp_serial.py`（DTR/RTS=False），或直接看 `tools/esp_reconnect_test.py` 的增量日志 |
| 键盘一直不出现 | 键盘在另一台主机的信道；切回 ESP 信道，或断电重开；或地址已变化需重新配对 |
| App 显示已连接但串口 `keyboard=disconnected` | App 的 BLE 控制链路还在；键盘 HID 链路是独立的，等待自动恢复或检查 `status` |
| 长时间 `identity match=no` | 确认 `auto=on`、目标地址与实际广播一致；必要时重新配对 |
