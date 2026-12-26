package com.codingme.wifihid.control.ui

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ActivityInfo
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Devices
import androidx.compose.material.icons.rounded.Home
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Wifi
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.viewmodel.compose.viewModel
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.NavGraph.Companion.findStartDestination
import androidx.navigation.compose.currentBackStackEntryAsState
import androidx.navigation.compose.rememberNavController
import androidx.navigation.navArgument
import com.codingme.wifihid.control.model.BleLinkState
import com.codingme.wifihid.control.model.HostTab
import com.codingme.wifihid.control.model.ToastEvent
import com.codingme.wifihid.control.ui.components.BleReconnectBanner
import com.codingme.wifihid.control.ui.components.ConfirmDialog
import com.codingme.wifihid.control.ui.components.ToastHost
import com.codingme.wifihid.control.ui.screens.DashboardScreen
import com.codingme.wifihid.control.ui.screens.FirmwareScreen
import com.codingme.wifihid.control.ui.screens.HostsScreen
import com.codingme.wifihid.control.ui.screens.KeyboardScreen
import com.codingme.wifihid.control.ui.screens.QuickSwitchScreen
import com.codingme.wifihid.control.ui.screens.ScanScreen
import com.codingme.wifihid.control.ui.screens.SettingsScreen
import com.codingme.wifihid.control.ui.screens.WifiScreen
import com.codingme.wifihid.control.ui.theme.HbColors
import com.codingme.wifihid.control.ui.theme.NotoScFamily
import com.codingme.wifihid.control.vm.ControlViewModel
import kotlinx.coroutines.delay

object Routes {
    const val SCAN = "scan"
    const val DASHBOARD = "dashboard"
    const val WIFI = "wifi"
    const val KEYBOARD = "keyboard"
    const val HOSTS_PATTERN = "hosts?tab={tab}"
    const val QUICK_SWITCH = "quick-switch"
    const val SETTINGS = "settings"
    const val FIRMWARE = "firmware"

    fun hosts(tab: HostTab): String = "hosts?tab=${tab.route}"
}

/**
 * Root composable: Scaffold + NavHost (7 pages), floating 4-tab bottom bar
 * (首页 / 配网 / 键盘 / 主机), BLE reconnect banner, offline / auth-failed host
 * dialog, toast host and the double-confirm factory reset flow.
 */
@Composable
fun ControlApp(vm: ControlViewModel = viewModel()) {
    val state by vm.state.collectAsState()
    val pairState by vm.pairState.collectAsState()
    val logs by vm.logs.collectAsState()

    val navController = rememberNavController()
    val backStackEntry by navController.currentBackStackEntryAsState()
    val pattern = backStackEntry?.destination?.route ?: Routes.SCAN
    val currentBase = if (pattern.startsWith("hosts")) "hosts" else pattern
    val showChrome = currentBase == Routes.DASHBOARD ||
        currentBase == Routes.WIFI ||
        currentBase == Routes.KEYBOARD ||
        currentBase == "hosts"

    // The quick-switch panel is a landscape control desk. Keep the activity
    // alive (configChanges in the manifest) and restore portrait on exit.
    val context = LocalContext.current
    val activity = remember(context) { context.findActivity() }
    LaunchedEffect(currentBase) {
        activity?.requestedOrientation =
            if (currentBase == Routes.QUICK_SWITCH) ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
            else ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
    }
    DisposableEffect(Unit) {
        onDispose {
            activity?.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        }
    }

    var toast by remember { mutableStateOf<ToastEvent?>(null) }

    fun showLocalToast(text: String) {
        toast = ToastEvent(System.nanoTime(), text)
    }

    fun goTab(route: String) {
        // Keep a predictable back stack: [dashboard] or [dashboard, currentTab].
        // (saveState/restoreState previously restored stale host-tab entries when
        // returning to the dashboard from the hosts hub.)
        val toDashboard = route == Routes.DASHBOARD
        navController.navigate(route) {
            popUpTo(Routes.DASHBOARD) { inclusive = toDashboard }
            launchSingleTop = true
        }
    }

    fun goHosts(tab: HostTab) {
        navController.navigate(Routes.hosts(tab)) {
            popUpTo(Routes.DASHBOARD) { inclusive = false }
            launchSingleTop = true
        }
    }

    fun goScanRoot() {
        if (!navController.popBackStack(Routes.SCAN, inclusive = false)) {
            navController.navigate(Routes.SCAN) {
                popUpTo(Routes.DASHBOARD) { inclusive = true }
                launchSingleTop = true
            }
        }
    }

    // Global toast stream from the ViewModel.
    LaunchedEffect(Unit) {
        vm.toasts.collect { event -> toast = event }
    }
    LaunchedEffect(toast?.id) {
        val current = toast ?: return@LaunchedEffect
        delay(2300)
        if (toast?.id == current.id) toast = null
    }

    // Factory reset finished → fresh dashboard at the top (device is S1 again) + toast.
    LaunchedEffect(Unit) {
        vm.factoryResetDone.collect {
            navController.navigate(Routes.DASHBOARD) {
                popUpTo(navController.graph.findStartDestination().id) { inclusive = true }
                launchSingleTop = true
            }
            showLocalToast("已恢复出厂设置，设备回到 S1")
        }
    }

    // Flow A: entering the dashboard automatically once the BLE link is up.
    LaunchedEffect(state.ble) {
        if (state.ble == BleLinkState.Connected && pattern == Routes.SCAN) {
            navController.navigate(Routes.DASHBOARD) {
                popUpTo(Routes.SCAN) { inclusive = true }
                launchSingleTop = true
            }
        }
    }

    Box(modifier = Modifier.fillMaxSize().background(BreezeTheme.colors.background)) {
        Scaffold(
            containerColor = BreezeTheme.colors.background,
            contentWindowInsets = WindowInsets.safeDrawing,
        ) { inner ->
            Box(modifier = Modifier.fillMaxSize().padding(inner)) {
                Column(modifier = Modifier.fillMaxSize()) {
                    // Global BLE reconnect banner on every page except the scan/connect page itself.
                    if (pattern != Routes.SCAN && pattern != Routes.QUICK_SWITCH &&
                        state.ble != BleLinkState.Connected
                    ) {
                        BleReconnectBanner(
                            link = state.ble,
                            message = state.bleError.takeUnless { it.isNullOrBlank() },
                            onReconnect = { vm.reconnectBle() },
                        )
                    }

                    NavHost(
                        navController = navController,
                        startDestination = Routes.SCAN,
                        modifier = Modifier.fillMaxSize(),
                    ) {
                        composable(Routes.SCAN) {
                            ScanScreen(
                                state = state,
                                onScan = { vm.scanBle() },
                                onStopScan = { vm.stopBleScan() },
                                onConnect = { vm.connectBle(it) },
                                onDisconnect = { vm.disconnectBle() },
                                onReconnect = { vm.reconnectBle() },
                                onSetMockMode = { vm.setMockMode(it) },
                                onEnterConsole = {
                                    val popped = navController.popBackStack(Routes.DASHBOARD, inclusive = false)
                                    if (!popped) {
                                        navController.navigate(Routes.DASHBOARD) {
                                            popUpTo(Routes.SCAN) { inclusive = true }
                                        }
                                    }
                                },
                                onOpenSettings = { navController.navigate(Routes.SETTINGS) },
                                onClearError = { vm.clearBleError() },
                            )
                        }

                        composable(Routes.DASHBOARD) {
                            DashboardScreen(
                                state = state,
                                onCapsuleClick = { navController.navigate(Routes.SCAN) },
                                onSettings = { navController.navigate(Routes.SETTINGS) },
                                onGoWifi = { goTab(Routes.WIFI) },
                                onGoKeyboard = { goTab(Routes.KEYBOARD) },
                                onGoHostsDiscover = { goHosts(HostTab.Discover) },
                                onGoHostsManage = { goHosts(HostTab.Manage) },
                                onUseHost = { vm.useHost(it) },
                                onOpenQuickSwitch = { navController.navigate(Routes.QUICK_SWITCH) },
                            )
                        }

                        composable(Routes.WIFI) {
                            WifiScreen(
                                state = state,
                                onScan = { vm.wifiScan() },
                                onConnect = { ssid, password -> vm.wifiConnect(ssid, password) },
                                onForget = { vm.wifiForget() },
                                onSettings = { navController.navigate(Routes.SETTINGS) },
                            )
                        }

                        composable(Routes.KEYBOARD) {
                            KeyboardScreen(
                                state = state,
                                onScan = { vm.kbdScan() },
                                onConnect = { vm.kbdConnect(it) },
                                onDisconnect = { vm.kbdDisconnect() },
                                onForget = { vm.kbdForget() },
                                onRepair = { vm.kbdRepair() },
                                onSettings = { navController.navigate(Routes.SETTINGS) },
                                onSendText = { vm.sendText(it) },
                                onStopText = { vm.stopText() },
                            )
                        }

                        composable(
                            route = Routes.HOSTS_PATTERN,
                            arguments = listOf(
                                navArgument("tab") {
                                    type = NavType.StringType
                                    defaultValue = HostTab.Discover.route
                                },
                            ),
                        ) { entry ->
                            val tab = HostTab.entries.firstOrNull { it.route == entry.arguments?.getString("tab") }
                                ?: HostTab.Discover
                            HostsScreen(
                                state = state,
                                pairState = pairState,
                                initialTab = tab,
                                onScan = { vm.hostScan() },
                                onPair = { host, port, psk, name, bus, enc, autoConnect ->
                                    vm.hostPair(host, port, psk, name, bus, enc, autoConnect)
                                },
                                onConsumePairDone = { vm.consumePairDone() },
                                onResetPairState = { vm.resetPairState() },
                                onConnect = { vm.hostConnect(it) },
                                onDisconnect = { vm.hostDisconnect(it) },
                                onDelete = { vm.hostDelete(it) },
                                onUse = { vm.useHost(it) },
                                onSwap = { from, to -> vm.swapHosts(from, to) },
                                onGoWifi = { goTab(Routes.WIFI) },
                                onOpenQuickSwitch = { navController.navigate(Routes.QUICK_SWITCH) },
                                onSettings = { navController.navigate(Routes.SETTINGS) },
                            )
                        }

                        composable(Routes.QUICK_SWITCH) {
                            QuickSwitchScreen(
                                state = state,
                                onUse = { vm.useHost(it) },
                                onSwap = { from, to -> vm.swapHosts(from, to) },
                                onClose = { navController.popBackStack() },
                                onGoHosts = { goHosts(HostTab.Manage) },
                            )
                        }

                        composable(Routes.SETTINGS) {
                            SettingsScreen(
                                state = state,
                                logs = logs,
                                onBack = { navController.popBackStack() },
                                onDisconnectBle = {
                                    vm.disconnectBle()
                                    goScanRoot()
                                },
                                onReboot = { vm.rebootDevice() },
                                onFactoryReset = { vm.factoryReset() },
                                onSetScenarios = { vm.setMockScenarios(it) },
                                onSimulateDrop = { vm.simulateBleDrop() },
                                onClearLogs = { vm.clearLogs() },
                                onOpenFirmware = { navController.navigate(Routes.FIRMWARE) { launchSingleTop = true } },
                            )
                        }

                        composable(Routes.FIRMWARE) {
                            FirmwareScreen(
                                state = state,
                                manifestUrl = vm.otaManifestUrl(),
                                onBack = { navController.popBackStack() },
                                onCheck = { vm.checkFirmware(it) },
                                onStart = { vm.startFirmware(it) },
                                onCancel = { vm.cancelFirmware() },
                                onSetOutcome = {
                                    vm.setMockScenarios(state.mockScenarios.copy(otaOutcome = it))
                                },
                            )
                        }
                    }
                }

                if (showChrome) {
                    HbBottomBar(
                        currentBase = currentBase,
                        onSelect = { route ->
                            if (route == "hosts") goTab(Routes.hosts(HostTab.Discover)) else goTab(route)
                        },
                        modifier = Modifier.align(Alignment.BottomCenter),
                    )
                }

                ToastHost(
                    toast = toast,
                    modifier = Modifier
                        .align(Alignment.BottomCenter)
                        .padding(bottom = if (showChrome) 92.dp else 24.dp),
                )
            }
        }
    }

    // Host offline / auth-failed prompt (triggered by useHost errors).
    val prompt = state.offlinePrompt
    if (prompt != null) {
        if (prompt.authFailed) {
            ConfirmDialog(
                title = "认证失败 · 需重新配对",
                body = "「${prompt.name}」的 PSK 已失效（例如手机桥接服务重启后轮换了 PSK）。请重新扫码或粘贴新的配对 URI，完成后即可切换。",
                confirmText = "去重新配对",
                onConfirm = {
                    vm.dismissOfflinePrompt()
                    goHosts(HostTab.Discover)
                },
                onDismiss = { vm.dismissOfflinePrompt() },
            )
        } else {
            ConfirmDialog(
                title = "目标离线",
                body = "「${prompt.name}」当前不在线。可以先重连它并立即切换过去；重连期间当前活动主机保持可用。",
                confirmText = "重连并切换",
                onConfirm = { vm.connectAndUse(prompt.index) },
                onDismiss = { vm.dismissOfflinePrompt() },
            )
        }
    }
}

private data class BottomTab(val route: String, val label: String, val icon: ImageVector)

@Composable
private fun HbBottomBar(
    currentBase: String,
    onSelect: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val tabs = listOf(
        BottomTab(Routes.DASHBOARD, "首页", Icons.Rounded.Home),
        BottomTab(Routes.WIFI, "配网", Icons.Rounded.Wifi),
        BottomTab(Routes.KEYBOARD, "键盘", Icons.Rounded.Keyboard),
        BottomTab("hosts", "主机", Icons.Rounded.Devices),
    )
    val shape = RoundedCornerShape(26.dp)
    Row(
        modifier = modifier
            .padding(horizontal = 16.dp, vertical = 10.dp)
            .fillMaxWidth()
            .shadow(
                elevation = 12.dp,
                shape = shape,
                ambientColor = Color(0x14000000),
                spotColor = Color(0x1A000000),
            )
            .clip(shape)
            .background(BreezeTheme.colors.surface)
            .border(1.dp, BreezeTheme.colors.border, shape)
            .padding(horizontal = 8.dp, vertical = 7.dp),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        tabs.forEach { tab ->
            val selected = currentBase == tab.route
            Column(
                modifier = Modifier
                    .weight(1f)
                    .clip(RoundedCornerShape(18.dp))
                    .clickable { onSelect(tab.route) }
                    .padding(vertical = 3.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Box(
                    modifier = Modifier
                        .width(46.dp)
                        .height(28.dp)
                        .clip(RoundedCornerShape(50))
                        .background(if (selected) BreezeTheme.colors.activeSurface else Color.Transparent),
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(
                        imageVector = tab.icon,
                        contentDescription = tab.label,
                        tint = if (selected) BreezeTheme.colors.brand else BreezeTheme.colors.onSurfaceVariant,
                        modifier = Modifier.size(20.dp),
                    )
                }
                Spacer(Modifier.height(2.dp))
                Text(
                    text = tab.label,
                    fontFamily = NotoScFamily,
                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                    fontSize = 11.sp,
                    color = if (selected) BreezeTheme.colors.onSurface else BreezeTheme.colors.onSurfaceVariant,
                )
            }
        }
    }
}

/** Unwrap Compose's context wrappers to the hosting Activity for orientation. */
private fun Context.findActivity(): Activity? {
    var ctx: Context = this
    while (ctx is ContextWrapper) {
        if (ctx is Activity) return ctx
        ctx = ctx.baseContext
    }
    return null
}
