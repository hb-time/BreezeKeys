package com.codingme.wifihid.control

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import com.codingme.wifihid.control.ui.ControlApp
import com.codingme.wifihid.control.ui.theme.WifiHidControlTheme

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        // Light/dark system bars follow the active Material theme.
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        setContent {
            WifiHidControlTheme {
                ControlApp()
            }
        }
    }
}
