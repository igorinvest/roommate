package org.roommate.app

import org.json.JSONArray
import org.json.JSONObject

/** What a server says it offers. */
data class Offer(val ways: String? = null, val catalog: List<Service>? = null)

/** Words for the user. */
class CoreException(message: String) : Exception(message)

/** The connection as the client reports it. */
data class Status(
    val state: String = "", val transport: String = "", val error: String = "",
    /** Why the last attempt failed, and how many failed in a row. */
    val problem: String = "", val attempt: Int = 0,
) {
    constructor(json: JSONObject) : this(
        json.getString("state"), json.getString("transport"), json.getString("error"),
        json.getString("problem"), json.getInt("attempt"),
    )
}

/** The C++ client's functions with Kotlin types. */
object Core {
    fun check(profile: String, ways: String? = null): Summary {
        val (error, summary) = Native.check(profile.encodeToByteArray(), ways?.encodeToByteArray())
        if (summary == null) throw CoreException(error?.decodeToString() ?: "The profile could not be read.")
        val j = JSONObject(summary.decodeToString())
        return Summary(
            server = j.getString("server"),
            port = j.getInt("port"),
            way = way(j.getString("way")) ?: Way.REALITY,
            ways = j.getJSONArray("ways").strings().mapNotNull(::way),
            routing = if (j.getString("routing") == "listed") Routing.LISTED else Routing.FULL,
            path = if (j.getString("path") == "tunnel") Path.TUNNEL else Path.STREAMS,
            quic = j.getBoolean("quic"),
            services = j.getJSONArray("services").strings(),
            offers = j.optJSONObject("offers")?.let {
                Summary.Offers(it.getBoolean("streams"), it.getBoolean("everything"))
            },
        )
    }

    /** The profile in what the user pasted or opened: a roommate://import/ link, or the profile itself. */
    fun profile(input: String): String {
        val text = input.trim()
        if (!text.startsWith("roommate://")) return text
        val (error, profile) = Native.profileFromLink(text.encodeToByteArray())
        return profile?.decodeToString() ?: throw CoreException(error?.decodeToString() ?: "Not a Roommate import link.")
    }

    /** Signs in, reads what the server offers and leaves. The VPN stays off. Blocks for up to 15 seconds. */
    fun ask(config: Config): Offer {
        var offer = Offer()
        var problem = ""
        val tunnel = Tunnel.asking(config, seconds = 15, listener = object : Tunnel.Listener {
            override fun status(status: Status) {
                if (status.problem.isNotEmpty()) problem = status.problem
            }
            override fun offer(server: String, new: Offer) {
                offer = Offer(new.ways ?: offer.ways, new.catalog ?: offer.catalog)
            }
        })
        val code = tunnel.run()
        if (code == 0) return offer
        throw CoreException(if (isLogin(code)) errorText(code) else problem.ifEmpty { "The server did not answer." })
    }

    fun errorText(code: Int) = Native.errorText(code).decodeToString()
    /** The server did not accept the profile. */
    fun isLogin(code: Int) = Native.isLoginError(code)

    fun way(key: String) = Way.entries.firstOrNull { it.key == key }

    fun services(array: JSONArray) = (0 until array.length()).map {
        val s = array.getJSONObject(it)
        Service(s.getString("id"), s.getString("name"), s.getBoolean("selected"))
    }
}

internal fun JSONArray.strings() = (0 until length()).map { getString(it) }

/** One run of the client. */
class Tunnel private constructor(private val listener: Listener, create: (Native.Listener) -> Long) {
    /** Called on the thread that is in [run]. */
    interface Listener {
        fun applyNetwork(settings: JSONObject): Int = -1
        /** Of all servers together. */
        fun status(status: Status) {}
        fun serverStatus(server: String, status: Status) {}
        /** `server` is empty for the one that is asked. */
        fun offer(server: String, new: Offer) {}
        fun log(level: Int, line: String) {}
        fun systemDns(): IntArray = NetworkWatch.dns
    }

    private val lock = Any()
    /** [stop] was called. */
    @Volatile var stopping = false
        private set
    private var handle = create(Bridge())

    /** Blocks until [stop], or until the client gives up. Only once. */
    fun run(): Int {
        val h = handle
        val code = Native.run(h)
        synchronized(lock) { handle = 0 }
        Native.free(h)
        return code
    }

    fun stop() {
        stopping = true
        with { Native.stop(it) }
    }

    fun select(server: String, services: Collection<String>) =
        with { Native.select(it, server.encodeToByteArray(), bytes(services)) }
    /** The servers in use in a new order. */
    fun arrange(servers: List<Server>) = with { h ->
        Native.arrange(h, bytes(servers.map { it.id }), BooleanArray(servers.size) { servers[it].takesOver })
    }
    fun networkChanged() = with { Native.networkChanged(it) }
    fun woke() = with { Native.woke(it) }

    private inline fun with(body: (Long) -> Unit) = synchronized(lock) { if (handle != 0L) body(handle) }

    private inner class Bridge : Native.Listener {
        override fun applyNetwork(settings: ByteArray) =
            if (stopping) -1 else listener.applyNetwork(JSONObject(settings.decodeToString()))
        override fun status(json: ByteArray) {
            // The client ignores a stop from before it runs.
            if (stopping) stop()
            listener.status(Status(JSONObject(json.decodeToString())))
        }
        override fun catalog(json: ByteArray) = serverCatalog(ByteArray(0), json)
        override fun ways(text: ByteArray) = serverWays(ByteArray(0), text)
        override fun serverStatus(server: ByteArray, json: ByteArray) =
            listener.serverStatus(server.decodeToString(), Status(JSONObject(json.decodeToString())))
        override fun serverCatalog(server: ByteArray, json: ByteArray) = listener.offer(
            server.decodeToString(), Offer(catalog = Core.services(JSONObject(json.decodeToString()).getJSONArray("services"))),
        )
        override fun serverWays(server: ByteArray, text: ByteArray) =
            listener.offer(server.decodeToString(), Offer(ways = text.decodeToString()))
        override fun log(level: Int, line: ByteArray) = listener.log(level, line.decodeToString())
        override fun systemDns() = listener.systemDns()
    }

    companion object {
        /** Only asks a server what it offers. */
        fun asking(config: Config, seconds: Int, listener: Listener) = Tunnel(listener) {
            Native.create(
                config.profile.encodeToByteArray(), routing(config), path(config), config.quic,
                config.way?.key.orEmpty().encodeToByteArray(), config.ways.orEmpty().encodeToByteArray(),
                config.services?.let(::bytes), seconds, it,
            )
        }

        /** Uses all servers that are on. */
        fun of(servers: List<Server>, listsFolder: String, listener: Listener) = Tunnel(listener) {
            Native.createSeveral(Array(servers.size) { i ->
                val s = servers[i]
                val c = s.choices.config
                Native.Server(
                    s.id.encodeToByteArray(), c.profile.encodeToByteArray(), routing(c), path(c), c.quic,
                    c.way?.key.orEmpty().encodeToByteArray(), c.ways.orEmpty().encodeToByteArray(),
                    c.services?.let(::bytes), s.on, s.takesOver,
                )
            }, listsFolder.encodeToByteArray(), it)
        }

        private fun routing(c: Config) = when (c.routing) {
            null -> 0
            Routing.LISTED -> 2
            Routing.APPS, Routing.FULL -> 1  // Android chooses the apps; the client carries all they send
        }
        private fun path(c: Config) = when (c.path) {
            null -> 0
            Path.STREAMS -> 1
            Path.TUNNEL -> 2
        }
        private fun bytes(list: Collection<String>) = Array(list.size) { list.elementAt(it).encodeToByteArray() }
    }
}
