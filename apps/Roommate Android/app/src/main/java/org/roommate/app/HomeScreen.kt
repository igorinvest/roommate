package org.roommate.app

import android.content.Context
import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp

/** One switch and the state; everything else is one tap away. */
@Composable
fun HomeScreen(model: Model, connect: () -> Unit, open: (Page) -> Unit) {
    val servers by Store.servers.collectAsState()
    val now by RoommateVpnService.now.collectAsState()
    val privateDns by NetworkWatch.privateDns.collectAsState()
    val all = servers
    // The only server in use, if it is one.
    val c = all?.using?.singleOrNull()?.choices
    // A link that came while there is a profile: the user decides about it here.
    val adding = all != null && model.linkFromOutside
    val stay = {
        model.link = ""
        model.linkFromOutside = false
    }
    BackHandler(adding, stay)

    Column(Modifier.fillMaxSize().padding(horizontal = 20.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        Row(Modifier.fillMaxWidth().height(64.dp), Arrangement.SpaceBetween, Alignment.CenterVertically) {
            Text("Roommate", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
            if (adding) TextButton(stay) { Text("Cancel") }
            else if (all != null) TextButton({ open(Page.LIST) }) { Text("Settings") }
        }
        Column(
            Modifier.weight(1f).widthIn(max = 460.dp).verticalScroll(rememberScrollState()),
            Arrangement.Center, Alignment.CenterHorizontally,
        ) {
            if (all == null || adding) {
                ImportForm(model, if (adding) "Add a server" else "Add your profile")
            } else {
                Logo(now.phase == Phase.CONNECTED, 88)
                Spacer(Modifier.height(28.dp))
                ConnectSwitch(now.phase) { if (now.phase.on) RoommateVpnService.disconnect() else connect() }
                Spacer(Modifier.height(20.dp))
                Text(now.phase.words, style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.SemiBold)
                Spacer(Modifier.height(8.dp))
                Text(
                    when (now.phase) {
                        Phase.CONNECTED -> when (c?.routing) {
                            Routing.LISTED -> "Your chosen services go through Roommate."
                            Routing.APPS -> "Your chosen apps go through Roommate."
                            Routing.FULL -> "All your traffic goes through Roommate."
                            null -> if (now.missing == 0) "Each site goes to the first of your ${all.using.size} servers that has it."
                            else "${now.missing} of your ${all.using.size} servers cannot be reached now. See Settings > Servers."
                        }
                        Phase.DISCONNECTED -> "Ready for ${all.using.singleOrNull()?.name ?: "${all.using.size} servers"}"
                        else -> ""
                    },
                    Modifier.heightIn(min = 48.dp), MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center,
                )
            }
        }
        Column(Modifier.widthIn(max = 460.dp).padding(bottom = 16.dp), Arrangement.spacedBy(10.dp)) {
            val problem = now.problem
            val ended = now.ended
            if (problem != null) {
                Banner(problem) {
                    c?.otherWay?.let { other ->
                        OutlinedButton({ model.change(all.using.first().id) { it.config.copy(way = other) } }) { Text("Use ${other.label}") }
                    }
                    OutlinedButton({ open(Page.DIAGNOSTICS_ONLY) }) { Text("Details") }
                }
            } else if (ended != null) {
                Banner(ended.text) {
                    if (ended.login) OutlinedButton({ open(Page.SERVERS_ONLY) }) { Text("Replace profile") }
                    else OutlinedButton({ open(Page.DIAGNOSTICS_ONLY) }) { Text("Details") }
                    TextButton(RoommateVpnService::dismissEnded) { Text("Dismiss") }
                }
            } else if (now.phase == Phase.CONNECTED && (c == null || c.routing == Routing.LISTED) && privateDns != null) {
                Banner(privateDnsProblem(privateDns)) {}
            }
            model.error?.let { text -> Banner(text) { TextButton({ model.error = null }) { Text("Dismiss") } } }
        }
    }
}

fun privateDnsProblem(server: String?) =
    "Android's Private DNS is set to $server, so Roommate does not see which services you open. " +
        "Set Private DNS to Automatic in Android's network settings."

@Composable
fun Banner(text: String, actions: @Composable () -> Unit) {
    Surface(Modifier.fillMaxWidth(), RoundedCornerShape(16.dp), MaterialTheme.colorScheme.surfaceContainer) {
        Column(Modifier.padding(16.dp), Arrangement.spacedBy(8.dp)) {
            ProblemText(text)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { actions() }
        }
    }
}

@Composable
private fun Logo(connected: Boolean, size: Int) {
    Icon(
        painterResource(if (connected) R.drawable.logo_connected else R.drawable.logo_disconnected), null,
        Modifier.size(size.dp), Brand,
    )
}

@Composable
private fun ConnectSwitch(phase: Phase, onClick: () -> Unit) {
    val track by animateColorAsState(
        when (phase) {
            Phase.CONNECTED -> Brand
            Phase.DISCONNECTED -> MaterialTheme.colorScheme.outline.copy(alpha = 0.5f)
            else -> Busy
        },
        label = "track",
    )
    val x by animateDpAsState(if (phase.on) 66.dp else 6.dp, label = "knob")
    Box(
        Modifier.size(140.dp, 80.dp).clip(CircleShape).background(track)
            .clickable(enabled = phase != Phase.DISCONNECTING, role = Role.Switch, onClick = onClick)
            .semantics {
                contentDescription = if (phase.on) "Disconnect" else "Connect"
                stateDescription = phase.words
            },
        Alignment.CenterStart,
    ) {
        Box(
            Modifier.offset(x).size(68.dp).shadow(3.dp, CircleShape).background(Color.White, CircleShape), Alignment.Center,
        ) {
            if (phase != Phase.CONNECTED && phase != Phase.DISCONNECTED) {
                CircularProgressIndicator(Modifier.size(28.dp), Busy, strokeWidth = 3.dp)
            }
        }
    }
}

/** Brings in the profile that the server's owner sent. */
@Composable
fun ImportForm(model: Model, title: String, done: () -> Unit = {}) {
    val context = LocalContext.current
    val file = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        val text = read(context, uri)
        if (text == null) model.error = "The file could not be read." else model.import(text, done)
    }
    Column(horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(16.dp)) {
        Logo(false, 72)
        Text(title, style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.SemiBold)
        Text(
            if (model.linkFromOutside) "Add this link only if it comes from someone you trust: your traffic will go through their server."
            else "Paste the import link you were sent, or open the profile file.",
            color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center,
        )
        val add = { if (model.link.isNotBlank()) model.import(model.link, done) }
        OutlinedTextField(
            model.link,
            {
                model.link = it
                model.linkFromOutside = false
            },
            Modifier.fillMaxWidth(), singleLine = true, placeholder = { Text("roommate://import/…") },
            readOnly = model.linkFromOutside,
            keyboardOptions = KeyboardOptions(autoCorrectEnabled = false, keyboardType = KeyboardType.Uri, imeAction = ImeAction.Done),
            keyboardActions = KeyboardActions(onDone = { add() }),
        )
        Row(Modifier.fillMaxWidth(), Arrangement.SpaceBetween) {
            OutlinedButton({ file.launch(arrayOf("*/*")) }) { Text("Open file…") }
            Button(add, enabled = model.link.isNotBlank()) { Text("Add") }
        }
    }
}

/** A profile is a small text. */
private fun read(context: Context, uri: Uri): String? = runCatching {
    context.contentResolver.openInputStream(uri)?.use { stream ->
        val bytes = ByteArray(256 * 1024)
        var n = 0
        while (n < bytes.size) {
            val more = stream.read(bytes, n, bytes.size - n)
            if (more < 0) break
            n += more
        }
        if (n == bytes.size) null else String(bytes, 0, n)
    }
}.getOrNull()
