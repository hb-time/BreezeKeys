package com.codingme.wifihid.shizuku

import android.content.ComponentName
import android.content.Context
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.os.IBinder
import android.util.Log
import com.codingme.wifihid.BuildConfig
import com.codingme.wifihid.bridge.IUhidBridge
import com.codingme.wifihid.model.BridgeStatus
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import rikka.shizuku.Shizuku
import java.security.SecureRandom
import java.util.concurrent.atomic.AtomicBoolean

/** Everything the control UI needs to render. */
data class BridgeUiState(
    val shizukuVersion: Int = -1,
    val binderAlive: Boolean = false,
    val permissionGranted: Boolean = false,
    val permissionPending: Boolean = false,
    val serviceBound: Boolean = false,
    val busy: Boolean = false,
    val status: BridgeStatus = BridgeStatus(),
    val clientAddress: String = "",
    val pskHex: String? = null,
    val lastMessage: String = "",
    /** Result of the /dev/uhid self-check run inside the UserService process; null = not run yet. */
    val selfCheckCode: Int? = null,
    val selfCheckMessage: String = "",
)

/**
 * App-process side of the bridge.
 *
 * Responsibilities:
 *  - track Shizuku binder / permission state,
 *  - bind and unbind the UserService (which runs as uid 2000 in its own process),
 *  - call start/stop once and poll getStatus() for the UI.
 *
 * HID data never goes through this class; the native server inside the
 * UserService talks to /dev/uhid directly.
 */
@Suppress("unused")
class ShizukuController(@Suppress("UNUSED_PARAMETER") context: Context) {

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val random = SecureRandom()

    private val _state = MutableStateFlow(BridgeUiState())
    val state: StateFlow<BridgeUiState> = _state.asStateFlow()

    // Shizuku identifies a user service by component + tag + version. Bump
    // BuildConfig.USER_SERVICE_VERSION whenever the service code changes so a
    // fresh process is created instead of reusing stale native code.
    private val serviceArgs = Shizuku.UserServiceArgs(
        ComponentName(BuildConfig.APPLICATION_ID, UhidUserService::class.java.name)
    )
        .daemon(true)
        .processNameSuffix("service")
        .debuggable(BuildConfig.DEBUG)
        .version(BuildConfig.USER_SERVICE_VERSION)

    @Volatile
    private var service: IUhidBridge? = null

    @Volatile
    private var connection: ServiceConnection? = null

    /** Raw PSK of the currently running bridge; wiped on stop. */
    @Volatile
    private var pskBytes: ByteArray? = null

    @Volatile
    private var foreground = false

    private val polling = AtomicBoolean(false)
    private val busy = AtomicBoolean(false)
    private val registered = AtomicBoolean(false)
    private val cleaningOrphan = AtomicBoolean(false)

    private val binderReceivedListener = Shizuku.OnBinderReceivedListener {
        Log.i(TAG, "Shizuku binder received")
        refreshShizukuState()
        cleanupOrphanService()
    }

    private val binderDeadListener = Shizuku.OnBinderDeadListener {
        Log.w(TAG, "Shizuku binder died")
        val hadKey = pskBytes != null
        service = null
        connection = null
        pskBytes?.fill(0)
        pskBytes = null
        _state.update {
            it.copy(
                binderAlive = false,
                permissionGranted = false,
                serviceBound = false,
                status = BridgeStatus(),
                clientAddress = "",
                pskHex = null,
                lastMessage = "Shizuku 服务已断开" + if (hadKey) "，无线键鼠已停止" else "",
            )
        }
    }

    private val permissionResultListener = Shizuku.OnRequestPermissionResultListener { requestCode, grantResult ->
        if (requestCode != PERMISSION_REQUEST_CODE) return@OnRequestPermissionResultListener
        val granted = grantResult == PackageManager.PERMISSION_GRANTED ||
            runCatching { Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED }.getOrDefault(false)
        Log.i(TAG, "Shizuku permission result: granted=$granted")
        _state.update {
            it.copy(
                permissionPending = false,
                permissionGranted = granted,
                lastMessage = if (granted) "" else "Shizuku 权限被拒绝，请再次点击授权",
            )
        }
    }

    // ---------------------------------------------------------------------
    // Lifecycle from the Activity
    // ---------------------------------------------------------------------

    fun register() {
        if (!registered.compareAndSet(false, true)) return
        Shizuku.addBinderReceivedListenerSticky(binderReceivedListener)
        Shizuku.addBinderDeadListener(binderDeadListener)
        Shizuku.addRequestPermissionResultListener(permissionResultListener)
        refreshShizukuState()
        startPolling()
        cleanupOrphanService()
    }

    fun unregister() {
        if (!registered.compareAndSet(true, false)) return
        runCatching { Shizuku.removeBinderReceivedListener(binderReceivedListener) }
        runCatching { Shizuku.removeBinderDeadListener(binderDeadListener) }
        runCatching { Shizuku.removeRequestPermissionResultListener(permissionResultListener) }
        polling.set(false)
        scope.cancel()
        // The UserService is daemon=true on purpose: input keeps working if
        // only the Activity goes away. The foreground KeepAliveService keeps
        // this app process alive; the next app start adopts/cleans leftovers.
    }

    /** Faster polling while the UI is visible; slower in the background. */
    fun setForeground(value: Boolean) {
        foreground = value
    }

    // ---------------------------------------------------------------------
    // Shizuku permission
    // ---------------------------------------------------------------------

    fun requestShizukuPermission() {
        val alive = runCatching { Shizuku.pingBinder() }.getOrDefault(false)
        if (!alive) {
            _state.update { it.copy(lastMessage = "Shizuku 服务未运行，请先安装并启动 Shizuku") }
            return
        }
        val granted = runCatching {
            Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED
        }.getOrDefault(false)
        if (granted) {
            _state.update { it.copy(permissionGranted = true, lastMessage = "") }
            return
        }
        try {
            _state.update {
                it.copy(permissionPending = true, lastMessage = "请在 Shizuku 弹窗中点击“允许”")
            }
            Shizuku.requestPermission(PERMISSION_REQUEST_CODE)
        } catch (t: Throwable) {
            Log.e(TAG, "requestPermission failed", t)
            _state.update {
                it.copy(permissionPending = false, lastMessage = "请求 Shizuku 权限失败：${t.message}")
            }
        }
    }

    // ---------------------------------------------------------------------
    // Start / stop the native server
    // ---------------------------------------------------------------------

    fun startBridge(port: Int, useUsbBus: Boolean) {
        if (port !in 1024..65535) {
            _state.update { it.copy(lastMessage = "端口必须在 1024..65535 之间") }
            return
        }
        if (!busy.compareAndSet(false, true)) return
        scope.launch {
            try {
                _state.update { it.copy(busy = true, lastMessage = "") }
                if (!Shizuku.pingBinder()) {
                    _state.update { it.copy(lastMessage = "Shizuku 服务未运行，请先启动 Shizuku（adb 或无线调试）") }
                    return@launch
                }
                if (Shizuku.checkSelfPermission() != PackageManager.PERMISSION_GRANTED) {
                    _state.update { it.copy(lastMessage = "尚未授予 Shizuku 权限，请先点击“授权 Shizuku”") }
                    return@launch
                }
                val svc = bindService()
                if (svc == null) {
                    if (_state.value.lastMessage.isEmpty()) {
                        _state.update { it.copy(lastMessage = "无法连接 Shizuku UserService") }
                    }
                    return@launch
                }

                // Environment self-check first: /dev/uhid must be openable by the
                // UserService uid (2000 shell, or 0 root). Fails fast with a hint
                // instead of a generic "device creation failed" later.
                updateSelfCheck(svc)
                val selfCheck = _state.value.selfCheckCode ?: 0
                if (selfCheck != 0) {
                    val hint = _state.value.selfCheckMessage
                    _state.update { it.copy(lastMessage = "环境自检未通过：$hint") }
                    return@launch
                }

                // Replace a still-running instance left behind by a previous
                // app process (its PSK is gone, so it can never be reused).
                val existing = runCatching { BridgeStatus.fromNative(svc.status) }.getOrNull()
                if (existing != null && existing.isRunning) {
                    Log.i(TAG, "stopping orphaned native server before starting a new one")
                    runCatching { svc.stop() }
                }

                val key = ByteArray(32).also { random.nextBytes(it) }
                val rc = svc.start("0.0.0.0", port, key, useUsbBus)
                if (rc != 0) {
                    val detail = runCatching { svc.lastError }.getOrNull().orEmpty()
                    key.fill(0)
                    _state.update {
                        it.copy(
                            lastMessage = "启动失败：${BridgeStatus.errorName(rc)}" +
                                if (detail.isNotEmpty()) "（$detail）" else "",
                        )
                    }
                    return@launch
                }

                pskBytes?.fill(0)
                pskBytes = key
                val hex = key.joinToString("") { "%02x".format(it) }
                _state.update { it.copy(pskHex = hex, lastMessage = "") }
                refreshOnce()
            } catch (t: Throwable) {
                Log.e(TAG, "startBridge failed", t)
                _state.update { it.copy(lastMessage = "启动异常：${t.javaClass.simpleName}: ${t.message}") }
            } finally {
                busy.set(false)
                _state.update { it.copy(busy = false) }
            }
        }
    }

    /** Re-runs the /dev/uhid self-check inside the UserService (binds it if needed). */
    fun runSelfCheck() {
        scope.launch {
            if (!Shizuku.pingBinder()) {
                _state.update {
                    it.copy(
                        selfCheckCode = null,
                        selfCheckMessage = "Shizuku 服务未运行；启动 Shizuku 后才能以 shell 身份自检 /dev/uhid",
                    )
                }
                return@launch
            }
            if (Shizuku.checkSelfPermission() != PackageManager.PERMISSION_GRANTED) {
                _state.update {
                    it.copy(
                        selfCheckCode = null,
                        selfCheckMessage = "尚未授予 Shizuku 权限；授权后才能以 shell 身份自检 /dev/uhid",
                    )
                }
                return@launch
            }
            val svc = bindService() ?: return@launch
            updateSelfCheck(svc)
        }
    }

    private fun updateSelfCheck(svc: IUhidBridge) {
        try {
            val code = svc.selfCheck()
            val message = svc.selfCheckMessage() ?: ""
            _state.update { it.copy(selfCheckCode = code, selfCheckMessage = message) }
        } catch (t: Throwable) {
            Log.w(TAG, "selfCheck failed", t)
            _state.update {
                it.copy(selfCheckCode = 4, selfCheckMessage = "环境自检调用失败：${t.javaClass.simpleName}: ${t.message}")
            }
        }
    }

    fun stopBridge() {
        if (!busy.compareAndSet(false, true)) return
        scope.launch {
            try {
                _state.update { it.copy(busy = true, lastMessage = "") }
                stopNativeAndUnbind()
                _state.update {
                    it.copy(
                        status = BridgeStatus(),
                        clientAddress = "",
                        pskHex = null,
                        serviceBound = false,
                        lastMessage = "",
                    )
                }
                refreshOnce()
            } catch (t: Throwable) {
                Log.e(TAG, "stopBridge failed", t)
                _state.update { it.copy(lastMessage = "停止异常：${t.javaClass.simpleName}: ${t.message}") }
            } finally {
                busy.set(false)
                _state.update { it.copy(busy = false) }
            }
        }
    }

    // ---------------------------------------------------------------------
    // Internals
    // ---------------------------------------------------------------------

    private fun refreshShizukuState() {
        val alive = runCatching { Shizuku.pingBinder() }.getOrDefault(false)
        val version = if (alive) runCatching { Shizuku.getVersion() }.getOrDefault(-1) else -1
        val granted = if (alive) {
            runCatching { Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED }.getOrDefault(false)
        } else {
            false
        }
        _state.update {
            it.copy(shizukuVersion = version, binderAlive = alive, permissionGranted = granted)
        }
    }

    /**
     * Binds the UserService, starting it if needed, and waits for the binder.
     * Must be called from a background coroutine.
     */
    private suspend fun bindService(): IUhidBridge? {
        service?.let { current ->
            if (current.asBinder().pingBinder()) return current
            service = null
        }

        val deferred = CompletableDeferred<IBinder?>()
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
                Log.i(TAG, "UserService connected: ${name?.className}")
                if (!deferred.isCompleted) deferred.complete(binder)
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                Log.w(TAG, "UserService disconnected: ${name?.className}")
                onServiceLost("UserService 进程已退出（服务已停止）")
            }
        }
        connection = conn
        try {
            withContext(Dispatchers.Main) {
                Shizuku.bindUserService(serviceArgs, conn)
            }
        } catch (t: Throwable) {
            Log.e(TAG, "bindUserService failed", t)
            connection = null
            _state.update { it.copy(lastMessage = "绑定 UserService 失败：${t.message}") }
            return null
        }

        val binder = withTimeoutOrNull(BIND_TIMEOUT_MS) { deferred.await() }
        if (binder == null) {
            withContext(Dispatchers.Main) {
                runCatching { Shizuku.unbindUserService(serviceArgs, conn, true) }
            }
            connection = null
            _state.update { it.copy(lastMessage = "等待 UserService 连接超时（${BIND_TIMEOUT_MS} ms）") }
            return null
        }

        val svc = IUhidBridge.Stub.asInterface(binder)
        service = svc
        _state.update { it.copy(serviceBound = true) }
        // Every fresh binding refreshes the /dev/uhid self-check result.
        updateSelfCheck(svc)
        return svc
    }

    private suspend fun stopNativeAndUnbind() {
        val svc = service
        if (svc != null) {
            runCatching { svc.stop() }.onFailure { Log.w(TAG, "service.stop() failed", it) }
        }
        val conn = connection
        if (conn != null) {
            withContext(Dispatchers.Main) {
                runCatching { Shizuku.unbindUserService(serviceArgs, conn, true) }
                    .onFailure { Log.w(TAG, "unbindUserService failed", it) }
            }
        }
        connection = null
        service = null
        pskBytes?.fill(0)
        pskBytes = null
    }

    private fun onServiceLost(message: String) {
        val hadKey = pskBytes != null
        service = null
        connection = null
        pskBytes?.fill(0)
        pskBytes = null
        _state.update {
            it.copy(
                serviceBound = false,
                status = BridgeStatus(),
                clientAddress = "",
                pskHex = null,
                lastMessage = if (hadKey || it.status.isRunning) message else it.lastMessage,
            )
        }
    }

    /**
     * Shizuku user services run as daemon=true, so a process can outlive the
     * app. On startup, look for an existing instance (peekUserService does not
     * start one) and tear it down: its PSK from the previous app process is
     * gone, so it must not keep accepting a stale key.
     */
    private fun cleanupOrphanService() {
        scope.launch {
            if (!Shizuku.pingBinder()) return@launch
            if (Shizuku.checkSelfPermission() != PackageManager.PERMISSION_GRANTED) return@launch
            if (service != null || pskBytes != null) return@launch
            if (!cleaningOrphan.compareAndSet(false, true)) return@launch
            try {
                cleanupOrphanServiceLocked()
            } finally {
                cleaningOrphan.set(false)
            }
        }
    }

    private suspend fun cleanupOrphanServiceLocked() {
        val deferred = CompletableDeferred<IBinder?>()
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
                if (!deferred.isCompleted) deferred.complete(binder)
            }

            override fun onServiceDisconnected(name: ComponentName?) = Unit
        }
        val version = runCatching {
            withContext(Dispatchers.Main) { Shizuku.peekUserService(serviceArgs, conn) }
        }.getOrDefault(-1)
        if (version == -1) return

        val binder = withTimeoutOrNull(3000) { deferred.await() }
        // The user pressed "start" while we were waiting: that binding wins.
        if (service != null || pskBytes != null) return

        var wasRunning = false
        if (binder != null) {
            val svc = IUhidBridge.Stub.asInterface(binder)
            val st = runCatching { BridgeStatus.fromNative(svc.status) }.getOrNull()
            if (st != null && st.isRunning) {
                wasRunning = true
                Log.i(TAG, "orphaned bridge found at app start; stopping it")
                runCatching { svc.stop() }
            }
        }
        withContext(Dispatchers.Main) {
            runCatching { Shizuku.unbindUserService(serviceArgs, conn, true) }
        }
        if (wasRunning && service == null) {
            _state.update { it.copy(lastMessage = "已停止上次遗留的桥接服务（旧 PSK 已失效），请重新启动") }
        }
    }

    private suspend fun refreshOnce() {
        val alive = runCatching { Shizuku.pingBinder() }.getOrDefault(false)
        val version = if (alive) runCatching { Shizuku.getVersion() }.getOrDefault(-1) else -1
        val granted = if (alive) {
            runCatching { Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED }.getOrDefault(false)
        } else {
            false
        }

        val svc = service
        var status = BridgeStatus()
        var address = ""
        var bound = false
        if (svc != null) {
            try {
                if (svc.asBinder().pingBinder()) {
                    status = BridgeStatus.fromNative(svc.status)
                    address = svc.clientAddress ?: ""
                    bound = true
                } else {
                    onServiceLost("UserService 进程已退出（服务已停止）")
                }
            } catch (t: Throwable) {
                Log.w(TAG, "status poll failed", t)
                onServiceLost("UserService 连接已断开")
            }
        }
        _state.update {
            it.copy(
                shizukuVersion = version,
                binderAlive = alive,
                permissionGranted = granted,
                serviceBound = bound,
                status = status,
                clientAddress = address,
            )
        }
    }

    private fun startPolling() {
        if (!polling.compareAndSet(false, true)) return
        scope.launch {
            while (isActive && polling.get()) {
                runCatching { refreshOnce() }
                delay(if (foreground) POLL_FOREGROUND_MS else POLL_BACKGROUND_MS)
            }
        }
    }

    companion object {
        private const val TAG = "ShizukuController"
        const val PERMISSION_REQUEST_CODE = 4213
        private const val BIND_TIMEOUT_MS = 10_000L
        private const val POLL_FOREGROUND_MS = 500L
        private const val POLL_BACKGROUND_MS = 2000L
    }
}
