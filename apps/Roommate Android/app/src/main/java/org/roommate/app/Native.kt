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
        fun log(level: Int, line: ByteArray)
        fun systemDns(): IntArray
    }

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
    external fun run(tunnel: Long): Int
    external fun stop(tunnel: Long)
    external fun select(tunnel: Long, services: Array<ByteArray>)
    external fun networkChanged(tunnel: Long)
    external fun woke(tunnel: Long)
    external fun free(tunnel: Long)
    external fun errorText(code: Int): ByteArray
    external fun isLoginError(code: Int): Boolean
}
