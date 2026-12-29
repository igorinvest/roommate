package org.roommate.app

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.os.Build
import android.provider.Settings
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.core.graphics.drawable.toBitmap
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** `direct`: opened from the first screen, so "back" goes there. */
enum class Page(val title: String, val direct: Boolean = false) {
    LIST("Settings"), SERVERS("Servers"), CONNECTION("Connection"), TRAFFIC("Traffic"), DIAGNOSTICS("Diagnostics"),
    SERVERS_ONLY("Servers", true), DIAGNOSTICS_ONLY("Diagnostics", true),
}

@Composable
fun SettingsScreen(model: Model, page: Page, back: () -> Unit, open: (Page) -> Unit) {
    val servers by Store.servers.collectAsState()
    val now by RoommateVpnService.now.collectAsState()
    val all = servers ?: return LaunchedEffect(Unit) { back() }
    val c = all.selected.choices
    Column(Modifier.fillMaxSize()) {
        Row(Modifier.fillMaxWidth().height(64.dp).padding(horizontal = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            IconButton(back) { Icon(painterResource(R.drawable.back), "Back") }
            Text(page.title, style = MaterialTheme.typography.titleLarge)
        }
        // Also when the VPN turns off while this is open.
        if (page == Page.CONNECTION || page == Page.TRAFFIC) {
            LaunchedEffect(now.phase, c.config.profile) { model.ask() }
        }
        when (page) {
            Page.LIST -> ListPage(open)
            Page.CONNECTION -> ConnectionPage(model, all, c, now)
            Page.TRAFFIC -> TrafficPage(model, all, c, now)
            Page.SERVERS, Page.SERVERS_ONLY -> ServersPage(model, all, now)
            Page.DIAGNOSTICS, Page.DIAGNOSTICS_ONLY -> DiagnosticsPage(all, now)
        }
    }
}

@Composable
private fun Scrolling(content: @Composable () -> Unit) = Column(
    Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp), Arrangement.spacedBy(20.dp),
) { content() }

@Composable
private fun ListPage(open: (Page) -> Unit) = Scrolling {
    val context = LocalContext.current
    Card {
        LinkRow("Servers", "Add, remove or order them") { open(Page.SERVERS) }
        LinkRow("Connection", "How this device reaches a server") { open(Page.CONNECTION) }
        LinkRow("Traffic", "What goes through Roommate") { open(Page.TRAFFIC) }
        LinkRow("Diagnostics", "What happened during the connection") { open(Page.DIAGNOSTICS) }
    }
    Card("Android can keep Roommate connected, also after a restart. Tap the gear next to Roommate, then turn on Always-on VPN.") {
        LinkRow("Always-on VPN", "In Android's settings") {
            runCatching { context.startActivity(Intent(Settings.ACTION_VPN_SETTINGS)) }
        }
    }
}

@Composable
private fun LinkRow(title: String, detail: String, onClick: () -> Unit) {
    Column(Modifier.fillMaxWidth().clickable(onClick = onClick).padding(horizontal = 16.dp, vertical = 12.dp)) {
        Text(title, style = MaterialTheme.typography.bodyLarge)
        Note(detail)
    }
}

/** Which server the settings below are about, when there are several. */
@Composable
private fun ServerChoice(model: Model, all: Servers) {
    if (all.all.size < 2) return
    Card {
        Text("Server", inset, style = MaterialTheme.typography.labelLarge)
        for (s in all.all) ChoiceRow(s.name, selected = s.id == all.selected.id) { model.select(s.id) }
    }
}

/** While the server has not said what it offers: that it is being asked, or why that did not work. */
@Composable
private fun Asking(model: Model, c: Choices, now: VpnState) {
    val error = model.askError
    if (now.phase != Phase.DISCONNECTED) return
    if (model.asking && c.config.ways == null) {
        Card {
            Row(Modifier.padding(16.dp, 8.dp), Arrangement.spacedBy(14.dp), Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                Note("Asking the server what it offers…")
            }
        }
    } else if (!model.asking && error != null) {
        Card {
            ProblemText(error, Modifier.padding(16.dp, 8.dp))
            TextButton({ model.ask(again = true) }, Modifier.padding(horizontal = 8.dp)) { Text("Try again") }
        }
    }
}

private val inset = Modifier.padding(horizontal = 16.dp, vertical = 8.dp)

/** Every kind is listed; one the server does not have says so when picked, and the choice stays as it was. */
@Composable
private fun ConnectionPage(model: Model, all: Servers, c: Choices, now: VpnState) = Scrolling {
    var refused by remember(c.config) { mutableStateOf<Any?>(null) }
    val told = c.config.ways != null
    val reconnects = if (now.phase == Phase.CONNECTED) " Changing it reconnects Roommate." else ""
    fun no(what: String) = if (told) "This server does not offer $what." else "The server has not said yet whether it offers $what."

    ServerChoice(model, all)
    Asking(model, c, now)
    Card("Both are equally private. If Roommate does not connect from a network, try the other one.$reconnects") {
        for (w in Way.entries) {
            ChoiceRow(w.title, w.label, c.way == w) {
                if (w in c.ways) model.change { it.config.copy(way = w) } else refused = w
            }
        }
        val kept = c.config.way
        when (val r = refused) {
            is Way -> ProblemText(no(r.label), inset)
            else -> if (kept != null && kept !in c.ways) {
                ProblemText("This server no longer offers ${kept.label}. Roommate uses ${c.way.label}.", inset)
            }
        }
    }
    Card(
        "Usually faster. Turn it off on a network where Roommate connects but is slow: some networks carry UDP badly." +
            if (c.offersQuic) reconnects else "",
    ) {
        SwitchRow("Use QUIC", on = c.offersQuic && c.config.quic) { on ->
            if (c.offersQuic) model.change { it.config.copy(quic = on) } else refused = "quic"
        }
        if (refused == "quic") {
            ProblemText(if (c.way != Way.WEBSOCKET) "QUIC works only with WebSocket." else no("QUIC"), inset)
        }
    }
    Card(
        (if (c.path == Path.STREAMS) "Each connection travels on its own, which is much faster on poor networks."
        else "Everything travels as packets in one tunnel. Try it if something does not work with streams.") + reconnects,
    ) {
        Text("Connections travel as", inset, style = MaterialTheme.typography.labelLarge)
        ChoiceRow("Streams", selected = c.path == Path.STREAMS) {
            if (c.offersStreams) model.change { it.config.copy(path = Path.STREAMS) } else refused = Path.STREAMS
        }
        ChoiceRow("Tunnel", selected = c.path == Path.TUNNEL) { model.change { it.config.copy(path = Path.TUNNEL) } }
        if (refused == Path.STREAMS) ProblemText("This server does not offer streams.", inset)
    }
}

/** An app the user can choose. */
private class InstalledApp(val name: String, val label: String, val icon: Bitmap?)

private fun installedApps(context: Context): List<InstalledApp> {
    val packages = context.packageManager
    return packages.queryIntentActivities(Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER), 0)
        .map { it.activityInfo.applicationInfo }.distinctBy { it.packageName }.filter { it.packageName != context.packageName }
        .map { InstalledApp(it.packageName, it.loadLabel(packages).toString(), runCatching { it.loadIcon(packages).toBitmap(96, 96) }.getOrNull()) }
        .sortedBy { it.label.lowercase() }
}

/** The services or apps can be many: a lazy list makes only the rows in view. */
@Composable
private fun TrafficPage(model: Model, all: Servers, c: Choices, now: VpnState) {
    var refused by remember(c.config) { mutableStateOf<Routing?>(null) }
    // Apps are to be chosen, but none is yet: the choice counts from the first one.
    var choosingApps by remember(c.config.routing) { mutableStateOf(false) }
    var search by remember { mutableStateOf("") }
    var onlyOn by remember { mutableStateOf(false) }
    // With several servers there is nothing to choose but the services of each.
    val shownRouting = if (all.several) Routing.LISTED else if (choosingApps) Routing.APPS else c.routing
    val context = LocalContext.current
    val apps by produceState<List<InstalledApp>?>(null, shownRouting == Routing.APPS) {
        if (shownRouting == Routing.APPS) value = withContext(Dispatchers.IO) { installedApps(context) }
    }
    val privateDns by NetworkWatch.privateDns.collectAsState()
    val chosen = c.chosenServices

    fun matches(name: String) = search.isBlank() || name.contains(search.trim(), ignoreCase = true)

    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(16.dp)) {
        item {
            Column(verticalArrangement = Arrangement.spacedBy(20.dp)) {
                ServerChoice(model, all)
                Asking(model, c, now)
                if (all.several) Card {
                    Note(
                        when {
                            c.summary.offers?.everything == true ->
                                "This server has no list of services: it carries every site that no server above it has."
                            c.services.isEmpty() -> "This server has not said yet which services it has."
                            else -> "The services below go to this server, unless one above it in Servers has them too. This counts for all apps."
                        },
                        inset,
                    )
                    if (privateDns != null) ProblemText(privateDnsProblem(privateDns), inset)
                } else Card(
                    when (shownRouting) {
                        Routing.LISTED -> "Only the services you choose go through Roommate. Everything else goes directly, at full speed."
                        Routing.APPS -> "Everything the chosen apps send goes through Roommate. Other apps go directly."
                        Routing.FULL -> "All traffic from this device goes through Roommate."
                    } + if (now.phase == Phase.CONNECTED) " Switching between them reconnects Roommate." else "",
                ) {
                    @Composable
                    fun choice(r: Routing, title: String) = ChoiceRow(title, selected = shownRouting == r) {
                        choosingApps = false
                        when {
                            c.problem(r) != null -> refused = r
                            r == Routing.APPS && c.config.apps.isEmpty() -> choosingApps = true
                            else -> model.change { it.config.copy(routing = r) }
                        }
                    }
                    choice(Routing.LISTED, "Chosen services")
                    choice(Routing.APPS, "Chosen apps")
                    choice(Routing.FULL, "Everything")
                    val problem = refused?.let(c::problem) ?: c.problem(c.routing)
                    if (problem != null) ProblemText(problem, inset)
                    else if (choosingApps) ProblemText("Choose at least one app below. Until then nothing changes.", inset)
                    else if (shownRouting == Routing.LISTED && privateDns != null) ProblemText(privateDnsProblem(privateDns), inset)
                }
            }
        }
        if (shownRouting == Routing.LISTED && c.services.isNotEmpty()) {
            val shown = c.services.filter { (!onlyOn || it.id in chosen) && matches(it.name) }
            finder("Search ${c.services.size} services", search, { search = it }, onlyOn, { onlyOn = it }, chosen.size) {
                val ids = shown.mapTo(HashSet()) { it.id }
                TextButton({ model.setServices(ids, true) }, enabled = shown.isNotEmpty()) { Text("All on") }
                TextButton({ model.setServices(ids, false) }, enabled = (chosen - ids).isNotEmpty()) { Text("All off") }
            }
            items(shown, key = { it.id }) { s ->
                SwitchRow(s.name, on = s.id in chosen, enabled = chosen != setOf(s.id)) { model.setServices(setOf(s.id), it) }
            }
            if (shown.isEmpty()) item { Note("Nothing matches.", inset) }
            if (chosen.size == 1) item { Note("At least one service stays on.", inset) }
        }
        if (shownRouting == Routing.APPS) {
            val on = c.config.apps
            val all = apps
            if (all == null) {
                item { Box(Modifier.fillMaxWidth().padding(32.dp), Alignment.Center) { CircularProgressIndicator() } }
            } else {
                val shown = all.filter { (!onlyOn || it.name in on) && matches(it.label) }
                finder("Search ${all.size} apps", search, { search = it }, onlyOn, { onlyOn = it }, all.count { it.name in on }) {}
                items(shown, key = { it.name }) { app ->
                    val last = c.routing == Routing.APPS && on == setOf(app.name)
                    SwitchRow(app.label, on = app.name in on, enabled = !last, before = {
                        if (app.icon != null) Image(app.icon.asImageBitmap(), null, Modifier.size(36.dp)) else Box(Modifier.size(36.dp))
                    }) { value -> model.change { it.withApp(app.name, value) } }
                }
                if (shown.isEmpty()) item { Note("Nothing matches.", inset) }
                if (c.routing == Routing.APPS && on.size == 1) item { Note("At least one app stays on.", inset) }
            }
        }
    }
}

private fun LazyListScope.finder(
    hint: String, search: String, onSearch: (String) -> Unit, onlyOn: Boolean, onOnlyOn: (Boolean) -> Unit, count: Int,
    actions: @Composable () -> Unit,
) = item {
    Column(Modifier.padding(top = 20.dp)) {
        OutlinedTextField(search, onSearch, Modifier.fillMaxWidth(), singleLine = true, placeholder = { Text(hint) })
        Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
            FilterChip(!onlyOn, { onOnlyOn(false) }, { Text("All") })
            FilterChip(onlyOn, { onOnlyOn(true) }, { Text("On ($count)") })
            Box(Modifier.weight(1f))
            actions()
        }
    }
}

/** The servers in the order that decides which one gets a site that several of them have. */
@Composable
private fun ServersPage(model: Model, all: Servers, now: VpnState) = Scrolling {
    var removing by remember { mutableStateOf<Server?>(null) }
    var adding by remember { mutableStateOf(false) }
    if (adding) {
        ImportForm(model, "Add a server") { adding = false }
        model.error?.let { ProblemText(it) }
        TextButton({ adding = false }) { Text("Cancel") }
        return@Scrolling
    }
    val many = all.all.size > 1
    if (many) {
        Note(
            "A site goes to the first server that has it; a site that none has goes directly. If that server is down, " +
                "the next one that has the site takes over; if there is none, the site does not open." +
                if (all.using.size == Servers.MOST_ON) " At most ${Servers.MOST_ON} can be on." else "",
        )
    }
    for (s in all.all) Card {
        val status = now.servers[s.id]?.takeIf { s.on && now.phase.on }
        if (many) {
            SwitchRow(s.name, on = s.on, enabled = all.switched(s.id, !s.on) != null) { model.switch(s.id, it) }
        } else {
            Text(s.name, inset, style = MaterialTheme.typography.bodyLarge)
        }
        if (status != null) Note(status.words, inset)
        if (s.on && all.several && !s.known) {
            ProblemText("Its services are not known until it has been reached once. Until then no site goes to it.", inset)
        }
        if (many) {
            SwitchRow("May take over from others", on = s.takesOver) { over ->
                model.arrange { it.with(s.id) { x -> x.copy(takesOver = over) } }
            }
        }
        Row(Modifier.padding(horizontal = 8.dp)) {
            if (many) {
                TextButton({ model.arrange { it.moved(s.id, -1) } }, enabled = s != all.all.first()) { Text("Move up") }
                TextButton({ model.arrange { it.moved(s.id, 1) } }, enabled = s != all.all.last()) { Text("Move down") }
            }
            TextButton({ removing = s }) { Text("Remove…") }
        }
    }
    Card("A new link for a server that is here replaces its profile.") {
        LinkRow("Add a server…", "With the import link or file you were sent") {
            model.error = null
            adding = true
        }
    }
    removing?.let { s ->
        AlertDialog(
            onDismissRequest = { removing = null },
            title = { Text("Remove ${s.name}?") },
            text = { Text("Roommate forgets the profile. You need the import link or file to add it again.") },
            confirmButton = {
                TextButton({
                    removing = null
                    model.remove(s.id)
                }) { Text("Remove") }
            },
            dismissButton = { TextButton({ removing = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun DiagnosticsPage(all: Servers, now: VpnState) = Column(Modifier.fillMaxSize().padding(16.dp), Arrangement.spacedBy(12.dp)) {
    val context = LocalContext.current
    val scroll = rememberScrollState()
    LaunchedEffect(now.log.size) { scroll.scrollTo(scroll.maxValue) }
    Box(
        Modifier.weight(1f).fillMaxWidth().background(MaterialTheme.colorScheme.surfaceContainer, RoundedCornerShape(16.dp))
            .padding(12.dp).verticalScroll(scroll),
    ) {
        SelectionContainer {
            Text(
                now.log.joinToString("\n").ifEmpty { "No log yet. Roommate keeps its recent log while it is open or connected." },
                style = MaterialTheme.typography.bodySmall, fontFamily = FontFamily.Monospace,
            )
        }
    }
    Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween, Alignment.CenterVertically) {
        val over = now.status.transport
        Note(if (now.phase == Phase.CONNECTED && over.isNotEmpty()) "Connected over ${transport(over)}" else now.phase.words)
        Button({
            context.getSystemService(ClipboardManager::class.java)
                .setPrimaryClip(ClipData.newPlainText("Roommate report", report(all, now)))
        }) { Text("Copy report") }
    }
}

private fun transport(name: String) = when (name) {
    "reality" -> "REALITY"
    "ws" -> "WebSocket"
    "quic" -> "QUIC"
    else -> name
}

/** The system, the state and the recent log: no secrets from the profile. */
private fun report(all: Servers, now: VpnState) = buildList {
    add("Roommate")
    add("Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT}), ${Build.MANUFACTURER} ${Build.MODEL}")
    add("State: ${now.phase.words}")
    for (s in all.using) {
        val c = s.choices
        val status = now.servers[s.id]?.takeIf { now.phase.on }
        val over = if (status?.state == "connected") " over ${transport(status.transport)}" else ""
        add("Server: ${c.way.label}, ${c.path.key}${if (all.several) "" else ", ${c.routing.key}"}; ${status?.words ?: "not used now"}$over")
    }
    if (now.status.error.isNotEmpty()) add("Last error: ${now.status.error}")
    (now.problem ?: now.ended?.text)?.let { add("Problem: $it") }
    NetworkWatch.privateDns.value?.let { add("Private DNS is set") }
    add("")
    addAll(now.log)
}.joinToString("\n")
