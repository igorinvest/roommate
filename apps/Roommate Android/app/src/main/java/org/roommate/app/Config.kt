package org.roommate.app

/** What goes through Roommate. */
enum class Routing(val key: String) { LISTED("listed"), APPS("apps"), FULL("full") }

/** How TCP connections travel: each as its own stream, or as packets in the tunnel. */
enum class Path(val key: String) { STREAMS("streams"), TUNNEL("tunnel") }

/** A way in: how the device reaches the server. The server says which ones it has. */
enum class Way(val key: String, val label: String, val title: String) {
    REALITY("reality", "REALITY", "Looks like a visit to another website"),
    WEBSOCKET("websocket", "WebSocket", "An ordinary HTTPS connection"),
}

/** `selected`: on by the server's default. The user's choice is [Config.services]. */
data class Service(val id: String, val name: String, val selected: Boolean)

/** What the app saves: the profile, what the server last said it offers, and the user's choices. */
data class Config(
    /** As imported. */
    val profile: String,
    /** Null keeps the profile's choice, here and below. */
    val routing: Routing? = null,
    val path: Path? = null,
    /** Off for networks that carry UDP badly. */
    val quic: Boolean = true,
    val way: Way? = null,
    /** The server's ways in, in the client's own words. Null before the server told. */
    val ways: String? = null,
    val services: List<String>? = null,
    /** The apps that use the VPN, with [Routing.APPS]. */
    val apps: Set<String> = emptySet(),
    /** The services the server offers. Null before it told. */
    val catalog: List<Service>? = null,
)

/** What the client reads in a profile. */
data class Summary(
    val server: String,
    val port: Int,
    val way: Way,
    val ways: List<Way>,
    val routing: Routing,
    val path: Path,
    val quic: Boolean,
    val services: List<String>,
    val offers: Offers?,
) {
    /** `everything`: all traffic, and not only the services in the server's list. */
    data class Offers(val streams: Boolean, val everything: Boolean)
}

/** The choices in use: the user's where there are any and the server allows them, otherwise the profile's. */
data class Choices(val config: Config, val summary: Summary) {
    val ways get() = summary.ways
    val way: Way get() = config.way?.takeIf { it in ways } ?: summary.way
    /** Another way in to try, when the server has one. */
    val otherWay: Way? get() = ways.firstOrNull { it != way }
    val offersQuic get() = way == Way.WEBSOCKET && summary.quic
    val offersStreams get() = summary.offers?.streams != false
    val path: Path get() = if (offersStreams) config.path ?: summary.path else Path.TUNNEL
    val routing: Routing get() = config.routing ?: summary.routing
    val services: List<Service> get() = config.catalog.orEmpty()

    /** The offered services that are on. */
    val chosenServices: Set<String> get() {
        val chosen = (config.services ?: summary.services).toSet()
        return services.filter { if (chosen.isEmpty()) it.selected else it.id in chosen }.mapTo(LinkedHashSet()) { it.id }
    }

    /** With these services on or off, or null: the last one stays on, because none means the server's defaults. */
    fun withServices(ids: Set<String>, on: Boolean): Config? {
        val before = chosenServices
        val chosen = services.map { it.id }.filter { if (it in ids) on else it in before }
        return if (chosen.isEmpty()) null else config.copy(services = chosen)
    }

    /** With this app in the VPN or not, or null: without any app, Android would send every app through it. */
    fun withApp(name: String, on: Boolean): Config? {
        val apps = if (on) config.apps + name else config.apps - name
        return if (apps.isEmpty()) null else config.copy(apps = apps, routing = Routing.APPS)
    }

    /** Why this server cannot do it, or null. */
    fun problem(r: Routing): String? {
        val offers = summary.offers ?: return null
        return when {
            r == Routing.LISTED && offers.everything ->
                "This server has no list of services: it carries everything. Use Everything or Chosen apps."
            r != Routing.LISTED && !offers.everything ->
                "This server carries only the services in its list. Other sites would not open. Use Chosen services."
            else -> null
        }
    }
}
