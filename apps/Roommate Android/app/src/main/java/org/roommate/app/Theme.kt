package org.roommate.app

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp

/** The client colour, the same as in the logo files in docs/brand. */
val Brand = Color(0xFF219E78)
val Busy = Color(0xFFED9E33)

private val light = lightColorScheme(
    primary = Color(0xFF177A5B), onPrimary = Color.White,
    primaryContainer = Color(0xFFD3EFE5), onPrimaryContainer = Color(0xFF0B3D2E),
    secondaryContainer = Color(0xFFE2ECE8), onSecondaryContainer = Color(0xFF22332D),
    background = Color(0xFFF6F6F6), onBackground = Color(0xFF1A1C1B),
    surface = Color(0xFFF6F6F6), onSurface = Color(0xFF1A1C1B),
    surfaceContainer = Color.White, surfaceContainerHigh = Color.White, surfaceContainerHighest = Color(0xFFE4E7E5),
    surfaceVariant = Color(0xFFE4E7E5), onSurfaceVariant = Color(0xFF5B625F),
    outline = Color(0xFF8A928E), outlineVariant = Color(0xFFDDE1DF),
)
private val dark = darkColorScheme(
    primary = Color(0xFF5CCBA5), onPrimary = Color(0xFF00382A),
    primaryContainer = Color(0xFF14533F), onPrimaryContainer = Color(0xFFD3EFE5),
    secondaryContainer = Color(0xFF2E3B36), onSecondaryContainer = Color(0xFFDCE8E3),
    background = Color(0xFF141615), onBackground = Color(0xFFE4E6E5),
    surface = Color(0xFF141615), onSurface = Color(0xFFE4E6E5),
    surfaceContainer = Color(0xFF202322), surfaceContainerHigh = Color(0xFF292D2B), surfaceContainerHighest = Color(0xFF363B39),
    surfaceVariant = Color(0xFF363B39), onSurfaceVariant = Color(0xFFA9B1AD),
    outline = Color(0xFF7C8581), outlineVariant = Color(0xFF363B39),
)

@Composable
fun RoommateTheme(content: @Composable () -> Unit) {
    MaterialTheme(if (isSystemInDarkTheme()) dark else light) {
        Surface(color = MaterialTheme.colorScheme.background, content = content)
    }
}

/** Settings that belong together, with a word about them below. */
@Composable
fun Card(note: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxWidth()) {
        Surface(
            Modifier.fillMaxWidth(), RoundedCornerShape(16.dp), MaterialTheme.colorScheme.surfaceContainer,
        ) { Column(Modifier.padding(vertical = 6.dp), content = content) }
        if (note != null) Note(note, Modifier.padding(start = 16.dp, end = 16.dp, top = 6.dp))
    }
}

@Composable
fun Note(text: String, modifier: Modifier = Modifier) {
    Text(text, modifier, MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
}

@Composable
fun ChoiceRow(title: String, detail: String? = null, selected: Boolean, onClick: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().selectable(selected, role = Role.RadioButton, onClick = onClick)
            .padding(horizontal = 16.dp, vertical = 10.dp),
        Arrangement.spacedBy(14.dp), Alignment.CenterVertically,
    ) {
        RadioButton(selected, onClick = null)
        Words(title, detail)
    }
}

@Composable
fun SwitchRow(
    title: String, detail: String? = null, on: Boolean, enabled: Boolean = true, before: (@Composable () -> Unit)? = null,
    onChange: (Boolean) -> Unit,
) {
    Row(
        Modifier.fillMaxWidth().toggleable(value = on, enabled = enabled, role = Role.Switch, onValueChange = onChange).padding(horizontal = 16.dp, vertical = 8.dp),
        Arrangement.spacedBy(14.dp), Alignment.CenterVertically,
    ) {
        before?.invoke()
        Column(Modifier.weight(1f)) { Words(title, detail) }
        Switch(on, onCheckedChange = null, enabled = enabled)
    }
}

@Composable
private fun Words(title: String, detail: String?) = Column {
    Text(title, style = MaterialTheme.typography.bodyLarge)
    if (detail != null) Note(detail)
}

/** Something the server said no to, or that does not work. */
@Composable
fun ProblemText(text: String, modifier: Modifier = Modifier) {
    Row(modifier, Arrangement.spacedBy(10.dp)) {
        Icon(painterResource(R.drawable.warning), null, Modifier.size(20.dp), Busy)
        Text(text, style = MaterialTheme.typography.bodyMedium)
    }
}
