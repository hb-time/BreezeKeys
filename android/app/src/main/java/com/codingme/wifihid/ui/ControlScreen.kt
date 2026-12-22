package com.codingme.wifihid.ui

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
import androidx.compose.foundation.text.selection.SelectionContainer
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
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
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
            StatusCard(
                state = state,
                host = host,
                wifiIp = wifiIp,
                onRequestPermission = onRequestPermission,
                onStart = onStart,
                onStop = onStop,
                onRefreshIp = onRefreshIp,
                onSelfCheck = onSelfCheck,
            )
            if (!running) {
                ConfigCard(
                    portInput = portInput,
                    useUsbBus = useUsbBus,
                    encrypt = encrypt,
                    onPortChange = onPortChange,
                    onUsbBusChange = onUsbBusChange,
                    onEncryptChange = onEncryptChange,
                )
            }
            if (uri != null && pskHex != null) {
                QrCard(uri = uri, pskHex = pskHex)
            }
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
private fun StatusCard(
    state: BridgeUiState,
    host: String,
    wifiIp: String?,
    onRequestPermission: () -> Unit,
    onStart: () -> Unit,
    onStop: () -> Unit,
    onRefreshIp: () -> Unit,
    onSelfCheck: () -> Unit,
) {
    val running = state.status.isRunning
    val ok = MaterialTheme.colorScheme.primary
    val warn = MaterialTheme.colorScheme.error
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
    val bridgeText = when {
        state.busy -> "处理中…"
        running -> "运行中"
        else -> "已停止"
    }
    val listenText = if (running) "$host:${state.status.port}" else "—"
    val clientText = when {
        !running -> "—"
        state.status.clientConnected -> "已连接 ${state.clientAddress}"
        else -> "等待客户端连接"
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

    SectionCard(title = "服务状态") {
        InfoRow("Shizuku", shizukuText, valueColor = if (state.binderAlive) ok else warn)
        InfoRow("权限", permText, valueColor = if (state.permissionGranted) ok else MaterialTheme.colorScheme.onSurface)
        InfoRow("桥接服务", bridgeText, valueColor = if (running) ok else MaterialTheme.colorScheme.onSurface)
        InfoRow("监听地址", listenText, mono = running)
        InfoRow("客户端", clientText)
        InfoRow("虚拟设备", deviceText)
        InfoRow(
            "环境自检",
            selfCheckText,
            valueColor = when {
                selfCheckCode == null -> MaterialTheme.colorScheme.onSurface
                selfCheckPassed -> ok
                else -> warn
            },
        )
        if (selfCheckCode != null) {
            Text(
                text = state.selfCheckMessage,
                style = MaterialTheme.typography.bodySmall,
                color = if (selfCheckPassed) MaterialTheme.colorScheme.onSurfaceVariant else warn,
                modifier = Modifier.padding(start = 88.dp, bottom = 4.dp),
            )
        }
        if (!running && wifiIp == null && state.permissionGranted) {
            InfoRow("本机 IP", "未找到 Wi-Fi IPv4 地址，请连接 Wi-Fi", valueColor = warn)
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

        Spacer(Modifier.height(12.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            if (state.binderAlive && !state.permissionGranted) {
                Button(onClick = onRequestPermission, enabled = !state.permissionPending) {
                    Text(if (state.permissionPending) "等待授权…" else "授权 Shizuku")
                }
            }
            if (running) {
                Button(
                    onClick = onStop,
                    enabled = !state.busy,
                    colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error),
                ) {
                    Text(if (state.busy) "停止中…" else "停止服务")
                }
            } else {
                Button(
                    onClick = onStart,
                    enabled = state.binderAlive && state.permissionGranted && !state.busy,
                ) {
                    Text(if (state.busy) "启动中…" else "启动服务")
                }
            }
            TextButton(onClick = onRefreshIp) { Text("刷新 IP") }
            TextButton(onClick = onSelfCheck) { Text("环境自检") }
        }

        if (!state.binderAlive) {
            Spacer(Modifier.height(4.dp))
            Text(
                "未检测到 Shizuku 服务：请先安装 Shizuku 并启动它（无线调试 / adb 启动方式见 docs/verify-phase3.md）。",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        } else if (!state.permissionGranted && !state.permissionPending) {
            Spacer(Modifier.height(4.dp))
            Text(
                "需要先授予 Shizuku 权限：点击“授权 Shizuku”并在弹窗中允许。",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun ConfigCard(
    portInput: String,
    useUsbBus: Boolean,
    encrypt: Boolean,
    onPortChange: (String) -> Unit,
    onUsbBusChange: (Boolean) -> Unit,
    onEncryptChange: (Boolean) -> Unit,
) {
    val portValid = portInput.toIntOrNull()?.let { it in 1024..65535 } == true

    SectionCard(title = "启动设置") {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            OutlinedTextField(
                value = portInput,
                onValueChange = onPortChange,
                label = { Text("监听端口") },
                singleLine = true,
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
            Switch(checked = useUsbBus, onCheckedChange = onUsbBusChange)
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
            Switch(checked = encrypt, onCheckedChange = onEncryptChange)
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
        SelectionContainer {
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(
                    text = uri,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    lineHeight = 15.sp,
                )
                Text(
                    text = "PSK: $pskHex",
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    lineHeight = 15.sp,
                )
            }
        }
        Spacer(Modifier.height(8.dp))
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            OutlinedButton(onClick = { clipboard.setText(AnnotatedString(uri)) }) {
                Text("复制连接 URI")
            }
            Text(
                "URI 含明文 PSK，仅限可信局域网",
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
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
