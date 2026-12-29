package org.roommate.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.net.VpnService
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.PowerManager
import android.os.SystemClock
import android.system.OsConstants
import android.util.Log
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.time.LocalTime
import java.time.temporal.ChronoUnit

enum class Phase(val words: String) {
    DISCONNECTED("Disconnected"),
    CONNECTING("Connecting…"),
    CONNECTED("Connected"),
    RECONNECTING("Reconnecting…"),
    DISCONNECTING("Disconnecting…");

    /** The user wants the VPN on. */
    val on get() = this == CONNECTING || this == CONNECTED || this == RECONNECTING
}

/** Why the VPN turned itself off. `login`: the server did not accept the profile. */
data class Ended(val text: String, val login: Boolean = false)

data class VpnState(
    val phase: Phase = Phase.DISCONNECTED,
    /** Of all servers together; with several, it does not say why one is lost. */
    val status: Status = Status(),
    val servers: Map<String, Status> = emptyMap(),
    val log: List<String> = emptyList(),
    val ended: Ended? = null,
) {
    /** Why Roommate does not connect. A first failure is not shown: the next attempt often works. */
    val problem: String? get() {
        if (phase != Phase.CONNECTING && phase != Phase.RECONNECTING) return null
        if (servers.size > 1) return "None of your servers can be reached.".takeIf { servers.values.all { it.lost } }
        return status.problem.takeIf { it.isNotEmpty() && status.attempt >= 2 }
    }
    /** How many of the servers that should be there are not. */
    val missing get() = servers.values.count { it.lost }
}

private val Status.lost get() = (state == "reconnecting" && attempt >= 2) || error.isNotEmpty()

/** The state of one server in a few words. */
val Status.words get() = when (state) {
    "connected" -> "Connected"
    "connecting" -> "Connecting…"
    "reconnecting" -> problem.ifEmpty { "Reconnecting…" }
    else -> error.ifEmpty { "Not needed now: a server above carries everything" }
}

/**
 * The VPN. Runs the C++ client on its own thread and gives it the interface that Android makes. The system starts it
 * without the app when "Always-on VPN" is on.
 */
class RoommateVpnService : VpnService() {
    private val main = Handler(Looper.getMainLooper())
    private val lock = Any()

    // Under the lock.
    private var wanted = false
    private var worker: Thread? = null
    private var tunnel: Tunnel? = null
    private var ended: Ended? = null

    /**
     * Our own hold on the interface. While the client starts again with other settings, the old interface stays and
     * nothing goes around the VPN. The worker's thread only.
     */
    private var held: ParcelFileDescriptor? = null
    private var checkedAt = 0L

    private val wakeUps = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            // The client's clocks stop while the device sleeps, and the connection may be long gone.
            val now = SystemClock.elapsedRealtime()
            if (now - checkedAt < 30_000) return
            checkedAt = now
            synchronized(lock) { tunnel }?.woke()
        }
    }

    // ---- Starting and stopping

    override fun onCreate() {
        super.onCreate()
        registerReceiver(wakeUps, IntentFilter().apply {
            addAction(Intent.ACTION_SCREEN_ON)
            addAction(PowerManager.ACTION_DEVICE_IDLE_MODE_CHANGED)
        })
        NetworkWatch.onChange = { synchronized(lock) { tunnel }?.networkChanged() }
        running = this
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        try {
            goForeground()
        } catch (e: SecurityException) {
            // Android starts the service again by itself, and by then the user may have taken the permission back.
            Log.w("roommate", "Android did not allow the VPN: $e")
            disconnect(Ended("Android no longer lets Roommate be the VPN. Turn it on in the app to allow it again."))
            return START_NOT_STICKY
        }
        connect()
        return START_STICKY
    }

    private fun connect() {
        synchronized(lock) {
            wanted = true
            ended = null
            if (worker != null) return
            worker = Thread(null, ::work, "roommate", 1 shl 20).also { it.start() }
        }
        state.value = VpnState(Phase.CONNECTING)
        show()
    }

    private fun disconnect(why: Ended? = null) {
        val running = synchronized(lock) {
            wanted = false
            ended = why ?: ended
            tunnel?.stop()
            worker != null
        }
        if (running) {
            state.update { it.copy(phase = Phase.DISCONNECTING) }
            show()
        } else {
            leave()
        }
    }

    private fun work() {
        while (true) {
            val servers = Store.servers.value
            val next = try {
                if (servers == null) throw IllegalArgumentException("No profile. Add one in the Roommate app.")
                Tunnel.of(servers.all, File(noBackupFilesDir, "lists").path, Client(servers))
            } catch (e: IllegalArgumentException) {
                synchronized(lock) {
                    wanted = false
                    ended = Ended(e.message.orEmpty())
                }
                break
            }
            synchronized(lock) { tunnel = next }
            // Turned off or changed in between: the client stops as soon as it runs.
            if (!synchronized(lock) { wanted } || Store.servers.value?.let { restarts(servers, it) } == true) next.stop()
            val code = next.run()
            val again = synchronized(lock) {
                tunnel = null
                if (code != 0 || !next.stopping) {
                    wanted = false
                    ended = ended ?: Ended(Core.errorText(code), Core.isLogin(code))
                }
                wanted
            }
            if (!again) break
            state.update { it.copy(phase = Phase.CONNECTING, status = Status(), servers = emptyMap()) }
        }
        held?.close()
        held = null
        main.post {
            val again = synchronized(lock) {
                worker = null
                wanted
            }
            if (again) connect() else leave()
        }
    }

    private fun leave() {
        val why = synchronized(lock) { ended }
        state.update { it.copy(phase = Phase.DISCONNECTED, ended = why) }
        stopForeground(STOP_FOREGROUND_REMOVE)
        if (why != null) {
            notifications().notify(ENDED_ID, notification("Roommate is off", why.text).setAutoCancel(true).build())
        }
        stopSelf()
    }

    /** Another VPN took over, or the user took back the permission. */
    override fun onRevoke() = disconnect(Ended("Android turned the VPN off: another VPN app took over, or it was turned off in the settings."))

    override fun onDestroy() {
        running = null
        NetworkWatch.onChange = null
        unregisterReceiver(wakeUps)
        synchronized(lock) {
            wanted = false
            tunnel?.stop()
        }
        super.onDestroy()
    }

    // ---- The client

    private inner class Client(private val servers: Servers) : Tunnel.Listener {
        override fun applyNetwork(settings: JSONObject): Int {
            val made = try {
                // With several servers the sites decide, for all apps alike.
                interfaceFor(settings, if (servers.several) null else servers.using.single().choices.config)
            } catch (e: Exception) {
                // What the server sent, or what Android refuses: the client then says that it does not work.
                log(3, "Android did not make the VPN interface: $e")
                null
            } ?: return -1
            held?.close()
            held = made
            return made.dup().detachFd()
        }

        override fun status(status: Status) {
            state.update {
                it.copy(
                    status = status,
                    phase = when {
                        it.phase == Phase.DISCONNECTING -> it.phase
                        status.state == "connected" -> Phase.CONNECTED
                        status.state == "reconnecting" -> Phase.RECONNECTING
                        status.state == "connecting" -> Phase.CONNECTING
                        else -> it.phase
                    },
                )
            }
            main.post { if (synchronized(lock) { worker != null }) show() }
        }

        override fun serverStatus(server: String, status: Status) =
            state.update { it.copy(servers = it.servers + (server to status)) }

        override fun offer(server: String, new: Offer) {
            val profile = servers.all.firstOrNull { it.id == server }?.choices?.config?.profile ?: return
            try {
                Store.learn(server, new, profile)
            } catch (e: CoreException) {
                log(2, e.message.orEmpty())
            }
        }

        override fun log(level: Int, line: String) {
            Log.println(level + Log.DEBUG, "roommate", line)
            if (level == 0) return
            val stamped = "${LocalTime.now().truncatedTo(ChronoUnit.SECONDS)} $line"
            state.update { it.copy(log = (it.log + stamped).takeLast(200)) }
        }
    }

    private fun interfaceFor(settings: JSONObject, config: Config?): ParcelFileDescriptor? {
        val b = Builder().setSession(getString(R.string.app_name)).setMtu(settings.getInt("mtu"))
            .setConfigureIntent(openApp()).setMetered(false)
        b.addAddress(settings.getString("address"), settings.getInt("prefix"))
        settings.getJSONArray("routes").each { b.addRoute(it.getString("address"), it.getInt("prefix")) }
        // The DNS servers are reached through the tunnel, where the client answers or relays.
        settings.getJSONArray("dns").strings().forEach { b.addDnsServer(it).addRoute(it, 32) }

        // Android refuses IPv6 to every app in the VPN unless the VPN has an IPv6 address or says it does not mind.
        val address6 = settings.getString("address6")
        if (address6.isNotEmpty()) {
            b.addAddress(address6, 128)
            settings.getJSONArray("routes6").each { b.addRoute(it.getString("address"), it.getInt("prefix")) }
            if (settings.getBoolean("block_ipv6")) b.addRoute("::", 0)
        } else if (!settings.getBoolean("block_ipv6")) {
            b.allowFamily(OsConstants.AF_INET6)
        }

        if (config?.routing == Routing.APPS) {
            var any = false
            for (app in config.apps) {
                try {
                    b.addAllowedApplication(app)
                    any = true
                } catch (e: PackageManager.NameNotFoundException) {
                    // Removed from the device since.
                }
            }
            // Without an app in the list Android would send all of them.
            if (!any) throw IllegalStateException("none of the chosen apps is on this device")
        } else {
            // This app talks to the server itself.
            b.addDisallowedApplication(packageName)
        }
        return b.establish()
    }

    // ---- The notification

    private fun notifications() = getSystemService(NotificationManager::class.java)

    private fun openApp() = PendingIntent.getActivity(
        this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
    )

    private fun notification(title: String, text: String?): Notification.Builder {
        notifications().createNotificationChannel(
            NotificationChannel(CHANNEL, "VPN status", NotificationManager.IMPORTANCE_LOW).apply { setShowBadge(false) },
        )
        return Notification.Builder(this, CHANNEL).setContentTitle(title).setContentText(text)
            .setStyle(Notification.BigTextStyle().bigText(text))
            .setSmallIcon(if (state.value.phase == Phase.CONNECTED) R.drawable.logo_connected else R.drawable.logo_disconnected)
            .setColor(getColor(R.color.brand)).setContentIntent(openApp())
    }

    /** Only at the start: Android asks for the VPN permission each time, and it may be gone while the client stops. */
    private fun goForeground() {
        val n = statusNotification()
        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(STATUS_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SYSTEM_EXEMPTED)
        } else {
            startForeground(STATUS_ID, n)
        }
        notifications().cancel(ENDED_ID)
    }

    private fun show() = notifications().notify(STATUS_ID, statusNotification())

    private fun statusNotification(): Notification {
        val now = state.value
        val disconnect = PendingIntent.getBroadcast(
            this, 0, Intent(this, DisconnectReceiver::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        return notification(now.phase.words, now.problem).setOngoing(true).setShowWhen(false)
            .setCategory(Notification.CATEGORY_SERVICE)
            .addAction(Notification.Action.Builder(null, "Disconnect", disconnect).build())
            .apply { if (Build.VERSION.SDK_INT >= 31) setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE) }
            .build()
    }

    class DisconnectReceiver : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) = disconnect()
    }

    companion object {
        private const val CHANNEL = "vpn"
        private const val STATUS_ID = 1
        private const val ENDED_ID = 2

        /** In this process: the app's screens, the tile and the service share it. */
        private val state = MutableStateFlow(VpnState())
        val now: StateFlow<VpnState> = state
        private var running: RoommateVpnService? = null

        /** Android has to have allowed the VPN before: see [VpnService.prepare]. */
        fun connect(context: Context) {
            context.startForegroundService(Intent(context, RoommateVpnService::class.java))
        }

        fun disconnect() {
            running?.disconnect()
        }

        fun dismissEnded() = state.update { it.copy(ended = null) }

        /** Uses the services that are chosen now, without connecting again. */
        fun select(server: String, services: Collection<String>) {
            running?.let { me -> synchronized(me.lock) { me.tunnel }?.select(server, services) }
        }

        /** Uses the servers in this order, without connecting again. */
        fun arrange(using: List<Server>) {
            running?.let { me -> synchronized(me.lock) { me.tunnel }?.arrange(using) }
        }

        /** Connects again with the settings as they are now, if the VPN is on. */
        fun restart() {
            running?.let { me -> synchronized(me.lock) { if (me.wanted) me.tunnel?.stop() } }
        }

        /** Whether going from one configuration to the other needs a new connection. */
        private fun restarts(from: Servers, to: Servers): Boolean {
            fun Servers.key() = using.map { s ->
                Triple(s.id, s.takesOver, s.choices.config.copy(ways = null, catalog = null, services = null, way = null))
            }
            return from.key() != to.key()
        }
    }
}

private inline fun JSONArray.each(body: (JSONObject) -> Unit) {
    for (i in 0 until length()) body(getJSONObject(i))
}
