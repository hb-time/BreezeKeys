package com.codingme.wifihid.shizuku

import android.content.Context
import android.os.Build
import android.util.Log
import androidx.annotation.Keep
import com.codingme.wifihid.bridge.IUhidBridge
import com.codingme.wifihid.model.BridgeStatus
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Shizuku UserService implementation (API v13 style).
 *
 * Shizuku starts a dedicated app_process with the APK on its classpath, runs
 * as uid 2000 (shell) or uid 0 (root), and instantiates this class directly.
 * It is therefore NOT an Android Service component and is not declared in the
 * manifest. All heavy lifting happens in libuhidbridge.so (single-hop native
 * server); this class only forwards start/stop/status across the AIDL stub.
 */
class UhidUserService : IUhidBridge.Stub {

    /** Required by Shizuku's UserService instantiation. */
    @Keep
    constructor() : super() {
        Log.i(TAG, "UhidUserService created (no-arg constructor)")
    }

    /** Optional Context constructor, supported since Shizuku API v13. */
    @Keep
    constructor(context: Context) : super() {
        Log.i(TAG, "UhidUserService created with context ${context.packageName}")
    }

    override fun start(bindAddr: String?, port: Int, psk: ByteArray?, useUsbBus: Boolean): Int {
        if (fatalError != null) return UHID_SERVER_ERR_INTERNAL
        return try {
            val model = (Build.MODEL ?: "").trim().ifEmpty { "android" }
            NativeBridge.nativeStart(bindAddr ?: "", port, psk ?: ByteArray(0), useUsbBus, model)
        } catch (t: Throwable) {
            recordFatal(t)
            UHID_SERVER_ERR_INTERNAL
        }
    }

    override fun stop() {
        if (fatalError != null) return
        try {
            NativeBridge.nativeStop()
        } catch (t: Throwable) {
            recordFatal(t)
        }
    }

    override fun getStatus(): LongArray {
        if (fatalError != null) return LongArray(BridgeStatus.FIELD_COUNT)
        return try {
            NativeBridge.nativeGetStatus()
        } catch (t: Throwable) {
            recordFatal(t)
            LongArray(BridgeStatus.FIELD_COUNT)
        }
    }

    override fun getClientAddress(): String {
        if (fatalError != null) return ""
        return try {
            NativeBridge.nativeGetClientAddress()
        } catch (_: Throwable) {
            ""
        }
    }

    override fun getLastError(): String {
        fatalError?.let { return it }
        return try {
            NativeBridge.nativeGetLastError()
        } catch (t: Throwable) {
            "native library unavailable: ${t.javaClass.simpleName}: ${t.message}"
        }
    }

    /**
     * Environment self-check (Phase 5): verifies that this UserService
     * process (uid 2000 / 0) can open /dev/uhid. Never creates a device.
     */
    override fun selfCheck(): Int {
        if (fatalError != null) return UHID_SELFCHECK_ERR_OTHER
        return try {
            NativeBridge.nativeSelfCheck()
        } catch (t: Throwable) {
            recordFatal(t)
            UHID_SELFCHECK_ERR_OTHER
        }
    }

    override fun selfCheckMessage(): String {
        fatalError?.let { return it }
        return try {
            NativeBridge.nativeSelfCheckMessage()
        } catch (t: Throwable) {
            "native library error: ${t.javaClass.simpleName}: ${t.message}"
        }
    }

    /**
     * Reserved Shizuku transaction (16777114): invoked when the user service
     * must be destroyed. Last chance to release every held key/button and
     * destroy both virtual devices before the process exits.
     */
    override fun destroy() {
        Log.i(TAG, "destroy requested by Shizuku")
        try {
            if (fatalError == null) NativeBridge.nativeStop()
        } catch (t: Throwable) {
            Log.e(TAG, "nativeStop during destroy failed", t)
        }
        if (exited.compareAndSet(false, true)) {
            System.exit(0)
        }
    }

    private fun recordFatal(t: Throwable) {
        Log.e(TAG, "native bridge failure", t)
        fatalError = "native library error: ${t.javaClass.simpleName}: ${t.message}"
    }

    companion object {
        private const val TAG = "UhidUserService"
        private const val UHID_SERVER_ERR_INTERNAL = 5
        private const val UHID_SELFCHECK_ERR_OTHER = 4

        private val exited = AtomicBoolean(false)

        @Volatile
        private var fatalError: String? = null
    }
}
