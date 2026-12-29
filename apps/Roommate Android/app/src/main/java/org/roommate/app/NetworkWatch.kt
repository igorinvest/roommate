package org.roommate.app

import android.content.Context
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Build
import android.os.Handler
import android.os.Looper
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import java.net.Inet4Address
import java.nio.ByteBuffer

/** The network under the VPN: Wi-Fi, mobile or cable. */
object NetworkWatch {
    /** Its IPv4 resolvers. */
    @Volatile var dns = IntArray(0)
        private set
    /** The device moved to another network, or got another address there. */
    @Volatile var onChange: (() -> Unit)? = null

    private val privateName = MutableStateFlow<String?>(null)
    /** The server chosen under "Private DNS" in Android's settings. Names then do not reach the VPN. */
    val privateDns: StateFlow<String?> = privateName

    private var last: Pair<Network, Set<Inet4Address>>? = null

    fun start(context: Context) {
        val manager = context.getSystemService(ConnectivityManager::class.java)
        // Not the default network: Android can name our own VPN there, although this app is not in it. A request like
        // this one leaves VPNs out.
        val request = NetworkRequest.Builder().addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build()
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onLinkPropertiesChanged(network: Network, link: LinkProperties) {
                dns = link.dnsServers.filterIsInstance<Inet4Address>()
                    .map { ByteBuffer.wrap(it.address).int }.toIntArray()
                privateName.value = link.privateDnsServerName
                val now = network to link.linkAddresses.mapNotNull { it.address as? Inet4Address }.toSet()
                val changed = last != null && last != now
                last = now
                if (changed) onChange?.invoke()
            }
        }
        if (Build.VERSION.SDK_INT >= 31) {
            manager.registerBestMatchingNetworkCallback(request, callback, Handler(Looper.getMainLooper()))
        } else {
            manager.requestNetwork(request, callback)
        }
    }
}
