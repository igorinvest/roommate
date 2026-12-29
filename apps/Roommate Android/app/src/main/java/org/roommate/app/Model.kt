package org.roommate.app

import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** What the screens do. What they show comes from [Store] and [RoommateVpnService]. */
class Model : ViewModel() {
    /** A link that opened the app, or what the user typed. */
    var link by mutableStateOf("")
    var linkFromOutside by mutableStateOf(false)
    var error by mutableStateOf(if (Store.broken) "The saved profile cannot be read. Add a new import link." else null)
    /** Asking the server what it offers, with the VPN off; and why that did not work. */
    var asking by mutableStateOf(false)
        private set
    var askError by mutableStateOf<String?>(null)
        private set
    /** When the server last answered, and about which profile: moving between pages does not ask again. */
    private var asked: Pair<String, Long>? = null

    /** Shows a link from another app, for the user to decide. */
    fun offer(text: String) {
        link = text
        linkFromOutside = true
        error = null
    }

    fun import(input: String, done: () -> Unit = {}) = trying {
        Store.import(input)
        link = ""
        linkFromOutside = false
        error = null
        askError = null
        RoommateVpnService.dismissEnded()
        RoommateVpnService.restart()
        done()
    }

    fun removeProfile() {
        RoommateVpnService.disconnect()
        Store.remove()
        askError = null
    }

    /** Changes a setting that needs a new connection. */
    fun change(what: (Choices) -> Config?) = trying { if (Store.update(what)) RoommateVpnService.restart() }

    fun setServices(ids: Set<String>, on: Boolean) = trying {
        if (Store.update { it.withServices(ids, on) }) {
            Store.choices.value?.config?.services?.let(RoommateVpnService::select)
        }
    }

    fun ask(again: Boolean = false) {
        val config = Store.choices.value?.config ?: return
        if (asking || RoommateVpnService.now.value.phase != Phase.DISCONNECTED) return
        val (profile, at) = asked ?: ("" to 0L)
        if (!again && profile == config.profile && SystemClock.elapsedRealtime() - at < 60_000) return
        asking = true
        askError = null
        viewModelScope.launch {
            val answer = withContext(Dispatchers.IO) { runCatching { Core.ask(config).also { Store.learn(it, config.profile) } } }
            asking = false
            if (Store.choices.value?.config?.profile != config.profile) return@launch ask(again = true)
            answer.onSuccess { asked = config.profile to SystemClock.elapsedRealtime() }.onFailure { askError = it.message }
        }
    }

    private inline fun trying(body: () -> Unit) = try {
        body()
    } catch (e: CoreException) {
        error = e.message
    }
}
