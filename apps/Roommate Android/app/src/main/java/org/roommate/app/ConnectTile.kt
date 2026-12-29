package org.roommate.app

import android.annotation.SuppressLint
import android.app.PendingIntent
import android.content.Intent
import android.graphics.drawable.Icon
import android.net.VpnService
import android.os.Build
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.launch

/** The switch in the quick settings. */
class ConnectTile : TileService() {
    private var scope: CoroutineScope? = null

    override fun onStartListening() {
        val s = CoroutineScope(Dispatchers.Main + Job())
        scope = s
        s.launch {
            combine(RoommateVpnService.now, Store.servers) { now, servers -> now.phase to (servers != null) }
                .collect { (phase, ready) -> show(phase, ready) }
        }
    }

    override fun onStopListening() {
        scope?.cancel()
        scope = null
    }

    private fun show(phase: Phase, ready: Boolean) {
        val tile = qsTile ?: return
        tile.state = if (phase.on) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
        tile.subtitle = if (ready) phase.words else "No profile"
        tile.icon = Icon.createWithResource(
            this, if (phase == Phase.CONNECTED) R.drawable.logo_connected else R.drawable.logo_disconnected,
        )
        tile.updateTile()
    }

    override fun onClick() {
        when {
            RoommateVpnService.now.value.phase.on -> RoommateVpnService.disconnect()
            Store.servers.value == null || VpnService.prepare(this) != null -> openApp()
            else -> RoommateVpnService.connect(this)
        }
    }

    @SuppressLint("StartActivityAndCollapseDeprecated")
    private fun openApp() {
        val intent = Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        if (Build.VERSION.SDK_INT >= 34) {
            startActivityAndCollapse(PendingIntent.getActivity(this, 0, intent, PendingIntent.FLAG_IMMUTABLE))
        } else {
            @Suppress("DEPRECATION") startActivityAndCollapse(intent)
        }
    }
}
