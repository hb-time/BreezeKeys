package com.codingme.wifihid.ui

/**
 * In-app guidance for starting Shizuku and keeping the bridge alive on ROMs
 * that are known to be restrictive (HyperOS/MIUI, ColorOS, OriginOS, EMUI).
 * Shown as a scrollable dialog from the control screen.
 */
object RomGuide {

    data class Section(val title: String, val body: String)

    val sections: List<Section> = listOf(
        Section(
            "通用要求",
            "• Android 10+；手机与电脑连接同一 Wi-Fi（建议 5 GHz，关闭 AP 隔离 / 访客网络）。\n" +
                "• Shizuku 正在运行（uid 2000 shell 或 root），并在本应用内授权。\n" +
                "• 运行期间本应用会显示常驻通知并持有 WifiLock / Partial WakeLock，以保持低延迟与后台存活。",
        ),
        Section(
            "MIUI / HyperOS（小米、红米）",
            "• 开发者选项开启「USB 调试（安全设置）」（允许通过 USB 调试修改权限或模拟点击），否则 Shizuku 无法以 shell 身份运行。\n" +
                "• 开启「无线调试」后，在 Shizuku 中选择「通过无线调试启动」，按提示输入配对码（Android 11+）。\n" +
                "• 关闭「监控 ADB 安装应用」或允许「USB 安装」；在应用管理中将 Shizuku 与 BreezeKeys 设为「省电策略：无限制」并允许自启动。",
        ),
        Section(
            "ColorOS / realme UI（OPPO、一加、realme）",
            "• 开发者选项打开「USB 调试（安全设置）」与「禁止权限监控」（若有）。\n" +
                "• 无线调试配对后由 Shizuku 启动；在「应用管理 → BreezeKeys → 耗电管理」选择「允许完全后台行为」。\n" +
                "• 系统「应用安装校验 / 纯净模式」可能拦截第三方 APK：暂时关闭后再安装，或使用 adb push + pm install。",
        ),
        Section(
            "OriginOS / Funtouch OS（vivo、iQOO）",
            "• 开发者选项开启「USB 调试（安全设置）」；部分机型需要登录 vivo 账号并插入 SIM 卡。\n" +
                "• 电池设置中将 Shizuku 与 BreezeKeys 设为「允许高耗电 / 后台高耗电」。\n" +
                "• 无线调试端口在重启后会变化，请在 Shizuku 内重新配对启动。",
        ),
        Section(
            "EMUI / HarmonyOS（华为、荣耀）",
            "• 开发者选项打开「仅充电模式下允许 ADB 调试」（部分版本默认即可）。\n" +
                "• 用 adb install 安装 APK 会被路由到华为应用市场安全检测（滑块验证）；改用「adb push 到 /data/local/tmp + adb shell pm install -r -t」可直接安装。\n" +
                "• 在「应用启动管理」中将 Shizuku 与 BreezeKeys 设为手动管理并全部允许；锁屏后系统休眠较短，建议接入电源或调长休眠时间。",
        ),
        Section(
            "原生 Android / Pixel / 其它",
            "• 开发者选项 → 无线调试 → 使用配对码配对设备；在 Shizuku 中选择无线调试启动。\n" +
                "• 关闭对 Shizuku 与 BreezeKeys 的电池优化。\n" +
                "• 若 ROM 不识别 BUS_VIRTUAL（虚拟 HID 创建失败），在「启动设置」中打开「使用 BUS_USB 回退」。",
        ),
        Section(
            "无线调试安全选项",
            "• Android 11+ 每次重新配对后旧的无线调试端口会失效，需要在 Shizuku 内重新启动服务。\n" +
                "• v1 明文模式：PSK 仅用于 HMAC-SHA256 挑战-应答鉴权，不加密击键内容，不要在公共 Wi-Fi 使用。\n" +
                "• 可在「启动设置」开启「会话加密（ChaCha20-Poly1305）」：URI 追加 enc=1，鉴权后整个会话加密（每连接独立密钥）；需配合新版 Host Sender。\n" +
                "• 服务只监听局域网；端口可在「启动设置」中修改，每次「启动服务」都会生成新的随机 PSK。",
        ),
        Section(
            "常见问题",
            "• 「环境自检」未通过：当前 Shizuku 身份无法打开 /dev/uhid（Permission denied）或节点不存在，需换用允许 shell(uid 2000) 访问 uhid 的设备 / 内核。\n" +
                "• 提示「Shizuku 服务未运行」：重新启动 Shizuku（无线调试或 Root）。\n" +
                "• 停止服务后二维码与 PSK 刷新：这是设计行为，旧 PSK 立即失效，需要用新二维码重新连接。",
        ),
    )
}
