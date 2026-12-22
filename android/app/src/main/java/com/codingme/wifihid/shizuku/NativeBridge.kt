package com.codingme.wifihid.shizuku

/**
 * JNI bindings to libuhidbridge.so (native/jni/uhid_service_jni.c).
 *
 * This object is only used inside the Shizuku UserService process, which
 * Shizuku starts with uid 2000 (shell) or uid 0 (root). The library is
 * extracted into the APK's native library directory because the app is built
 * with useLegacyPackaging = true / extractNativeLibs = true.
 */
internal object NativeBridge {
    init {
        System.loadLibrary("uhidbridge")
    }

    external fun nativeStart(bindAddr: String, port: Int, psk: ByteArray, useUsbBus: Boolean, name: String): Int
    external fun nativeStop()
    external fun nativeGetStatus(): LongArray
    external fun nativeGetClientAddress(): String
    external fun nativeGetLastError(): String
    external fun nativeIsRunning(): Boolean
    external fun nativeSelfCheck(): Int
    external fun nativeSelfCheckMessage(): String
}
