package com.codingme.wifihid.control.ui.screens

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CloudDownload
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.codingme.wifihid.control.model.DeviceState
import com.codingme.wifihid.control.model.OtaOutcome
import com.codingme.wifihid.control.model.OtaPhase
import com.codingme.wifihid.control.model.offlineInProgress
import com.codingme.wifihid.control.ui.components.ConfirmDialog
import com.codingme.wifihid.control.ui.components.HbCard
import com.codingme.wifihid.control.ui.components.InfoRow
import com.codingme.wifihid.control.ui.components.PillBadge
import com.codingme.wifihid.control.ui.components.PrimaryButton
import com.codingme.wifihid.control.ui.components.ScreenHeader
import com.codingme.wifihid.control.ui.components.SecondaryButton
import com.codingme.wifihid.control.ui.components.SectionLabel
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.MonoSmallStyle
import com.codingme.wifihid.control.ui.theme.NotoScFamily

/**
 * Device firmware page: real version/partition lookup, HTTPS manifest check,
 * explicit confirmation, streamed download progress (bytes/percent from the
 * device), cancellation before the slot switch, and the persisted result
 * (success / failure / rollback) after the reboot.
 */
@Composable
fun FirmwareScreen(
    state: DeviceState,
    manifestUrl: String,
    onBack: () -> Unit,
    onCheck: (String) -> Unit,
    onStart: (String) -> Unit,
    onCancel: () -> Unit,
    onSetOutcome: (OtaOutcome) -> Unit = {},
) {
    val ota = state.device.ota
    val connected = state.connected
    val offlineOta = ota.offlineInProgress(connected)
    var url by remember { mutableStateOf(manifestUrl) }
    var showConfirm by remember { mutableStateOf(false) }

    if (showConfirm) {
        ConfirmDialog(
            title = "升级到 ${ota.targetVersion ?: "新版本"}？",
            body = "设备将经 HTTPS 下载并校验签名/哈希，写入非活动分区后重启。" +
                "升级期间键鼠输入会短暂中断，BLE 控制连接会断开并自动重连；" +
                "新固件首次启动自检失败会自动回滚到 ${ota.currentVersion.ifBlank { "当前版本" }}。",
            confirmText = "确认升级",
            onConfirm = {
                showConfirm = false
                onStart(url.trim())
            },
            onDismiss = { showConfirm = false },
        )
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp),
    ) {
        ScreenHeader(
            title = "设备固件",
            subtitle = "版本查询 · OTA 升级 · 完整性校验与回滚",
            onBack = onBack,
        )
        Spacer(Modifier.height(10.dp))

        if (offlineOta) {
            HbCard(
                modifier = Modifier.fillMaxWidth(),
                background = BreezeTheme.colors.warningBg,
                borderColor = BreezeTheme.colors.warningText.copy(alpha = 0.35f),
            ) {
                Text(
                    "设备正在离线升级",
                    fontFamily = NotoScFamily,
                    fontWeight = FontWeight.Bold,
                    fontSize = 16.sp,
                    color = BreezeTheme.colors.warningText,
                )
                Spacer(Modifier.height(4.dp))
                Text(
                    "控制连接已断开，升级与重启期间设备不会上报进度；重新连接后自动读取 ${ota.targetVersion ?: "新固件"} 的结果。" +
                        "此处不显示假进度，请不要断电或手动重启 ESP。",
                    fontFamily = NotoScFamily,
                    fontSize = 13.sp,
                    color = BreezeTheme.colors.warningText,
                    lineHeight = 20.sp,
                )
                Spacer(Modifier.height(6.dp))
                Text(
                    "最近已知阶段：${ota.state.label} · 目标 ${ota.targetVersion ?: "—"}",
                    style = MonoSmallStyle.copy(fontSize = 11.sp, color = BreezeTheme.colors.warningText.copy(alpha = 0.85f)),
                )
            }
            Spacer(Modifier.height(12.dp))
        }

        HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
            Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(
                        "当前运行 ${state.device.firmware}",
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.Bold,
                        fontSize = 18.sp,
                        color = BreezeTheme.colors.onSurface,
                    )
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "分区 ${state.device.partition ?: "—"} · 槽位 " +
                            (state.device.slotSize.takeIf { it > 0 }?.let { "${it / 1024} KB" } ?: "—"),
                        style = MonoSmallStyle.copy(color = BreezeTheme.colors.onSurfaceVariant, fontSize = 11.sp),
                    )
                }
                val badge = when (ota.state) {
                    OtaPhase.Success -> Triple(BreezeTheme.colors.successText, BreezeTheme.colors.successBg, "已升级")
                    OtaPhase.Failed -> Triple(BreezeTheme.colors.errorText, BreezeTheme.colors.errorBg, "失败")
                    OtaPhase.RolledBack -> Triple(BreezeTheme.colors.warningText, BreezeTheme.colors.warningBg, "已回滚")
                    OtaPhase.Idle -> Triple(BreezeTheme.colors.onSurfaceVariant, BreezeTheme.colors.background, "空闲")
                    else -> Triple(BreezeTheme.colors.brand, BreezeTheme.colors.activeSurface, ota.state.label)
                }
                PillBadge(badge.third, badge.first, badge.second, fontSize = 10)
            }
            Spacer(Modifier.height(10.dp))
            InfoRow("硬件", state.device.hardware ?: "—", mono = false)
            InfoRow("芯片", state.device.chip ?: "—", mono = true)
            InfoRow("固件构建", state.device.build ?: "—", mono = true)
            InfoRow("OTA 能力", if (ota.capable) "双分区 + 回滚已启用" else "无 OTA 分区", mono = false)
        }

        if (state.mockMode) {
            Spacer(Modifier.height(10.dp))
            val nextOutcome = when (state.mockScenarios.otaOutcome) {
                OtaOutcome.Success -> OtaOutcome.DownloadFailure
                OtaOutcome.DownloadFailure -> OtaOutcome.Rollback
                OtaOutcome.Rollback -> OtaOutcome.NoUpdate
                OtaOutcome.NoUpdate -> OtaOutcome.Success
            }
            SecondaryButton(
                text = "演示结果：${state.mockScenarios.otaOutcome.label}（点击切换）",
                onClick = { onSetOutcome(nextOutcome) },
                modifier = Modifier.fillMaxWidth(),
                height = 38.dp,
            )
        }

        if (!ota.capable) {
            Spacer(Modifier.height(12.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(14.dp)) {
                Text(
                    "该设备仍是旧的单应用分区表，普通 OTA 不能改写分区/bootloader。" +
                        "请按 docs/ota.md 的“首次 USB 迁移”一次烧录 A/B 分区包（NVS 配对信息保留）。",
                    fontFamily = NotoScFamily,
                    fontSize = 13.sp,
                    color = BreezeTheme.colors.warningText,
                    lineHeight = 20.sp,
                )
            }
        }

        Spacer(Modifier.height(16.dp))
        SectionLabel("更新来源")
        Spacer(Modifier.height(8.dp))
        OutlinedTextField(
            value = url,
            onValueChange = { url = it },
            modifier = Modifier.fillMaxWidth(),
            label = { Text("HTTPS manifest 地址（留空使用设备内置地址）", fontFamily = NotoScFamily) },
            singleLine = true,
            textStyle = MonoSmallStyle.copy(fontSize = 12.sp),
            shape = RoundedCornerShape(14.dp),
            colors = OutlinedTextFieldDefaults.colors(
                focusedBorderColor = BreezeTheme.colors.brand,
                unfocusedBorderColor = BreezeTheme.colors.border,
                focusedLabelColor = BreezeTheme.colors.brand,
            ),
        )
        Spacer(Modifier.height(12.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            SecondaryButton(
                text = "检查更新",
                onClick = { onCheck(url.trim()) },
                modifier = Modifier.weight(1f),
                enabled = connected && !ota.inProgress,
                icon = Icons.Rounded.Refresh,
            )
            PrimaryButton(
                text = if (ota.available) "升级到 ${ota.targetVersion ?: "新版本"}" else "升级",
                onClick = { showConfirm = true },
                modifier = Modifier.weight(1f),
                enabled = connected && ota.available && !ota.inProgress && ota.capable,
                icon = Icons.Rounded.CloudDownload,
            )
        }

        if (connected && (ota.inProgress || ota.percent > 0)) {
            Spacer(Modifier.height(16.dp))
            SectionLabel("升级状态")
            Spacer(Modifier.height(8.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
                Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                    Text(
                        ota.state.label,
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.Bold,
                        fontSize = 16.sp,
                        color = BreezeTheme.colors.onSurface,
                    )
                    Spacer(Modifier.weight(1f))
                    Text(
                        "${ota.percent}%",
                        fontFamily = NotoScFamily,
                        fontWeight = FontWeight.Bold,
                        fontSize = 16.sp,
                        color = BreezeTheme.colors.brand,
                    )
                }
                Spacer(Modifier.height(10.dp))
                LinearProgressIndicator(
                    progress = { ota.percent / 100f },
                    modifier = Modifier.fillMaxWidth().height(6.dp),
                    color = BreezeTheme.colors.brand,
                    trackColor = BreezeTheme.colors.activeSurface,
                )
                Spacer(Modifier.height(10.dp))
                InfoRow("已接收", ota.progressLabel.ifBlank { "—" }, mono = true)
                if (ota.targetVersion != null) InfoRow("目标版本", ota.targetVersion, mono = true)
                if (ota.attempt > 1) InfoRow("下载尝试", "第 ${ota.attempt} 次", mono = true)
                if (ota.canCancel) {
                    Spacer(Modifier.height(10.dp))
                    SecondaryButton(
                        text = "取消升级（仅下载阶段安全）",
                        onClick = onCancel,
                        modifier = Modifier.fillMaxWidth(),
                        contentColor = BreezeTheme.colors.errorText,
                        borderColor = BreezeTheme.colors.errorText.copy(alpha = 0.3f),
                    )
                }
            }
        }

        if (ota.available && ota.targetVersion != null) {
            Spacer(Modifier.height(16.dp))
            SectionLabel("新版本")
            Spacer(Modifier.height(8.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
                InfoRow("版本", ota.targetVersion, mono = true)
                InfoRow("通道", ota.channel ?: "—", mono = false)
                InfoRow(
                    "包体大小",
                    if (ota.totalBytes > 0) "${ota.totalBytes / 1024} KB" else "—",
                    mono = true,
                )
                if (!ota.notes.isNullOrBlank()) {
                    Spacer(Modifier.height(6.dp))
                    Text(
                        ota.notes,
                        fontFamily = NotoScFamily,
                        fontSize = 13.sp,
                        color = BreezeTheme.colors.onSurfaceVariant,
                        lineHeight = 20.sp,
                    )
                }
            }
        }

        if (ota.state == OtaPhase.Success || ota.state == OtaPhase.Failed ||
            ota.state == OtaPhase.RolledBack
        ) {
            Spacer(Modifier.height(16.dp))
            SectionLabel("最近一次结果")
            Spacer(Modifier.height(8.dp))
            HbCard(modifier = Modifier.fillMaxWidth(), padding = PaddingValues(16.dp)) {
                Text(
                    when (ota.state) {
                        OtaPhase.Success ->
                            "升级成功：${ota.currentVersion} 已在新固件启动并通过本地自检（NVS / Wi-Fi / BLE / 控制服务）。"
                        OtaPhase.RolledBack ->
                            "新固件未通过自检，bootloader 已自动回滚到 ${ota.currentVersion}；Wi-Fi、键盘配对与主机表均保留。"
                        else ->
                            "升级失败：${ota.errorMessage ?: ota.errorCode ?: "未知原因"}。旧固件仍在运行，可修正后重试。"
                    },
                    fontFamily = NotoScFamily,
                    fontSize = 13.sp,
                    color = when (ota.state) {
                        OtaPhase.Success -> BreezeTheme.colors.successText
                        OtaPhase.Failed, OtaPhase.RolledBack -> BreezeTheme.colors.errorText
                        else -> BreezeTheme.colors.onSurfaceVariant
                    },
                    lineHeight = 20.sp,
                )
                if (ota.errorMessage != null && ota.state != OtaPhase.Success) {
                    Spacer(Modifier.height(6.dp))
                    Text(
                        "${ota.errorCode ?: "error"} · ${ota.errorMessage}",
                        style = MonoSmallStyle.copy(fontSize = 11.sp, color = BreezeTheme.colors.onSurfaceVariant),
                    )
                }
            }
        }

        Spacer(Modifier.height(24.dp))
        Text(
            "设备在下载期间保持 BLE HID 与 Wi-Fi；写入的是非活动分区，" +
                "只有签名、芯片/硬件、长度与 SHA-256 全部通过后才切换启动分区。",
            fontFamily = NotoScFamily,
            fontSize = 12.sp,
            color = BreezeTheme.colors.muted,
            lineHeight = 18.sp,
        )
        Spacer(Modifier.height(24.dp))
    }
}
