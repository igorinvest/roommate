package org.roommate.app

import android.Manifest
import android.net.VpnService
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier

class MainActivity : ComponentActivity() {
    private val model: Model by viewModels()

    private val allowVpn = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        if (it.resultCode == RESULT_OK) {
            RoommateVpnService.connect(this)
        } else {
            model.error = "Android did not allow the VPN. If another app is set as always-on VPN, turn that off first."
        }
    }
    private val allowNotifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) { startVpn() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            RoommateTheme {
                var page by rememberSaveable { mutableStateOf<Page?>(null) }
                val link by LinkActivity.waiting.collectAsState()
                LaunchedEffect(link) {
                    // It only fills the field: adding a profile sends the device's traffic to somebody's server.
                    link?.let(model::offer) ?: return@LaunchedEffect
                    LinkActivity.waiting.value = null
                    page = null
                }
                Box(Modifier.fillMaxSize().safeDrawingPadding()) {
                    val open = page
                    if (open == null) {
                        HomeScreen(model, connect = ::connect, open = { page = it })
                    } else {
                        val back = { page = if (open == Page.LIST || open.direct) null else Page.LIST }
                        BackHandler(onBack = back)
                        SettingsScreen(model, open, back) { page = it }
                    }
                }
            }
        }
    }

    private fun connect() {
        if (Build.VERSION.SDK_INT >= 33 && !asked()) {
            allowNotifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            startVpn()
        }
    }

    /** Whether the user was asked about notifications: once is enough, the VPN works without them. */
    private fun asked(): Boolean {
        val kept = getSharedPreferences("app", MODE_PRIVATE)
        val before = kept.getBoolean("asked_notifications", false)
        kept.edit().putBoolean("asked_notifications", true).apply()
        return before
    }

    private fun startVpn() {
        val question = VpnService.prepare(this)
        if (question != null) allowVpn.launch(question) else RoommateVpnService.connect(this)
    }
}
