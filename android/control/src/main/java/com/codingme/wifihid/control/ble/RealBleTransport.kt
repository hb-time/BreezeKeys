package com.codingme.wifihid.control.ble

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import androidx.core.content.ContextCompat
import com.codingme.wifihid.control.model.BleLinkState
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Real BLE GATT client for the ESP32-C3 `wifihid-ctrl` service.
 *
 *  - All mutable transport state, public API transitions, and Android GATT/Scan
 *    callbacks are serialized onto a single dedicated [bleDispatcher] thread to
 *    eliminate cross-thread races and orphan reconnect/timeout coroutines.
 *  - Scans for advertisers whose name starts with `wifihid-ctrl` or whose
 *    advertisement includes the control service UUID.
 *  - On connect: discover services, enable Notify (CCCD 0x2902), negotiate MTU
 *    (247 bytes -> 244 byte payloads; falls back to 20 bytes at MTU 23).
 *  - TX: frames are newline-delimited UTF-8 JSON split into MTU-sized chunks and
 *    written sequentially (write-with-response, one outstanding GATT op).
 *  - RX: notification chunks are copied on the Binder callback thread,
 *    re-assembled by [FrameAssembler] on [bleDispatcher], and emitted as
 *    complete frames on [incoming].
 *  - Auto reconnect with backoff (0.6 s, 1 s, 2 s ... max 5 s) while the user
 *    wants to stay connected, governed by a single [connectionLoopJob] and
 *    monotonic [connectionEpoch].
 */
@SuppressLint("MissingPermission")
class RealBleTransport(context: Context) : BleTransport {

    private enum class AttemptResult { Connected, Retry, PermanentFailure }

    private val appContext = context.applicationContext
    private val bleDispatcher = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "wifihid-ble").apply { isDaemon = true }
    }.asCoroutineDispatcher()
    private val scope = CoroutineScope(SupervisorJob() + bleDispatcher)
    private val disposed = AtomicBoolean(false)

    private val _incoming = MutableSharedFlow<String>(replay = 0, extraBufferCapacity = 256)
    override val incoming: SharedFlow<String> = _incoming

    private val _linkState = MutableStateFlow(BleLinkState.Disconnected)
    override val linkState: StateFlow<BleLinkState> = _linkState

    private val _linkError = MutableStateFlow<String?>(null)
    override val linkError: StateFlow<String?> = _linkError

    private val _scanResults = MutableStateFlow<List<BleDevice>>(emptyList())
    override val scanResults: StateFlow<List<BleDevice>> = _scanResults

    private val _scanning = MutableStateFlow(false)
    override val scanning: StateFlow<Boolean> = _scanning

    private val _connectedDevice = MutableStateFlow<BleDevice?>(null)
    override val connectedDevice: StateFlow<BleDevice?> = _connectedDevice

    private val bluetoothManager: BluetoothManager? =
        appContext.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager

    private val adapter: BluetoothAdapter? get() = bluetoothManager?.adapter

    // --- All fields below are strictly confined to bleDispatcher ---

    // --- scan state ---
    private var scanCallback: ScanCallback? = null
    private var scanJob: Job? = null
    private var found = LinkedHashMap<String, BleDevice>()

    // --- connection state ---
    private var lastDevice: BleDevice? = null
    private var wantConnected = false
    private var connectionEpoch: Long = 0L
    private var connectionLoopJob: Job? = null
    private var pendingGate: CompletableDeferred<AttemptResult>? = null

    private var gatt: BluetoothGatt? = null
    private var writeChar: BluetoothGattCharacteristic? = null
    private var notifyChar: BluetoothGattCharacteristic? = null
    private var setupDone = false
    private var cccdDone = false
    private var mtuDone = false
    private var mtu: Int = ControlGatt.DEFAULT_MTU
    private var mtuTimeoutJob: Job? = null
    private val rxAssembler = FrameAssembler()

    // --- tx queue ---
    private val txQueue = ArrayDeque<ByteArray>()
    private var txBusy = false
    private var txAttempt = 0
    private var txCurrentAttempt = 0
    private var txRetries = 0
    private var txTimeoutJob: Job? = null
    private var txRetryJob: Job? = null

    // ---------------------------------------------------------------- helpers

    private fun hasPermission(permission: String): Boolean =
        ContextCompat.checkSelfPermission(appContext, permission) == PackageManager.PERMISSION_GRANTED

    private fun hasScanPermission(): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            hasPermission(Manifest.permission.BLUETOOTH_SCAN)
        } else {
            hasPermission(Manifest.permission.ACCESS_FINE_LOCATION)
        }

    private fun hasConnectPermission(): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.S || hasPermission(Manifest.permission.BLUETOOTH_CONNECT)

    private inline fun post(crossinline block: () -> Unit) {
        if (disposed.get()) return
        try {
            scope.launch { if (!disposed.get()) block() }
        } catch (_: RejectedExecutionException) {
            // dispose() closed the dispatcher on another thread; drop the callback.
        }
    }

    // ---------------------------------------------------------------- scan

    override fun startScan() {
        post { startScanInternal() }
    }

    private fun startScanInternal() {
        if (_scanning.value) return
        if (!hasScanPermission()) {
            _linkError.value = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                "缺少蓝牙扫描权限（BLUETOOTH_SCAN）"
            } else {
                "缺少定位权限（Android 10/11 扫描 BLE 需要）"
            }
            return
        }
        val bleAdapter = adapter
        if (bleAdapter == null) {
            _linkError.value = "此设备不支持蓝牙"
            return
        }
        if (!bleAdapter.isEnabled) {
            _linkError.value = "蓝牙未开启，请打开系统蓝牙"
            return
        }
        val scanner = bleAdapter.bluetoothLeScanner
        if (scanner == null) {
            _linkError.value = "BLE 扫描不可用"
            return
        }
        _linkError.value = null
        found = LinkedHashMap()
        _scanResults.value = emptyList()
        val callback = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val device = result.device ?: return
                val record = result.scanRecord
                val advertisedName = record?.deviceName
                val serviceUuids: List<UUID>? = record?.serviceUuids?.map { it.uuid }
                val byService = serviceUuids?.contains(ControlGatt.SERVICE_UUID) == true
                val byName = advertisedName?.startsWith(ControlGatt.ADVERTISED_NAME, ignoreCase = true) == true
                if (!byService && !byName) return
                var deviceName: String? = advertisedName
                if (deviceName.isNullOrBlank() && hasConnectPermission()) {
                    deviceName = try {
                        device.name
                    } catch (_: SecurityException) {
                        null
                    }
                }
                val name = deviceName?.takeIf { it.isNotBlank() } ?: ControlGatt.ADVERTISED_NAME
                var address: String? = null
                try {
                    address = device.address
                } catch (_: SecurityException) {
                    // ignored
                }
                if (address.isNullOrBlank()) return
                val entry = BleDevice(name, address, result.rssi, shortIdFor(name, address))
                val cb = this
                post {
                    if (scanCallback !== cb) return@post
                    found[entry.address] = entry
                    _scanResults.value = found.values.sortedByDescending { it.rssi }
                }
            }

            override fun onScanFailed(errorCode: Int) {
                val cb = this
                post {
                    if (scanCallback !== cb) return@post
                    _linkError.value = "BLE 扫描失败（错误码 $errorCode）"
                    stopScanInternal()
                }
            }
        }
        scanCallback = callback
        _scanning.value = true
        try {
            scanner.startScan(
                null,
                ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(),
                callback,
            )
        } catch (_: SecurityException) {
            _scanning.value = false
            _linkError.value = "缺少蓝牙扫描权限"
            scanCallback = null
            return
        } catch (e: Throwable) {
            _scanning.value = false
            _linkError.value = "BLE 扫描启动失败：${e.message}"
            scanCallback = null
            return
        }
        scanJob?.cancel()
        scanJob = scope.launch {
            delay(10_000)
            if (scanCallback === callback) {
                stopScanInternal()
            }
        }
    }

    private fun stopScanInternal() {
        scanJob?.cancel()
        scanJob = null
        val callback = scanCallback
        scanCallback = null
        val adapterNow = adapter
        if (callback != null && adapterNow?.isEnabled == true) {
            try {
                adapterNow.bluetoothLeScanner?.stopScan(callback)
            } catch (_: Throwable) {
                // ignored
            }
        }
        _scanning.value = false
    }

    override fun stopScan() {
        post { stopScanInternal() }
    }

    // ---------------------------------------------------------------- connect

    override fun connect(device: BleDevice) {
        post { connectInternal(device) }
    }

    private fun connectInternal(device: BleDevice) {
        stopScanInternal()
        connectionEpoch++
        val epoch = connectionEpoch
        connectionLoopJob?.cancel()
        connectionLoopJob = null
        completePendingGate(AttemptResult.Retry)
        closeGattInternal()

        lastDevice = device
        wantConnected = true
        _connectedDevice.value = device
        _linkError.value = null
        _linkState.value = BleLinkState.Connecting
        startConnectionLoop(epoch, initialConnect = true)
    }

    override fun reconnect() {
        post {
            val device = lastDevice
            if (device == null) {
                _linkError.value = "没有可重连的设备"
                _linkState.value = BleLinkState.Failed
                return@post
            }
            connectInternal(device)
        }
    }

    override fun disconnect() {
        post { disconnectInternal() }
    }

    private fun disconnectInternal() {
        wantConnected = false
        connectionEpoch++
        connectionLoopJob?.cancel()
        connectionLoopJob = null
        stopScanInternal()
        completePendingGate(AttemptResult.Retry)
        closeGattInternal()
        _connectedDevice.value = null
        _linkError.value = null
        _linkState.value = BleLinkState.Disconnected
    }

    override fun dispose() {
        if (!disposed.compareAndSet(false, true)) return
        val cleanup = scope.launch { disconnectInternal() }
        cleanup.invokeOnCompletion {
            scope.cancel()
            bleDispatcher.close()
        }
    }

    private fun completePendingGate(result: AttemptResult) {
        val gate = pendingGate
        pendingGate = null
        gate?.complete(result)
    }

    private fun startConnectionLoop(epoch: Long, initialConnect: Boolean) {
        if (!wantConnected || lastDevice == null || epoch != connectionEpoch) {
            if (!wantConnected || lastDevice == null) {
                _linkState.value = BleLinkState.Disconnected
            }
            return
        }
        if (!initialConnect && connectionLoopJob?.isActive == true) return
        connectionLoopJob?.cancel()
        if (!initialConnect) {
            _linkState.value = BleLinkState.Reconnecting
        }
        connectionLoopJob = scope.launch {
            var attempt = 0
            var isInitial = initialConnect
            while (wantConnected && epoch == connectionEpoch) {
                val device = lastDevice ?: break
                if (!isInitial) {
                    _linkState.value = BleLinkState.Reconnecting
                    delay(if (attempt == 0) 600L else minOf(1000L * attempt, 5000L))
                    if (!wantConnected || epoch != connectionEpoch) break
                    attempt++
                }
                isInitial = false
                when (attemptConnection(device, epoch)) {
                    AttemptResult.Connected -> break
                    AttemptResult.PermanentFailure -> break
                    AttemptResult.Retry -> Unit
                }
            }
        }
    }

    private suspend fun attemptConnection(device: BleDevice, epoch: Long): AttemptResult {
        if (!wantConnected || epoch != connectionEpoch) {
            return AttemptResult.PermanentFailure
        }
        if (!hasConnectPermission()) {
            _linkError.value = "缺少蓝牙连接权限（BLUETOOTH_CONNECT）"
            _linkState.value = BleLinkState.Failed
            return AttemptResult.PermanentFailure
        }
        closeGattInternal()
        val bleAdapter = adapter
        if (bleAdapter == null) {
            _linkError.value = "此设备不支持蓝牙"
            _linkState.value = BleLinkState.Failed
            return AttemptResult.PermanentFailure
        }
        if (!bleAdapter.isEnabled) {
            _linkError.value = "蓝牙未开启，请打开系统蓝牙"
            return AttemptResult.Retry
        }
        val remote = try {
            bleAdapter.getRemoteDevice(device.address)
        } catch (_: Throwable) {
            _linkError.value = "设备地址无效"
            _linkState.value = BleLinkState.Failed
            return AttemptResult.PermanentFailure
        }
        val gate = CompletableDeferred<AttemptResult>()
        pendingGate = gate
        _linkError.value = null
        val newGatt = try {
            remote.connectGatt(appContext, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        } catch (_: SecurityException) {
            pendingGate = null
            _linkError.value = "缺少蓝牙连接权限"
            _linkState.value = BleLinkState.Failed
            return AttemptResult.PermanentFailure
        } catch (e: Throwable) {
            pendingGate = null
            _linkError.value = "发起 BLE 连接失败：${e.message}"
            return AttemptResult.Retry
        }
        if (newGatt == null) {
            pendingGate = null
            _linkError.value = "发起 BLE 连接失败"
            return AttemptResult.Retry
        }
        // Assigned before suspending; callbacks dispatched to bleDispatcher
        // cannot run until gate.await() suspends, so gatt is always visible.
        gatt = newGatt
        val result = withTimeoutOrNull(10_000) { gate.await() }
        if (pendingGate === gate) pendingGate = null
        if (epoch != connectionEpoch) {
            return AttemptResult.PermanentFailure
        }
        if (result == null) {
            closeGattInternal()
            if (_linkError.value == null) _linkError.value = "连接超时"
            return AttemptResult.Retry
        }
        return result
    }

    private fun failPermanently(message: String) {
        _linkError.value = message
        _linkState.value = BleLinkState.Failed
        completePendingGate(AttemptResult.PermanentFailure)
        closeGattInternal()
    }

    private fun finishSetup(g: BluetoothGatt) {
        if (g !== gatt || setupDone) return
        setupDone = true
        mtuTimeoutJob?.cancel()
        mtuTimeoutJob = null
        _linkError.value = null
        _linkState.value = BleLinkState.Connected
        completePendingGate(AttemptResult.Connected)
        sendNextChunk()
    }

    /**
     * Android allows only one outstanding GATT operation, so the MTU request
     * is issued only after the CCCD descriptor write has completed. The link is
     * marked ready after onMtuChanged (or after an 800 ms fallback at MTU 23).
     */
    private fun requestMtuThenFinish(g: BluetoothGatt) {
        if (g !== gatt || setupDone) return
        val requested = try {
            g.requestMtu(ControlGatt.TARGET_MTU)
        } catch (_: Throwable) {
            false
        }
        if (!requested) {
            mtuDone = true
            maybeFinishSetup(g)
            return
        }
        val epoch = connectionEpoch
        mtuTimeoutJob?.cancel()
        mtuTimeoutJob = scope.launch {
            delay(800)
            if (epoch == connectionEpoch && g === gatt && !setupDone) {
                mtuDone = true
                maybeFinishSetup(g)
            }
        }
    }

    private fun maybeFinishSetup(g: BluetoothGatt) {
        if (g === gatt && cccdDone && mtuDone) {
            finishSetup(g)
        }
    }

    private fun closeGattInternal() {
        mtuTimeoutJob?.cancel()
        mtuTimeoutJob = null
        txTimeoutJob?.cancel()
        txTimeoutJob = null
        txRetryJob?.cancel()
        txRetryJob = null

        val old = gatt
        gatt = null
        writeChar = null
        notifyChar = null
        setupDone = false
        cccdDone = false
        mtuDone = false
        mtu = ControlGatt.DEFAULT_MTU
        txQueue.clear()
        txBusy = false
        txRetries = 0
        rxAssembler.reset()

        if (old != null) {
            try {
                old.disconnect()
            } catch (_: Throwable) {
                // ignored
            }
            try {
                old.close()
            } catch (_: Throwable) {
                // ignored
            }
        }
    }

    // ---------------------------------------------------------------- GATT callback

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            post { handleConnectionStateChange(g, status, newState) }
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            post { handleServicesDiscovered(g, status) }
        }

        override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            post { handleDescriptorWrite(g, status) }
        }

        override fun onMtuChanged(g: BluetoothGatt, newMtu: Int, status: Int) {
            post { handleMtuChanged(g, newMtu, status) }
        }

        override fun onCharacteristicWrite(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            status: Int,
        ) {
            post { handleCharacteristicWrite(g, status) }
        }

        // API 33+ callback (value delivered directly).
        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            value: ByteArray,
        ) {
            if (characteristic.uuid != ControlGatt.NOTIFY_CHAR_UUID) return
            val copy = value.copyOf()
            post { handleNotify(g, copy) }
        }

        // Legacy callback for Android 10–12. Copy value synchronously before
        // returning to the Binder thread so Android cannot overwrite the buffer.
        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
        ) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) return
            if (characteristic.uuid != ControlGatt.NOTIFY_CHAR_UUID) return
            @Suppress("DEPRECATION")
            val copy = characteristic.value?.copyOf() ?: return
            post { handleNotify(g, copy) }
        }
    }

    private fun handleConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
        if (g !== gatt) return
        if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
            try {
                if (!g.discoverServices()) {
                    failPermanently("服务发现启动失败")
                }
            } catch (_: SecurityException) {
                failPermanently("缺少蓝牙连接权限")
            } catch (e: Throwable) {
                failPermanently("服务发现失败：${e.message}")
            }
            return
        }
        if (newState == BluetoothProfile.STATE_DISCONNECTED || status != BluetoothGatt.GATT_SUCCESS) {
            val gate = pendingGate
            if (gate != null) {
                pendingGate = null
                _linkError.value = when (status) {
                    133 -> "连接失败（GATT 133），请靠近设备重试"
                    8 -> "连接超时（GATT 8）"
                    else -> "BLE 连接失败（status=$status）"
                }
                gate.complete(AttemptResult.Retry)
                closeGattInternal()
            } else {
                closeGattInternal()
                if (!wantConnected || lastDevice == null) {
                    _linkState.value = BleLinkState.Disconnected
                    _connectedDevice.value = null
                } else {
                    _linkError.value = if (status == BluetoothGatt.GATT_SUCCESS) {
                        "BLE 控制连接已断开，正在自动重连"
                    } else {
                        "BLE 连接异常断开（$status），正在自动重连"
                    }
                    startConnectionLoop(connectionEpoch, initialConnect = false)
                }
            }
        }
    }

    private fun handleServicesDiscovered(g: BluetoothGatt, status: Int) {
        if (g !== gatt) return
        if (status != BluetoothGatt.GATT_SUCCESS) {
            failPermanently("服务发现失败（$status）")
            return
        }
        val service = g.getService(ControlGatt.SERVICE_UUID)
        if (service == null) {
            failPermanently("设备未提供 wifihid-ctrl 控制服务")
            return
        }
        val w = service.getCharacteristic(ControlGatt.WRITE_CHAR_UUID)
        val n = service.getCharacteristic(ControlGatt.NOTIFY_CHAR_UUID)
        if (w == null || n == null) {
            failPermanently("控制服务特征不完整（缺少写/通知特征）")
            return
        }
        writeChar = w
        notifyChar = n
        cccdDone = false
        mtuDone = false
        try {
            if (!g.setCharacteristicNotification(n, true)) {
                failPermanently("启用 Notify 失败")
                return
            }
            val cccd = n.getDescriptor(ControlGatt.CCCD_UUID)
            if (cccd != null) {
                val started = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) ==
                        BluetoothGatt.GATT_SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    run {
                        cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        g.writeDescriptor(cccd)
                    }
                }
                if (!started) {
                    failPermanently("写入 CCCD 失败")
                    return
                }
            } else {
                // No CCCD descriptor: notifications are implicitly enabled.
                cccdDone = true
                requestMtuThenFinish(g)
            }
        } catch (_: SecurityException) {
            failPermanently("缺少蓝牙连接权限")
        } catch (e: Throwable) {
            failPermanently("配置控制特征失败：${e.message}")
        }
    }

    private fun handleDescriptorWrite(g: BluetoothGatt, status: Int) {
        if (g !== gatt) return
        if (status == BluetoothGatt.GATT_SUCCESS) {
            cccdDone = true
            requestMtuThenFinish(g)
        } else {
            failPermanently("启用 Notify 失败（$status）")
        }
    }

    private fun handleMtuChanged(g: BluetoothGatt, newMtu: Int, status: Int) {
        if (g !== gatt) return
        mtuTimeoutJob?.cancel()
        mtuTimeoutJob = null
        if (status == BluetoothGatt.GATT_SUCCESS) {
            mtu = newMtu.coerceIn(ControlGatt.DEFAULT_MTU, ControlGatt.MAX_MTU)
        }
        mtuDone = true
        maybeFinishSetup(g)
    }

    private fun handleCharacteristicWrite(g: BluetoothGatt, status: Int) {
        if (g !== gatt) return
        txTimeoutJob?.cancel()
        txTimeoutJob = null
        txBusy = false
        if (status == BluetoothGatt.GATT_SUCCESS) {
            txRetries = 0
        }
        sendNextChunk()
    }

    private fun handleNotify(g: BluetoothGatt, value: ByteArray) {
        if (g !== gatt || value.isEmpty()) return
        val frames = rxAssembler.feed(value)
        for (frame in frames) {
            if (frame.isNotEmpty()) _incoming.tryEmit(frame + "\n")
        }
    }

    // ---------------------------------------------------------------- TX path

    override fun send(frame: String): Boolean {
        if (disposed.get() || _linkState.value != BleLinkState.Connected) return false
        post {
            if (!setupDone || gatt == null || writeChar == null) return@post
            val chunks = FrameCodec.chunk(frame, mtu)
            if (chunks.isEmpty()) return@post
            txQueue.addAll(chunks)
            sendNextChunk()
        }
        return true
    }

    private fun sendNextChunk() {
        if (txBusy || !setupDone) return
        val g = gatt ?: return
        val c = writeChar ?: return
        val chunk = txQueue.removeFirstOrNull() ?: return
        txBusy = true
        txAttempt++
        val attempt = txAttempt
        txCurrentAttempt = attempt

        val preferWithResponse = (c.properties and BluetoothGattCharacteristic.PROPERTY_WRITE) != 0
        val writeType = if (preferWithResponse) {
            BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        } else {
            BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
        }
        val ok = try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                g.writeCharacteristic(c, chunk, writeType) == BluetoothGatt.GATT_SUCCESS
            } else {
                @Suppress("DEPRECATION")
                run {
                    c.writeType = writeType
                    c.value = chunk
                    g.writeCharacteristic(c)
                }
            }
        } catch (_: SecurityException) {
            false
        } catch (_: Throwable) {
            false
        }
        val epoch = connectionEpoch
        if (ok) {
            // Safety net if a stack drops onCharacteristicWrite.
            txTimeoutJob?.cancel()
            txTimeoutJob = scope.launch {
                delay(900)
                if (epoch == connectionEpoch && g === gatt && txBusy && txCurrentAttempt == attempt) {
                    txBusy = false
                    sendNextChunk()
                }
            }
        } else {
            txBusy = false
            txRetries++
            if (txRetries <= 30) {
                txQueue.addFirst(chunk)
                txRetryJob?.cancel()
                txRetryJob = scope.launch {
                    delay(30)
                    if (epoch == connectionEpoch && g === gatt) {
                        sendNextChunk()
                    }
                }
            } else {
                txQueue.clear()
                _linkError.value = "BLE 写入失败：发送队列已清空"
            }
        }
    }
}
