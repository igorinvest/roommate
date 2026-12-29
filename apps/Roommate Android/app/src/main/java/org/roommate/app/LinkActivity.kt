package org.roommate.app

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import kotlinx.coroutines.flow.MutableStateFlow

/**
 * Takes the import links that other apps open. Not the main activity itself: Android keeps the link that started an
 * activity, and would offer an old one again whenever the user comes back to the app.
 */
class LinkActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        intent.data?.let { waiting.value = it.toString() }
        startActivity(Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        finish()
    }

    companion object {
        /** A link the user has not seen yet. */
        val waiting = MutableStateFlow<String?>(null)
    }
}
