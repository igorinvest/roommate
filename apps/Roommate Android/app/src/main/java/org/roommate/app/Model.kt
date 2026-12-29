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
    /** When each server last answered, by its profile: moving between pages does not ask again. */
    private val asked = HashMap<String, Long>()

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

    fun remove(id: String) = trying {
        askError = null
        val left = Store.servers.value?.without(id)
        if (left == null) {
            RoommateVpnService.disconnect()
            Store.remove()
        } else if (Store.change { it.without(id) }) {
            RoommateVpnService.restart()
        }
    }

    /** The one the settings are about. */
    fun select(id: String) = trying {
        askError = null
        Store.change { it.copy(selectedId = id) }
    }

    fun switch(id: String, on: Boolean) = trying { if (Store.change { it.switched(id, on) }) RoommateVpnService.restart() }

    /** Changes the order or who takes over, without connecting again. */
    fun arrange(what: (Servers) -> Servers?) = trying {
        if (Store.change(what)) Store.servers.value?.let { RoommateVpnService.arrange(it.using) }
    }

    /** Changes a setting that needs a new connection. */
    fun change(id: String? = null, what: (Choices) -> Config?) = trying {
        if (Store.update(id, what) && Store.servers.value?.let { s -> id != null || s.selected.on } == true) RoommateVpnService.restart()
    }

    fun setServices(ids: Set<String>, on: Boolean) = trying {
        if (Store.update { it.withServices(ids, on) }) {
            Store.servers.value?.selected?.let { s -> s.choices.config.services?.let { RoommateVpnService.select(s.id, it) } }
        }
    }

    fun ask(again: Boolean = false) {
        val server = Store.servers.value?.selected ?: return
        val config = server.choices.config
        if (asking || RoommateVpnService.now.value.phase != Phase.DISCONNECTED) return
        val at = asked[config.profile]
        if (!again && at != null && SystemClock.elapsedRealtime() - at < 60_000) return
        asking = true
        askError = null
        viewModelScope.launch {
            val answer = withContext(Dispatchers.IO) {
                runCatching { Core.ask(config).also { Store.learn(server.id, it, config.profile) } }
            }
            asking = false
            answer.onSuccess { asked[config.profile] = SystemClock.elapsedRealtime() }
            // Another server is shown by now, or it has another profile.
            if (Store.servers.value?.selected?.choices?.config?.profile != config.profile) return@launch ask()
            answer.onFailure { askError = it.message }
        }
    }

    private inline fun trying(body: () -> Unit) = try {
        body()
    } catch (e: CoreException) {
        error = e.message
    }
}
