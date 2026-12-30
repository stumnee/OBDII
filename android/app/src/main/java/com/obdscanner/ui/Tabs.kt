package com.obdscanner.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.obdscanner.data.CodeSection
import com.obdscanner.data.DtcInfo
import com.obdscanner.data.LiveValue
import com.obdscanner.data.Pid
import com.obdscanner.data.Panel
import com.obdscanner.data.Units

private val listPadding = PaddingValues(16.dp)

/** Keeps live polling on while a tab that shows live data is on screen. */
@Composable
private fun LivePolling(vm: ScannerViewModel) {
    DisposableEffect(Unit) {
        vm.setLive(true)
        onDispose { vm.setLive(false) }
    }
}

// ---- Dashboard -------------------------------------------------------------------

private val dashboardPids =
    listOf(Pid.SPEED, Pid.RPM, Pid.COOLANT, Pid.VOLTAGE, Pid.FUEL, Pid.HYBRID_BATTERY, Pid.LOAD, Pid.THROTTLE)

@Composable
fun DashboardTab(vm: ScannerViewModel, ui: UiState, openCodes: () -> Unit) {
    LivePolling(vm)
    // Tiles: whatever the firmware marks as headline readings; older firmware marks none.
    val marked = ui.live.filter { it.dash }
    val byPid = ui.live.associateBy { it.pid }
    LazyVerticalGrid(
        columns = GridCells.Fixed(2),
        contentPadding = listPadding,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        item(span = { GridItemSpan(2) }) {
            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("VIN", style = MaterialTheme.typography.labelMedium)
                    Text(
                        ui.vin ?: "not read",
                        style = MaterialTheme.typography.titleLarge,
                        fontFamily = FontFamily.Monospace,
                    )
                    TextButton(onClick = vm::readVin, contentPadding = PaddingValues(0.dp)) { Text("Read again") }
                }
            }
        }
        val shown = marked.ifEmpty { dashboardPids.mapNotNull { byPid[it] } }
        if (shown.isEmpty()) {
            item(span = { GridItemSpan(2) }) {
                Text(ui.liveError ?: "Waiting for live data…", color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        items(shown, key = { it.pid }) { v -> Tile(v, ui.imperial) }
        item(span = { GridItemSpan(2) }) { CodesSummary(ui.codes, vm::readCodes, openCodes) }
        ui.panels?.let { panels ->
            items(panels.size, span = { GridItemSpan(2) }) { i -> PanelCard(panels[i], ui.imperial) }
        }
        item(span = { GridItemSpan(2) }) {
            TextButton(onClick = vm::readPanels, enabled = ui.busy == null) {
                Text(if (ui.panels == null) "Read vehicle data" else "Refresh vehicle data")
            }
        }
    }
}

@Composable
private fun Tile(v: LiveValue, imperial: Boolean) {
    val s = Units.show(v, imperial)
    Card {
        Column(Modifier.fillMaxWidth().padding(16.dp)) {
            Text(v.name, style = MaterialTheme.typography.labelMedium, maxLines = 1)
            Row(verticalAlignment = Alignment.Bottom) {
                Text(s.text, style = MaterialTheme.typography.displaySmall, fontWeight = FontWeight.SemiBold)
                Text(" ${s.unit}", Modifier.padding(bottom = 6.dp), style = MaterialTheme.typography.bodyMedium)
            }
        }
    }
}

/** Draws a panel the firmware described: title, rows of name / value / unit, a note. */
@Composable
private fun PanelCard(p: Panel, imperial: Boolean) {
    val warn = p.items.any { it.warn }
    Card(
        Modifier.fillMaxWidth(),
        colors = if (warn) CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer)
        else CardDefaults.cardColors(),
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text(p.title, style = MaterialTheme.typography.titleMedium)
            p.error?.let { Text("Couldn't read: $it", color = MaterialTheme.colorScheme.onSurfaceVariant) }
            p.items.forEach { i ->
                val s = Units.show(i, imperial)
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(i.name, Modifier.weight(1f))
                    Text(
                        s.text + if (s.unit.isNotEmpty()) " ${s.unit}" else "",
                        fontWeight = if (i.warn) FontWeight.Bold else FontWeight.SemiBold,
                        color = if (i.warn) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurface,
                    )
                }
            }
            if (p.note.isNotBlank()) {
                Text(p.note, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
    }
}

@Composable
private fun CodesSummary(codes: List<CodeSection>?, read: () -> Unit, open: () -> Unit) {
    val n = codes?.sumOf { it.codes.size }
    val bad = n != null && n > 0
    Card(
        colors = if (bad) CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer)
        else CardDefaults.cardColors(),
    ) {
        Row(Modifier.fillMaxWidth().padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("Trouble codes", style = MaterialTheme.typography.labelMedium)
                Text(
                    when (n) {
                        null -> "Not read yet"
                        0 -> "No codes"
                        1 -> "1 code"
                        else -> "$n codes"
                    },
                    style = MaterialTheme.typography.titleLarge,
                )
            }
            if (codes == null) Button(onClick = read) { Text("Read") } else OutlinedButton(onClick = open) { Text("Details") }
        }
    }
}

// ---- Live data ---------------------------------------------------------------------

@Composable
fun LiveTab(vm: ScannerViewModel, ui: UiState) {
    LivePolling(vm)
    LazyColumn(contentPadding = listPadding, verticalArrangement = Arrangement.spacedBy(4.dp)) {
        item {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Imperial units", Modifier.weight(1f))
                Switch(checked = ui.imperial, onCheckedChange = vm::setImperial)
            }
            ui.liveError?.let { Text(it, color = MaterialTheme.colorScheme.error) }
            HorizontalDivider(Modifier.padding(vertical = 8.dp))
        }
        items(ui.live, key = { it.pid }) { v ->
            val s = Units.show(v, ui.imperial)
            Row(Modifier.fillMaxWidth().padding(vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(v.name, Modifier.weight(1f))
                Text(s.text, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
                Text(" ${s.unit}", style = MaterialTheme.typography.bodyMedium)
            }
            HorizontalDivider()
        }
        item {
            Text(
                "Read from the engine ECU (OBD2 mode 01), refreshed continuously while this screen is open. " +
                    "Only values the car supports are listed.",
                Modifier.padding(top = 12.dp),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

// ---- Trouble codes -----------------------------------------------------------------

@Composable
fun CodesTab(vm: ScannerViewModel, ui: UiState) {
    var confirmClear by remember { mutableStateOf(false) }
    val busy = ui.busy != null

    LazyColumn(contentPadding = listPadding, verticalArrangement = Arrangement.spacedBy(12.dp)) {
        item {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(onClick = vm::readCodes, enabled = !busy) { Text(if (ui.codes == null) "Read codes" else "Read again") }
                OutlinedButton(
                    onClick = { confirmClear = true },
                    enabled = !busy && ui.codes != null,
                    colors = ButtonDefaults.outlinedButtonColors(contentColor = MaterialTheme.colorScheme.error),
                ) { Text("Clear codes") }
            }
            if (ui.codes == null) {
                Text(
                    "Reads stored, pending and permanent OBD2 codes plus each module's own codes " +
                        "(engine, hybrid, ABS, airbag, body). Run a module scan first to include body modules.",
                    Modifier.padding(top = 12.dp),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
        ui.clearResults?.let { results ->
            item {
                Card {
                    Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        Text("Clear results", style = MaterialTheme.typography.titleMedium)
                        results.forEach { r ->
                            Text(
                                "${if (r.ok) "✓" else "✗"} ${r.name}: ${r.msg}",
                                color = if (r.ok) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.error,
                            )
                        }
                    }
                }
            }
        }
        items(ui.codes.orEmpty()) { s -> SectionCard(s) }
    }

    if (confirmClear) {
        AlertDialog(
            onDismissRequest = { confirmClear = false },
            title = { Text("Clear all trouble codes?") },
            text = {
                Text(
                    "Engine OFF, ignition ON. This also resets the readiness monitors, so the car " +
                        "won't pass an emissions test until it has been driven for a while. " +
                        "Codes for a fault that is still there come back.",
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    confirmClear = false
                    vm.clearCodes()
                }) { Text("Clear", color = MaterialTheme.colorScheme.error) }
            },
            dismissButton = { TextButton(onClick = { confirmClear = false }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun SectionCard(s: CodeSection) {
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(s.title, style = MaterialTheme.typography.titleMedium)
            Text(s.sub, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            when {
                s.error != null -> Text("Couldn't read: ${s.error}", color = MaterialTheme.colorScheme.error)
                s.codes.isEmpty() -> Text("No codes", color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            s.codes.forEach { c ->
                HorizontalDivider()
                Row(verticalAlignment = Alignment.Top) {
                    Text(
                        c.code,
                        Modifier.padding(end = 12.dp),
                        style = MaterialTheme.typography.titleMedium,
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.Bold,
                        color = MaterialTheme.colorScheme.error,
                    )
                    Column(Modifier.weight(1f)) {
                        val desc = DtcInfo.describe(c.code)
                        Text(
                            desc ?: if (DtcInfo.isManufacturerSpecific(c.code)) {
                                "${DtcInfo.system(c.code)}, manufacturer-specific code"
                            } else {
                                "${DtcInfo.system(c.code)} code"
                            },
                        )
                        if (c.note.isNotBlank()) {
                            Text(c.note, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
            }
        }
    }
}

// ---- Modules -------------------------------------------------------------------------

@Composable
fun ModulesTab(vm: ScannerViewModel, ui: UiState) {
    val busy = ui.busy != null
    LazyColumn(contentPadding = listPadding, verticalArrangement = Arrangement.spacedBy(12.dp)) {
        item {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(onClick = { vm.scanModules(false) }, enabled = !busy) { Text("Scan") }
                OutlinedButton(onClick = { vm.scanModules(true) }, enabled = !busy) { Text("Scan body (~20 s)") }
            }
        }
        ui.modules?.let { m ->
            item {
                Card(Modifier.fillMaxWidth()) {
                    Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text("${m.modules.size} module(s) answered", style = MaterialTheme.typography.titleMedium)
                        m.modules.forEach { e ->
                            Row {
                                Text(e.addr, Modifier.padding(end = 12.dp), fontFamily = FontFamily.Monospace)
                                Text(e.name)
                            }
                        }
                        if (m.obdResponders.isNotEmpty()) {
                            HorizontalDivider()
                            Text("OBD2 responders: ${m.obdResponders.joinToString()}", style = MaterialTheme.typography.bodySmall)
                        }
                    }
                }
            }
        }
        item {
            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("CAN bus", style = MaterialTheme.typography.titleMedium)
                    Text(ui.canStatus ?: "not read", fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall)
                    TextButton(onClick = vm::readStatus, enabled = !busy, contentPadding = PaddingValues(0.dp)) { Text("Refresh") }
                }
            }
        }
    }
}
