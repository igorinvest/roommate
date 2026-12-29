package org.roommate.app

import android.app.Application

class RoommateApp : Application() {
    // Also when the system starts only the VPN service or the tile.
    override fun onCreate() {
        super.onCreate()
        Store.open(this)
        NetworkWatch.start(this)
    }
}
