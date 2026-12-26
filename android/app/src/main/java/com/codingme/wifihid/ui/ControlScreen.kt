package com.codingme.wifihid.ui

import android.widget.Toast
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.BuildConfig
import com.codingme.wifihid.model.BridgeStatus
import com.codingme.wifihid.net.ConnectionUri
import com.codingme.wifihid.shizuku.BridgeUiState

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ControlScreen(
    state: BridgeUiState,
    wifiIp: String?,
    portInput: String,
    useUsbBus: Boolean,
    encrypt: Boolean,
    onPortChange: (String) -> Unit,
    onUsbBusChange: (Boolean) -> Unit,
    onEncryptChange: (Boolean) -> Unit,
    onRequestPermission: () -> Unit,
    onStart: () -> Unit,
    onStop: () -> Unit,
    onRefreshIp: () -> Unit,
    onSelfCheck: () -> Unit,
    onOpenShizuku: () -> Unit,
) {
    val running = state.status.isRunning
    val host = wifiIp ?: "0.0.0.0"
    val pskHex = state.pskHex
    val uri = if (running && pskHex != null) {
        ConnectionUri.build(host, state.status.port, pskHex, state.status.bus == BridgeStatus.BUS_USB, encrypt)
    } else {
        null
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("BreezeKeys 无线键鼠") },
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.surfaceContainer,
                ),
            )
        },
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .verticalScroll(rememberScrollState())
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            ServiceHeroCard(
                state = state,
                host = host,
                wifiIp = wifiIp,
                onStart = onStart,
                onStop = onStop,
                onRefreshIp = onRefreshIp,
            )
            if (!state.binderAlive || !state.permissionGranted || state.permissionPending) {
                ShizukuRecoveryCard(
                    state = state,
                    onRequestPermission = onRequestPermission,
                    onOpenShizuku = onOpenShizuku,
                    onSelfCheck = onSelfCheck,
                )
            }
            if (uri != null && pskHex != null) {
                QrCard(uri = uri, pskHex = pskHex)
            }
            ConfigCard(
                portInput = portInput,
                useUsbBus = useUsbBus,
                encrypt = encrypt,
                enabled = !running,
                onPortChange = onPortChange,
                onUsbBusChange = onUsbBusChange,
                onEncryptChange = onEncryptChange,
            )
            DiagnosticsCard(state = state, onSelfCheck = onSelfCheck)
            if (running || state.status.totalConnections > 0) {
                StatsCard(state.status)
            }
            HowItWorksCard()
            RomGuideCard()
        }
    }
}

@Composable
private fun RomGuideCard() {
    var showDialog by remember { mutableStateOf(false) }

    SectionCard(title = "兼容与启动引导") {
        Text(
            "不同 ROM 对 Shizuku 启动方式、后台保活与安装校验的限制不同。"
                + "首次在 HyperOS / ColorOS / OriginOS / EMUI 等系统上使用时，请先查看对应步骤。",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(8.dp))
        OutlinedButton(onClick = { showDialog = true }) {
            Text("查看 ROM 启动引导")
        }
    }

    if (showDialog) {
        AlertDialog(
            onDismissRequest = { showDialog = false },
            confirmButton = {
                TextButton(onClick = { showDialog = false }) { Text("知道了") }
            },
            title = { Text("Shizuku 与 ROM 启动引导") },
            text = {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    RomGuide.sections.forEach { section ->
                        Column {
                            Text(
                                text = section.title,
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = section.body,
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                }
            },
        )
    }
}

@Composable
private fun ServiceHeroCard(
    state: BridgeUiState,
    host: String,
    wifiIp: String?,
    onStart: () -> Unit,
    onStop: () -> Unit,
    onRefreshIp: () -> Unit,
) {
    val running = state.status.isRunning
    val statusText = when {
        state.busy -> "处理中"
        running -> "运行中"
        else -> "已停止"
    }
    val statusBg = when {
        state.busy -> MaterialTheme.colorScheme.secondaryContainer
        running -> MaterialTheme.colorScheme.primary
        else -> MaterialTheme.colorScheme.surfaceContainerHighest
    }
    val statusFg = when {
        state.busy -> MaterialTheme.colorScheme.onSecondaryContainer
        running -> MaterialTheme.colorScheme.onPrimary
        else -> MaterialTheme.colorScheme.onSurfaceVariant
    }
    val clientText = when {
        !running -> "服务未启动"
        state.status.clientConnected -> state.clientAddress.ifBlank { "已连接" }
        else -> "等待客户端连接"
    }

    SectionCard(title = "接收服务") {
        Row(verticalAlignment = Alignment.CenterVertically) {
            StatusPill(statusText, statusBg, statusFg)
            Spacer(Modifier.weight(1f))
            Text(
                text = if (running) "$host:${state.status.port}" else "未监听",
                style = MaterialTheme.typography.bodySmall.copy(
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Medium,
                ),
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
            )
        }
        Spacer(Modifier.height(10.dp))
        InfoRow(
            "当前客户端",
            clientText,
            valueColor = if (state.status.clientConnected) MaterialTheme.colorScheme.primary else Color.Unspecified,
            mono = state.status.clientConnected,
        )
        if (!running && wifiIp == null && state.permissionGranted) {
            InfoRow("本机 IP", "未找到 Wi-Fi IPv4 地址", valueColor = MaterialTheme.colorScheme.error)
        }

        Spacer(Modifier.height(12.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            if (running) {
                Button(
                    onClick = onStop,
                    enabled = !state.busy,
                    modifier = Modifier.height(48.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = MaterialTheme.colorScheme.error,
                        contentColor = MaterialTheme.colorScheme.onError,
                    ),
                ) {
                    Text(if (state.busy) "停止中…" else "停止服务")
                }
            } else {
                Button(
                    onClick = onStart,
                    enabled = state.binderAlive && state.permissionGranted && !state.busy,
                    modifier = Modifier.height(48.dp),
                ) {
                    Text(if (state.busy) "启动中…" else "启动服务")
                }
            }
            OutlinedButton(onClick = onRefreshIp, modifier = Modifier.height(48.dp)) {
                Text("刷新 IP")
            }
        }
    }
}

@Composable
private fun StatusPill(text: String, background: Color, foreground: Color) {
    Surface(color = background, contentColor = foreground, shape = RoundedCornerShape(50)) {
        Text(
            text = text,
            style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.SemiBold),
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp),
        )
    }
}

@Composable
private fun ShizukuRecoveryCard(
    state: BridgeUiState,
    onRequestPermission: () -> Unit,
    onOpenShizuku: () -> Unit,
    onSelfCheck: () -> Unit,
) {
    var showSteps by remember { mutableStateOf(false) }
    val hint = when {
        !state.binderAlive -> "未检测到 Shizuku。请先安装并启动 Shizuku，再回到本页授权。"
        state.permissionPending -> "已在 Shizuku 弹出授权请求，请点击「允许」。"
        else -> "Shizuku 权限未授予，无法启动接收服务。"
    }

    SectionCard(title = "Shizuku 恢复") {
        Text(
            text = hint,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(10.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            if (!state.binderAlive) {
                Button(onClick = onOpenShizuku, modifier = Modifier.height(48.dp)) {
                    Text("打开 Shizuku")
                }
            } else if (!state.permissionGranted) {
                Button(
                    onClick = onRequestPermission,
                    enabled = !state.permissionPending,
                    modifier = Modifier.height(48.dp),
                ) {
                    Text(if (state.permissionPending) "等待授权…" else "重新授权")
                }
            }
            OutlinedButton(onClick = { showSteps = true }, modifier = Modifier.height(48.dp)) {
                Text("排查步骤")
            }
            TextButton(onClick = onSelfCheck, enabled = state.permissionGranted) {
                Text("环境自检")
            }
        }
    }

    if (showSteps) {
        AlertDialog(
            onDismissRequest = { showSteps = false },
            confirmButton = {
                TextButton(onClick = { showSteps = false }) { Text("知道了") }
            },
            title = { Text("Shizuku 排查步骤") },
            text = {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    RecoveryStep("1", "安装 Shizuku（moe.shizuku.privileged.api），并从应用内启动服务。")
                    RecoveryStep("2", "无线调试：开发者选项 → 无线调试 → 在 Shizuku 中按提示配对并启动；部分 ROM 需保持无线调试常开。")
                    RecoveryStep("3", "Root：在 Shizuku 设置中允许 Root 启动；或通过 adb 启动 Shizuku 服务（见 docs/verify-phase3.md）。")
                    RecoveryStep("4", "回到 BreezeKeys，点「重新授权」并在弹窗中允许；若仍失败，重启 Shizuku 后重试。")
                    RecoveryStep("5", "环境自检失败（/dev/uhid 不可读写）时，打开「高级设置」启用 BUS_USB 回退，或检查 ROM 的 SELinux 限制。")
                }
            },
        )
    }
}

@Composable
private fun RecoveryStep(index: String, text: String) {
    Row(verticalAlignment = Alignment.Top) {
        Text(
            text = index,
            style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.primary,
            modifier = Modifier.width(18.dp),
        )
        Text(
            text = text,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@Composable
private fun DiagnosticsCard(
    state: BridgeUiState,
    onSelfCheck: () -> Unit,
) {
    val clipboard = LocalClipboardManager.current
    val context = LocalContext.current
    val running = state.status.isRunning
    val selfCheckCode = state.selfCheckCode
    val selfCheckPassed = selfCheckCode == 0
    val selfCheckText = when {
        selfCheckCode == null -> "未检测"
        selfCheckPassed -> "通过：/dev/uhid 可读写"
        else -> "未通过（代码 $selfCheckCode）"
    }
    val shizukuText = when {
        !state.binderAlive -> "未运行"
        state.shizukuVersion >= 0 -> "已连接 · 服务版本 ${state.shizukuVersion}"
        else -> "已连接"
    }
    val permText = when {
        !state.binderAlive -> "—"
        state.permissionGranted -> "已授权"
        state.permissionPending -> "等待弹窗确认…"
        else -> "未授权"
    }
    val deviceText = when {
        !running -> "—"
        else -> buildString {
            append(if (state.status.keyboardEnabled) "键盘 开" else "键盘 关")
            append(" · ")
            append(if (state.status.mouseEnabled) "鼠标 开" else "鼠标 关")
            if (state.status.keyboardEnabled) append(" · LED ${state.status.ledText}")
        }
    }

    CollapsibleSectionCard(
        title = "诊断",
        summary = "Shizuku $shizukuText · 自检 $selfCheckText",
    ) {
        InfoRow(
            "Shizuku",
            shizukuText,
            valueColor = if (state.binderAlive) {
                MaterialTheme.colorScheme.primary
            } else {
                MaterialTheme.colorScheme.error
            },
        )
        InfoRow(
            "权限",
            permText,
            valueColor = if (state.permissionGranted) {
                MaterialTheme.colorScheme.primary
            } else {
                Color.Unspecified
            },
        )
        InfoRow("虚拟设备", deviceText)
        InfoRow(
            "环境自检",
            selfCheckText,
            valueColor = when {
                selfCheckCode == null -> Color.Unspecified
                selfCheckPassed -> MaterialTheme.colorScheme.primary
                else -> MaterialTheme.colorScheme.error
            },
        )
        if (selfCheckCode != null) {
            Text(
                text = state.selfCheckMessage,
                style = MaterialTheme.typography.bodySmall,
                color = if (selfCheckPassed) {
                    MaterialTheme.colorScheme.onSurfaceVariant
                } else {
                    MaterialTheme.colorScheme.error
                },
                modifier = Modifier.padding(start = 88.dp, bottom = 4.dp),
            )
        }
        if (state.lastMessage.isNotEmpty()) {
            Spacer(Modifier.height(8.dp))
            Surface(
                color = MaterialTheme.colorScheme.secondaryContainer,
                shape = RoundedCornerShape(8.dp),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text(
                    text = state.lastMessage,
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.padding(horizontal = 10.dp, vertical = 8.dp),
                )
            }
        }
        Spacer(Modifier.height(10.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(
                onClick = {
                    clipboard.setText(AnnotatedString(diagnosticSnapshot(state)))
                    Toast.makeText(context, "已复制脱敏诊断（不含 PSK / 地址）", Toast.LENGTH_SHORT).show()
                },
                modifier = Modifier.weight(1f).height(48.dp),
            ) {
                Text("复制脱敏诊断")
            }
            OutlinedButton(
                onClick = onSelfCheck,
                enabled = state.permissionGranted,
                modifier = Modifier.weight(1f).height(48.dp),
            ) {
                Text("环境自检")
            }
        }
    }
}

/** A support blob with no PSK, client IP or local IP. */
private fun diagnosticSnapshot(state: BridgeUiState): String = buildString {
    appendLine("BreezeKeys bridge ${BuildConfig.VERSION_NAME}")
    appendLine("shizuku.binder=${state.binderAlive}")
    appendLine("shizuku.version=${state.shizukuVersion}")
    appendLine(
        "shizuku.permission=" + when {
            !state.binderAlive -> "unavailable"
            state.permissionGranted -> "granted"
            state.permissionPending -> "pending"
            else -> "denied"
        },
    )
    appendLine("bridge.running=${state.status.isRunning}")
    appendLine("bridge.port=${state.status.port}")
    appendLine("bridge.bus=${if (state.status.bus == BridgeStatus.BUS_USB) "usb" else "virtual"}")
    appendLine("client.connected=${state.status.clientConnected}")
    appendLine("hid.keyboard=${state.status.keyboardEnabled}")
    appendLine("hid.mouse=${state.status.mouseEnabled}")
    appendLine("selfCheck=${state.selfCheckCode ?: "not_run"}")
    append("note.omitted=${if (state.lastMessage.isBlank()) "none" else "present"}")
}

@Composable
private fun ConfigCard(
    portInput: String,
    useUsbBus: Boolean,
    encrypt: Boolean,
    enabled: Boolean,
    onPortChange: (String) -> Unit,
    onUsbBusChange: (Boolean) -> Unit,
    onEncryptChange: (Boolean) -> Unit,
) {
    val portValid = portInput.toIntOrNull()?.let { it in 1024..65535 } == true

    CollapsibleSectionCard(
        title = "高级设置",
        summary = "端口 $portInput · ${if (useUsbBus) "BUS_USB" else "BUS_VIRTUAL"} · " +
            "加密${if (encrypt) "开" else "关"}" + if (enabled) "" else " · 运行中不可修改",
    ) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            OutlinedTextField(
                value = portInput,
                onValueChange = onPortChange,
                label = { Text("监听端口") },
                singleLine = true,
                enabled = enabled,
                isError = !portValid,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                supportingText = { if (!portValid) Text("范围 1024..65535") },
                modifier = Modifier.width(160.dp),
            )
            Column(Modifier.weight(1f)) {
                Text("虚拟 HID 总线", style = MaterialTheme.typography.bodyMedium)
                Text(
                    if (useUsbBus) "BUS_USB (0x03)" else "BUS_VIRTUAL (0x06)",
                    style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
        Spacer(Modifier.height(4.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("使用 BUS_USB 回退", style = MaterialTheme.typography.bodyMedium)
                Text(
                    "默认关闭。仅当 ROM 不识别 BUS_VIRTUAL、虚拟设备无法创建时开启。",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Switch(checked = useUsbBus, onCheckedChange = if (enabled) onUsbBusChange else null, enabled = enabled)
        }
        Spacer(Modifier.height(4.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("启用会话加密（ChaCha20-Poly1305）", style = MaterialTheme.typography.bodyMedium)
                Text(
                    "开启后二维码 URI 追加 enc=1：鉴权通过后整个会话改用 ChaCha20-Poly1305 加密记录层（每连接独立密钥）。"
                        + "关闭时为 v1 明文，兼容旧版发送端。",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Switch(checked = encrypt, onCheckedChange = if (enabled) onEncryptChange else null, enabled = enabled)
        }
        Spacer(Modifier.height(8.dp))
        Text(
            "每次启动都会用 SecureRandom 生成新的 32 字节 PSK，仅通过 AIDL 传给 UserService 一次；停止服务后立即从内存清除。",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@Composable
private fun QrCard(uri: String, pskHex: String) {
    val clipboard = LocalClipboardManager.current
    val context = LocalContext.current
    val qr = remember(uri) { QrCode.encode(uri, 720) }

    SectionCard(title = "扫码连接（Host Sender）") {
        Box(Modifier.fillMaxWidth(), contentAlignment = Alignment.Center) {
            if (qr != null) {
                Image(
                    bitmap = qr,
                    contentDescription = "连接二维码",
                    filterQuality = FilterQuality.None,
                    modifier = Modifier
                        .size(248.dp)
                        .clip(RoundedCornerShape(12.dp))
                        .background(Color.White)
                        .padding(8.dp),
                )
            } else {
                Text("二维码生成失败", color = MaterialTheme.colorScheme.error)
            }
        }
        Spacer(Modifier.height(8.dp))
        InfoRow("配对地址", uri.substringBefore("?"), mono = true)
        InfoRow("PSK", "•••• •••• •••• ${pskHex.takeLast(4)}", mono = true)
        Text(
            "完整配对密钥默认隐藏；复制内容包含敏感密钥，请勿分享给他人。",
            style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Spacer(Modifier.height(8.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            OutlinedButton(onClick = {
                clipboard.setText(AnnotatedString(uri))
                Toast.makeText(context, "已复制配对信息（含敏感密钥）", Toast.LENGTH_SHORT).show()
            }) {
                Text("复制配对信息")
            }
        }
    }
}

@Composable
private fun StatsCard(status: BridgeStatus) {
    val stats = listOf(
        "连接总数" to status.totalConnections,
        "鉴权成功" to status.authOk,
        "鉴权失败" to status.authFail,
        "鉴权超时" to status.authTimeouts,
        "协议错误" to status.protocolErrors,
        "心跳超时" to status.heartbeatTimeouts,
        "会话接管" to status.takeovers,
        "断开次数" to status.disconnects,
        "设备错误" to status.deviceErrors,
        "键盘报告" to status.keyboardReports,
        "鼠标报告" to status.mouseReports,
        "丢弃报告" to status.droppedReports,
        "LED 事件" to status.keyboardLedEvents,
    )

    SectionCard(title = "运行统计") {
        stats.chunked(2).forEach { pair ->
            Row(Modifier.fillMaxWidth()) {
                pair.forEach { (label, value) ->
                    StatCell(label = label, value = value.toString(), modifier = Modifier.weight(1f))
                }
                if (pair.size == 1) Spacer(Modifier.weight(1f))
            }
        }
    }
}

@Composable
private fun HowItWorksCard() {
    SectionCard(title = "说明") {
        Note("服务以 Shizuku UserService 身份（uid 2000 / shell）在独立进程运行；TCP 监听、HMAC-SHA256 鉴权、协议解析与 /dev/uhid 写入全部在该进程的 Native 层完成。")
        Note("App 只通过 AIDL 做启动 / 停止 / 状态查询，按键与鼠标数据不经过 Binder。")
        Note("键盘与鼠标是两个独立虚拟 HID 设备，由 Host Sender 通过 DEV_CONFIG 动态开关；只启用鼠标时不会影响屏幕软键盘。")
        Note("断连、5 秒心跳超时、关闭设备或停止服务时，先发送全零报告再销毁设备，避免卡键。")
        Note("运行期间本 App 通过前台通知保持绑定；请保持 Shizuku 在后台运行（无线调试或 Root 启动）。")
    }
}

@Composable
private fun SectionCard(title: String, content: @Composable ColumnScope.() -> Unit) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow),
    ) {
        Column(Modifier.padding(16.dp)) {
            Text(
                text = title,
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
            )
            Spacer(Modifier.height(10.dp))
            content()
        }
    }
}

@Composable
private fun CollapsibleSectionCard(
    title: String,
    summary: String,
    content: @Composable ColumnScope.() -> Unit,
) {
    var expanded by remember { mutableStateOf(false) }

    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow),
    ) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(
                        text = title,
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.SemiBold,
                    )
                    Text(
                        text = if (expanded) "详情" else summary,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                TextButton(onClick = { expanded = !expanded }) {
                    Text(if (expanded) "收起" else "展开")
                }
            }
            if (expanded) {
                Spacer(Modifier.height(10.dp))
                content()
            }
        }
    }
}

@Composable
private fun InfoRow(
    label: String,
    value: String,
    valueColor: Color = Color.Unspecified,
    mono: Boolean = false,
) {
    Row(Modifier.fillMaxWidth().padding(vertical = 4.dp), verticalAlignment = Alignment.Top) {
        Text(
            text = label,
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.width(88.dp),
        )
        Text(
            text = value,
            style = if (mono) {
                MaterialTheme.typography.bodyMedium.copy(fontFamily = FontFamily.Monospace)
            } else {
                MaterialTheme.typography.bodyMedium
            },
            color = valueColor,
            modifier = Modifier.weight(1f),
        )
    }
}

@Composable
private fun StatCell(label: String, value: String, modifier: Modifier = Modifier) {
    Column(modifier.padding(vertical = 4.dp)) {
        Text(
            text = value,
            style = MaterialTheme.typography.titleMedium,
            fontWeight = FontWeight.SemiBold,
        )
        Text(
            text = label,
            style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@Composable
private fun Note(text: String) {
    Text(
        text = text,
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = Modifier.padding(bottom = 6.dp),
    )
}
