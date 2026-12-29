package org.roommate.app

/** The C++ client, as src/platform/android/jni.cpp offers it. Text is UTF-8. Use [Core] instead. */
internal object Native {
    /** Called on the thread that is in [run]. */
    interface Listener {
        /** Makes the VPN's interface from the settings (JSON, see tunnel.h). Returns its descriptor, which the client then owns, or -1. */
        fun applyNetwork(settings: ByteArray): Int
        fun status(json: ByteArray)
        fun catalog(json: ByteArray)
        fun ways(text: ByteArray)
        /** The three above for one server of [createSeveral]. */
        fun serverStatus(server: ByteArray, json: ByteArray)
        fun serverCatalog(server: ByteArray, json: ByteArray)
        fun serverWays(server: ByteArray, text: ByteArray)
        fun log(level: Int, line: ByteArray)
        fun systemDns(): IntArray
    }

    /** The C++ side reads the fields by their names. */
    @Suppress("unused")
    class Server(
        @JvmField val id: ByteArray, @JvmField val profile: ByteArray, @JvmField val routing: Int, @JvmField val path: Int,
        @JvmField val quic: Boolean, @JvmField val way: ByteArray, @JvmField val ways: ByteArray,
        @JvmField val services: Array<ByteArray>?, @JvmField val on: Boolean, @JvmField val takesOver: Boolean,
    )

    init {
        System.loadLibrary("roommate")
    }

    /** {error, summary}: one of them is null. */
    external fun check(profile: ByteArray, ways: ByteArray?): Array<ByteArray?>
    /** {error, profile}: one of them is null. */
    external fun profileFromLink(link: ByteArray): Array<ByteArray?>

    /** Throws IllegalArgumentException when the profile is not valid. */
    external fun create(
        profile: ByteArray, routing: Int, path: Int, quic: Boolean, way: ByteArray, ways: ByteArray,
        services: Array<ByteArray>?, askSeconds: Int, listener: Listener,
    ): Long
    /** For the servers that are on, the first one first. `listsFolder`: where the client keeps what they listed. */
    external fun createSeveral(servers: Array<Server>, listsFolder: ByteArray, listener: Listener): Long
    external fun run(tunnel: Long): Int
    external fun stop(tunnel: Long)
    external fun select(tunnel: Long, server: ByteArray, services: Array<ByteArray>)
    external fun arrange(tunnel: Long, servers: Array<ByteArray>, takesOver: BooleanArray)
    external fun networkChanged(tunnel: Long)
    external fun woke(tunnel: Long)
    external fun free(tunnel: Long)
    external fun errorText(code: Int): ByteArray
    external fun isLoginError(code: Int): Boolean
}
