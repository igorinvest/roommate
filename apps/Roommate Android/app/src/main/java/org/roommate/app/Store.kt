package org.roommate.app

import android.content.Context
import android.util.AtomicFile
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException

/** The saved configuration, in the app's own folder, which other apps cannot read and backups leave out. */
object Store {
    private lateinit var file: AtomicFile
    private val current = MutableStateFlow<Choices?>(null)

    /** Null without a profile. */
    val choices: StateFlow<Choices?> = current
    /** The saved profile could not be read. */
    var broken = false
        private set

    fun open(context: Context) {
        file = AtomicFile(File(context.noBackupFilesDir, "config.json"))
        current.value = try {
            read(JSONObject(file.readFully().decodeToString())).let { Choices(it, Core.check(it.profile, it.ways)) }
        } catch (e: FileNotFoundException) {
            null
        } catch (e: Exception) {
            if (e !is JSONException && e !is IOException && e !is CoreException) throw e
            broken = true
            null
        }
    }

    /** Checks and saves a new profile. Choices made for an earlier one are gone. */
    @Synchronized
    fun import(input: String) = set(Config(Core.profile(input)))

    /** Saves what `change` makes of the configuration; null from it, or without a profile, changes nothing. */
    @Synchronized
    fun update(change: (Choices) -> Config?): Boolean {
        val before = current.value ?: return false
        val after = change(before) ?: return false
        if (after == before.config) return false
        set(after)
        return true
    }

    /** Keeps what the server said, if the answer is about this profile. */
    fun learn(offer: Offer, profile: String) {
        update { now ->
            if (now.config.profile != profile) return@update null
            var c = now.config
            if (offer.ways != null && offer.ways != c.ways && runCatching { Core.check(profile, offer.ways) }.isSuccess) {
                // The way in use now stays the choice, also when the server has more of them.
                c = c.copy(way = c.way ?: now.way, ways = offer.ways)
            }
            if (offer.catalog != null) c.copy(catalog = offer.catalog) else c
        }
    }

    @Synchronized
    fun remove() {
        file.delete()
        current.value = null
    }

    private fun set(c: Config) {
        val summary = Core.check(c.profile, c.ways)
        val out = file.startWrite()
        try {
            out.write(json(c).toString().encodeToByteArray())
            file.finishWrite(out)
        } catch (e: IOException) {
            file.failWrite(out)
            throw CoreException("The settings could not be saved: ${e.message}")
        }
        current.value = Choices(c, summary)
    }

    private fun json(c: Config) = JSONObject().apply {
        put("profile", c.profile)
        putOpt("routing", c.routing?.key)
        putOpt("path", c.path?.key)
        put("quic", c.quic)
        putOpt("way", c.way?.key)
        putOpt("ways", c.ways)
        putOpt("services", c.services?.let(::JSONArray))
        put("apps", JSONArray(c.apps))
        putOpt("catalog", c.catalog?.let { list ->
            JSONArray(list.map { JSONObject().put("id", it.id).put("name", it.name).put("selected", it.selected) })
        })
    }

    private fun read(j: JSONObject) = Config(
        profile = j.getString("profile"),
        routing = Routing.entries.firstOrNull { it.key == j.optString("routing") },
        path = Path.entries.firstOrNull { it.key == j.optString("path") },
        quic = j.optBoolean("quic", true),
        way = Core.way(j.optString("way")),
        ways = if (j.has("ways")) j.getString("ways") else null,
        services = j.optJSONArray("services")?.strings(),
        apps = j.optJSONArray("apps")?.strings().orEmpty().toSet(),
        catalog = j.optJSONArray("catalog")?.let(Core::services),
    )
}
