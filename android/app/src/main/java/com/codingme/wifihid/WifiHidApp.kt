package com.codingme.wifihid

import android.app.Application
import com.codingme.wifihid.shizuku.ShizukuController

/**
 * Holds the single ShizukuController for the app process lifetime so that
 * Activity recreation (rotation, theme change, ...) never tears down the
 * binding to the Shizuku UserService or the running native server.
 */
class WifiHidApp : Application() {

    val controller: ShizukuController by lazy { ShizukuController(this) }

    override fun onCreate() {
        super.onCreate()
        controller.register()
    }
}
