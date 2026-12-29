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
import java.util.UUID

/** The saved configuration, in the app's own folder, which other apps cannot read and backups leave out. */
object Store {
    private lateinit var file: AtomicFile
    private val current = MutableStateFlow<Servers?>(null)

    /** Null without a profile. */
    val servers: StateFlow<Servers?> = current
    /** The saved profile could not be read. */
    var broken = false
        private set

    fun open(context: Context) {
        file = AtomicFile(File(context.noBackupFilesDir, "config.json"))
        current.value = try {
            val saved = JSONObject(file.readFully().decodeToString()).getJSONArray("servers")
            (0 until saved.length()).map { server(saved.getJSONObject(it)) }.ifEmpty { null }?.let(::Servers)
        } catch (e: FileNotFoundException) {
            null
        } catch (e: Exception) {
            if (e !is JSONException && e !is IOException && e !is CoreException) throw e
            broken = true
            null
        }
    }

    /** Checks and adds a new profile. For a server that is there it replaces the old one, and the choices made for it. */
    @Synchronized
    fun import(input: String) {
        val config = Config(Core.profile(input))
        val new = Server(UUID.randomUUID().toString(), Choices(config, Core.check(config.profile)))
        fun Summary.isNew() = server == new.choices.summary.server && port == new.choices.summary.port
        // By its address in the profile, or by one the server told about.
        save(current.value?.adding(new) { it.choices.summary.isNew() || Core.check(it.choices.config.profile).isNew() }
            ?: Servers(listOf(new)))
    }

    /** Saves what `change` makes of the servers; null from it, or without a profile, changes nothing. */
    @Synchronized
    fun change(change: (Servers) -> Servers?): Boolean {
        val before = current.value ?: return false
        val after = change(before) ?: return false
        if (after == before) return false
        // Which one the settings are about is not saved.
        if (after.all == before.all) current.value = after else save(after)
        return true
    }

    /** The same for the configuration of one server; without an id, of the selected one. */
    fun update(id: String? = null, change: (Choices) -> Config?): Boolean = change { now ->
        val s = if (id == null) now.selected else now.all.firstOrNull { it.id == id }
        val config = s?.let { change(it.choices) }
        if (config == null) null else now.with(s.id) { it.copy(choices = Choices(config, Core.check(config.profile, config.ways))) }
    }

    /** Keeps what a server said, if the answer is about this profile. */
    fun learn(id: String, offer: Offer, profile: String) {
        update(id) { now ->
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

    private fun save(new: Servers) {
        val list = JSONArray(new.all.map { json(it.choices.config).put("id", it.id).put("on", it.on).put("takes_over", it.takesOver) })
        val out = file.startWrite()
        try {
            out.write(JSONObject().put("servers", list).toString().encodeToByteArray())
            file.finishWrite(out)
        } catch (e: IOException) {
            file.failWrite(out)
            throw CoreException("The settings could not be saved: ${e.message}")
        }
        current.value = new
    }

    private fun server(j: JSONObject): Server {
        val config = read(j)
        return Server(j.getString("id"), Choices(config, Core.check(config.profile, config.ways)), j.getBoolean("on"), j.getBoolean("takes_over"))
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
