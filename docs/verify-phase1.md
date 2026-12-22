# Phase 1 验证手册：纯 Native UHID 冒烟工具 `uhid_smoke_test`

## 1. 目标与验收标准

不依赖 APK、不依赖 Shizuku，直接以 `adb shell`（uid 2000）身份运行独立可执行文件：

1. 打开两个独立 `/dev/uhid` 描述符，分别创建虚拟键盘与虚拟鼠标；
2. 在手机当前获得焦点的文本框中打出 `ok`；
3. 让鼠标光标画一个边长约 80px 的小正方形；
4. 运行期间 `adb shell dumpsys input` 能看到两个 `Shizuku Virtual *` 设备；
5. 退出（正常、出错、`Ctrl-C`、`SIGTERM`）时严格按序：**全零报告（键盘 8B、鼠标 7B）→ `UHID_DESTROY` → `close(fd)`**，设备从 `dumpsys input` 消失且无卡键。

> 运行期间工具用 `poll()` 持续消费内核事件：`UHID_START`、`UHID_OPEN`、`UHID_OUTPUT`（打印 LED 掩码）、`UHID_GET_REPORT`（回复全零中性报告）、`UHID_CLOSE`、`UHID_STOP`。

## 2. 文件

| 文件 | 作用 |
|---|---|
| `native/include/uhidbridge/descriptors.h` | 描述符与报告长度常量、VID/PID、设备名 |
| `native/src/descriptors.c` | 键盘 63B / 鼠标 79B 描述符（含 `_Static_assert` 长度锁定） |
| `native/tools/uhid_smoke_test.c` | 冒烟工具（唯一直接操作 uhid 的 Phase 1 源码） |
| `native/CMakeLists.txt` | `uhidcore` 静态库 + `uhid_smoke_test` 可执行文件 |
| `native/build-android.ps1` | 自动发现 SDK/NDK/CMake/Ninja 并交叉编译 |
| `tools/verify/phase1.ps1` | 推送、运行、抓取 `dumpsys input` 与日志并自动断言 |

## 3. 前置条件

- Android 10+（API 29+）真机，已开启 USB 调试并授权本机；`adb devices` 显示 `device`。
- 内核启用 `CONFIG_UHID` 且 shell（uid 2000）有权限打开 `/dev/uhid`。
- 解锁屏幕，**提前点开一个有输入框的界面并把光标放进输入框**（例如“设置 → 搜索”）。否则 `ok` 没有接收者，屏幕上看不到效果。

先做一次权限/节点自检：

```powershell
adb shell "id; ls -lZ /dev/uhid; getenforce; getprop ro.build.version.release"
```

期望：`uid=2000(shell)`；`/dev/uhid` 存在且 shell 可读写（常见为 `crw-rw-rw-` 或 shell 所属组可读写，SELinux 上下文允许 shell 访问）。若不可访问，见第 8 节。

## 4. 构建命令（Windows，本仓库已安装的便携工具链）

本机工具链位置（便携安装，未修改系统级环境变量）：

| 组件 | 路径 |
|---|---|
| JDK 17 | `C:\Users\<user>\AppData\Local\Android\jdk17` |
| Android SDK | `C:\Users\<user>\AppData\Local\Android\Sdk` |
| NDK r27c | `C:\Users\<user>\AppData\Local\Android\Sdk\ndk\27.2.12479018` |
| CMake / Ninja | `C:\Users\<user>\AppData\Local\Android\Sdk\cmake\3.22.1\bin` |

```powershell
cd D:\Project\CodingMe\breezekeys\native
.\build-android.ps1 -Abi arm64-v8a -BuildType Release
```

- 脚本会自动从 `%LOCALAPPDATA%\Android\Sdk` 找 SDK，从 `Sdk\ndk\` 取最新 NDK，并使用 SDK 自带 CMake/Ninja；也可用 `-Sdk`、`-Ndk` 显式指定。
- 产物：`native\build\arm64-v8a\uhid_smoke_test`（PIE 可执行文件，API 29）。
- 重新干净构建：`.\build-android.ps1 -Clean`。

## 5. 推送与人工验证（推荐先做一次）

```powershell
adb push native\build\arm64-v8a\uhid_smoke_test /data/local/tmp/
adb shell chmod 755 /data/local/tmp/uhid_smoke_test
```

在手机上打开“设置 → 搜索”并聚焦搜索框，然后：

```powershell
adb shell /data/local/tmp/uhid_smoke_test --hold 15
```

另一终端在 15 秒 hold 期间执行：

```powershell
adb shell "dumpsys input | grep -F 'Shizuku Virtual'"
```

### 预期信号

**（a）`dumpsys input` 摘录**（应同时出现两个设备，位于 Input Reader State / EventHub 设备列表中）：

```text
    Device 12: Shizuku Virtual Keyboard
      ...
      Sources: KEYBOARD | ...
    Device 13: Shizuku Virtual Mouse
      ...
      Sources: MOUSE | ...
```

（设备编号、Sources 细节随 ROM 略有差异，关键是两个设备名都在运行期间出现。）

**（b）终端日志**（示例）：

```text
[smoke] uhid_smoke_test starting (uid=2000, pid=12345, bus=0x06, kbd_rdesc=63B, mouse_rdesc=79B)
[smoke] Shizuku Virtual Keyboard: UHID_CREATE2 sent (fd=3, bus=0x06, vid=0x1209, pid=0x0001, rdesc=63 bytes)
[smoke] Shizuku Virtual Mouse: UHID_CREATE2 sent (fd=4, bus=0x06, vid=0x1209, pid=0x0002, rdesc=79 bytes)
[smoke] Shizuku Virtual Keyboard: UHID_START
[smoke] Shizuku Virtual Mouse: UHID_START
[smoke] Shizuku Virtual Keyboard: UHID_OPEN (input consumer attached)
[smoke] Shizuku Virtual Mouse: UHID_OPEN (input consumer attached)
[smoke] both virtual devices are STARTed and OPENed
[smoke] holding devices for 15 s; inspect with `adb shell dumpsys input` now
[smoke] keyboard: typed 'o' (usage 0x12)
[smoke] keyboard: typed 'k' (usage 0x0E)
[smoke] mouse: square edge 1/4 dx=80 dy=0 buttons=0x00
[smoke] mouse: square edge 2/4 dx=0 dy=80 buttons=0x00
[smoke] mouse: square edge 3/4 dx=-80 dy=0 buttons=0x00
[smoke] mouse: square edge 4/4 dx=0 dy=-80 buttons=0x00
[smoke] Shizuku Virtual Keyboard: neutral 8-byte report sent
[smoke] Shizuku Virtual Mouse: neutral 7-byte report sent
[smoke] Shizuku Virtual Keyboard: UHID_DESTROY sent
[smoke] Shizuku Virtual Mouse: UHID_DESTROY sent
[smoke] Shizuku Virtual Keyboard: fd closed
[smoke] Shizuku Virtual Mouse: fd closed
[smoke] PASS: typed "ok" and drew a 80px square, released all inputs and destroyed both devices
```

**（c）屏幕现象**：hold 结束后搜索框出现 `ok`；随后光标向右、向下、向左、向上各移动约 80px 回到原点；没有按键/鼠标键保持按下。

**（d）退出后卸载确认**：

```powershell
adb shell "dumpsys input | grep -F 'Shizuku Virtual'; echo EXIT=$?"
```

期望没有任何 `Shizuku Virtual` 行（`grep` 无匹配）。

### 常用参数

| 参数 | 说明 |
|---|---|
| `--hold SEC` | 设备创建并 OPEN 后先空闲保持 SEC 秒（期间持续 poll 内核事件），再执行打字/画框 |
| `--timeout-ms MS` | 等待 `UHID_START`+`UHID_OPEN` 的超时，默认 5000ms |
| `--bus virtual\|usb` | 上报给内核的总线类型，默认 `BUS_VIRTUAL (0x06)`；ROM 不认虚拟总线时用 `usb`（`BUS_USB 0x03`） |
| `--step-pause-ms MS` | 鼠标正方形四条边之间的间隔，默认 30ms（范围 10..2000）；校验时可设 350~1000ms 方便观察 |
| `--drag` | 正方形移动期间保持左键按下，移动结束后释放（配合开发者选项"指针位置"可看到屏幕上的正方形轨迹） |
| `--click` | 正方形结束后在最终指针位置做一次左键点击（可选的人工/调试校验） |
| `--no-type` / `--no-mouse` | 跳过键盘打字 / 鼠标画框（设备仍会创建并正常销毁） |
| `--help` | 用法与退出码 |

### 鼠标正方形可视化校验（可选，已在真机验证）

部分 ROM 的 `screencap` 不包含鼠标指针图层，无法直接从截图看到指针轨迹。打开开发者选项"指针位置"（或 `adb shell settings put system pointer_location 1`），用较慢节拍 + 拖拽模式运行：

```powershell
adb shell "settings put system pointer_location 1"
adb shell "/data/local/tmp/uhid_smoke_test --hold 2 --no-type --step-pause-ms 800 --drag"
adb shell "settings put system pointer_location 0"   # 验证完恢复
```

期望：屏幕顶部指针位置条显示 `P: 1/1` 与实时 `X/Y`；指针从屏幕中心 `(539.5, 1079.5)` 出发，依次到 `(+80, 0)`、`(+80, +80)`、`(-80, +80)`、`(-80, 0)` 四个角并回到起点，指针位置覆盖层留下 80×80px 正方形轨迹，结束后无按键保持按下。也可同时用 `getevent -lt` 观察 `/dev/input/eventX` 上依次出现 `REL_X 0x50`、`REL_Y 0x50`、`REL_X -0x50`、`REL_Y -0x50`。

### 强制复位验证（可选）

```powershell
adb shell "/data/local/tmp/uhid_smoke_test --hold 30 & pid=$!; sleep 5; kill -TERM $pid; wait $pid"
```

期望日志先出现两条 `neutral ... report sent`，再出现 `UHID_DESTROY` / `fd closed`，退出码 130，之后 `dumpsys input` 中无设备。`SIGKILL` 无法被进程捕获，但内核会在 fd 关闭时销毁 uhid 设备并让 input 核心释放按键；这是最后一道兜底，不作为正常路径。

## 6. 自动脚本验证

```powershell
cd D:\Project\CodingMe\breezekeys
.\tools\verify\phase1.ps1 -Hold 12
```

- 运行前务必先在手机上聚焦输入框；脚本提示开始后注意看屏幕。
- 脚本内部执行：`adb push` → `chmod 755` → 设备端启动 `uhid_smoke_test --hold 12` → 第 3 秒抓取 `dumpsys input | grep -F 'Shizuku Virtual'` → 等待进程退出 → 拉取退出码、日志、dumpsys 摘录并断言。
- 期望末尾输出 4 个 `PASS` 与 `[verify] PASS`，退出码 0。

## 7. 退出码

| 退出码 | 含义 |
|---|---|
| 0 | 成功（打字、画框、释放、销毁全部完成） |
| 2 | 参数错误 |
| 3 | `open("/dev/uhid", O_RDWR \| O_CLOEXEC)` 失败 |
| 4 | `UHID_CREATE2` 写失败 |
| 5 | 等待 `UHID_START`+`UHID_OPEN` 超时 |
| 6 | HID 输入报告写入失败 |
| 7 | 清理阶段（全零/销毁/close）有失败 |
| 130 | 被 SIGINT/SIGTERM/SIGHUP 中断（仍执行完整释放流程） |

## 8. 故障排查

| 现象 | 可能原因 | 处理 |
|---|---|---|
| 退出码 3，`open(...) failed: Permission denied` | shell（uid 2000）或 SELinux 拒绝访问 `/dev/uhid` | `adb shell "ls -lZ /dev/uhid; getenforce"`。`0600 root:root` 或 SELinux 禁止 shell 访问时，免 Root 方案无法工作；换用允许 shell 访问 uhid 的 ROM/内核，或改用已 root 环境（超出本方案边界）。Phase 5 会在 App 内给出同样提示 |
| 退出码 3，`No such file or directory` | 内核未启用 `CONFIG_UHID` 或节点被 ROM 隐藏 | `adb shell "ls /dev/uhid; zcat /proc/config.gz 2>/dev/null \| grep UHID"`；无节点则设备不支持 |
| 退出码 4，`UHID_CREATE2 failed: Invalid argument` 等 | ROM 的 HID 栈不接受 `BUS_VIRTUAL` 或描述符 | 先试 `--bus usb`；仍失败记录错误并用 `getevent -pl`、`dmesg`（如可读）排查 |
| 退出码 5，设备一直未 `UHID_OPEN` | 节点创建成功但 Android InputReader 未打开该输入设备（部分 ROM 限制虚拟 HID） | 查看完整日志里 `UHID_START` 是否到达；`adb shell getevent -pl` 是否列出 `Shizuku Virtual *`；`adb shell dumpsys input` 是否出现；若 START 到但 OPEN 不到，多为 ROM 输入栈问题，尝试 `--bus usb` 并记录 ROM 型号 |
| 日志 `PASS` 但屏幕没出现 `ok` | 没有聚焦输入框、输入法/物理键盘设置拦截、或屏幕已锁定 | 打开“设置 → 搜索”聚焦输入框重试；看 `dumpsys input` 中键盘设备 `KeyboardType` 是否为 alphabetic；部分 ROM 需在“实体键盘”设置中启用 |
| 光标不动或没有指针 | 手机未显示鼠标指针（部分手机 ROM 对相对鼠标支持有限），或设备未 OPEN | 先用实体 USB/蓝牙鼠标确认该 ROM 是否显示指针；`getevent -pl` 确认鼠标设备含 `REL_X/REL_Y`；Phase 4 会补充 ROM 兼容说明 |
| 有字符但卡住 / 连击 | 进程被强杀/异常退出导致未走释放流程 | 本工具所有可控退出路径都先发全零报告；`SIGKILL` 由内核销毁设备兜底。重跑仍异常时抓完整日志 |
| 看不到 `UHID_OUTPUT` | 正常：只有 LED 状态变化（如 Caps Lock）时内核才下发 | 不是故障 |
| 首次运行日志 PASS 但屏幕没出现 `ok` | 系统通知输入法"硬件键盘已连接"，输入法重建视图的瞬间可能吞掉最早按键（HUAWEI EMUI + 搜狗输入法实测遇到） | 用 `--hold 4` 以上让输入法稳定后再发送，或重跑一次；`getevent -l` 若能看到 `KEY_O/KEY_K` 说明 HID 链路正常 |
| 截图看不到鼠标指针 | 许多 ROM 的 `screencap` 不包含硬件光标图层 | 用 `pointer_location` + `--drag --step-pause-ms 800` 观察指针位置条与轨迹，或用 `getevent -lt` 看 `REL_X/REL_Y` |
| `adb: no devices/emulators found` | 未连接/未授权/驱动问题 | `adb devices`、重新插拔、确认 USB 调试授权 |

## 9. 真机实测记录（2026-12-22）

测试设备：HUAWEI BKL-AL20（荣耀 V10），Android 10 / API 29，EMUI 10.0.0.179，SELinux Enforcing，Sogou 输入法，adb 无线连接；`shell`（uid 2000）属于 `uhid` 组，`/dev/uhid` 为 `crw-rw---- uhid:uhid`。

| 项目 | 结果 |
|---|---|
| `open("/dev/uhid")` + 双 `UHID_CREATE2` | 通过；`dumpsys input` 显示 `Device 30: Shizuku Virtual Keyboard`（Sources `0x101`，KeyboardType 2 alphabetic）与 `Device 31: Shizuku Virtual Mouse`（Sources `0x2002`，Cursor Input Mapper mode pointer） |
| 键盘打字 `ok` | 通过；Settings 搜索框获得焦点时，`uiautomator dump` 读到 EditText `text="ok"`，搜狗候选栏显示 `ok / OK / okay / Oklahoma / on`，并出现 "Chromebook" 搜索结果 |
| 内核键值 | `getevent -lt`：`KEY_O DOWN/UP`、`KEY_K DOWN/UP`（`MSC_SCAN 0x70012 / 0x7000e`） |
| 鼠标正方形 | 通过；`getevent -lt` 依次出现 `REL_X 0x50`、`REL_Y 0x50`、`REL_X -0x50`、`REL_Y -0x50`；`pointer_location` 覆盖层显示指针从 `(539.5, 1079.5)` 到 `(619.5, 1159.5)` 再回到起点并留下 80×80px 正方形轨迹；`--click` 在最终位置触发一次左键按下/释放 |
| 自动验证脚本 `tools\verify\phase1.ps1 -Hold 12 -SnapshotAt 4` | 通过：4 项断言全部 PASS，退出码 0，随后 EditText `text="ok"` |
| 退出后卸载 | 通过：`dumpsys input \| grep -F 'Shizuku Virtual'` 无匹配（退出码 1），`getevent` 显示设备节点被移除 |
| `SIGTERM` 中断（`--hold 30`，3s 后 kill） | 通过：先两条 `neutral ... report sent`，再两条 `UHID_DESTROY` / `fd closed`，退出码 130，设备从 `dumpsys input` 消失 |
| `--bus usb` 回退 | 通过：日志 `bus=0x03`，设备正常创建/打开/销毁 |

**实测注意点（EMUI + 搜狗输入法）**：虚拟键盘接入时系统会通知输入法"硬件键盘已连接"，搜狗输入法会重建输入视图；首次接入的极短窗口内输入可能被输入法状态切换吞掉。`--hold` 保持数秒后再发送、或重跑一次即可稳定输入；实体的 `input keyevent` 注入同样落入了搜狗的组合输入缓冲，说明这是输入法行为而非 HID 链路问题。Phase 4 将用真实物理键盘继续验证中文候选条。

## 10. 本阶段硬性约束核对

- 双设备分别 `open("/dev/uhid", O_RDWR | O_CLOEXEC)`，描述符独立（63B / 79B）。
- 所有 `uhid_event` 由 C 直接引用 `<linux/uhid.h>` 构造并整结构体写入；无 Kotlin/Java 参与。
- reader 循环用 `poll()` 消费 `START/OPEN/OUTPUT/GET_REPORT/CLOSE/STOP`，`GET_REPORT` 回复全零报告。
- 释放顺序统一在 `cleanup_devices()`：全零 8B/7B → 内核消费间隔 → `UHID_DESTROY` → `close`；出错与信号路径同样执行。
- 设备元信息：`vendor=0x1209`，`product=0x0001/0x0002`，默认 `bus=0x06`，可切换 `0x03`。
