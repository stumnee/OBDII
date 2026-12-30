package com.obdscanner.ui

import android.Manifest
import android.bluetooth.BluetoothAdapter
import android.content.Intent
import android.content.pm.PackageManager
import android.location.LocationManager
import android.provider.Settings
import android.os.Build
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import com.obdscanner.ble.LinkState

private val neededPermissions: Array<String> =
    if (Build.VERSION.SDK_INT >= 31) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    }

@Composable
fun ConnectScreen(vm: ScannerViewModel, link: LinkState, ui: UiState) {
    val ctx = LocalContext.current
    val hasPermissions = {
        neededPermissions.all { ContextCompat.checkSelfPermission(ctx, it) == PackageManager.PERMISSION_GRANTED }
    }
    val enableBt = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        if (vm.link.bluetoothOn) vm.startSearch()
    }
    val askPermissions = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        if (hasPermissions()) {
            if (vm.link.bluetoothOn) vm.startSearch() else enableBt.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
        }
    }
    // Android 11 and older only return Bluetooth scan results while Location is on.
    val locationOff = {
        Build.VERSION.SDK_INT < 31 &&
            ctx.getSystemService(LocationManager::class.java)?.let {
                !it.isProviderEnabled(LocationManager.GPS_PROVIDER) &&
                    !it.isProviderEnabled(LocationManager.NETWORK_PROVIDER)
            } == true
    }
    var needLocation by remember { mutableStateOf(false) }
    val search = {
        needLocation = locationOff()
        when {
            needLocation -> {}
            !hasPermissions() -> askPermissions.launch(neededPermissions)
            !vm.link.bluetoothOn -> enableBt.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
            else -> vm.startSearch()
        }
    }

    Column(
        Modifier.fillMaxSize().systemBarsPadding().padding(20.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Text("OBD Scanner", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Bold)
        Text(
            "Plug the scanner into the car's OBD2 port and turn the ignition on. " +
                "Then find it here over Bluetooth.",
            style = MaterialTheme.typography.bodyMedium,
        )

        if (needLocation) {
            Card(colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer)) {
                Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("Turn on Location", style = MaterialTheme.typography.titleMedium)
                    Text(
                        "On this Android version, Bluetooth scans only find devices while Location is on. " +
                            "The app doesn't use your location.",
                    )
                    OutlinedButton(onClick = { ctx.startActivity(Intent(Settings.ACTION_LOCATION_SOURCE_SETTINGS)) }) {
                        Text("Open Location settings")
                    }
                }
            }
        }

        when (link) {
            LinkState.Connecting -> Progress("Connecting…")
            LinkState.Pairing -> Card(colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer)) {
                Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("Pairing", style = MaterialTheme.typography.titleMedium)
                    Text(
                        "Android will ask for a PIN. Enter the scanner's pairing PIN " +
                            "(BLE_PASSKEY in the firmware's config.h; 482913 unless you changed it). " +
                            "You only do this once.",
                    )
                    Progress("Waiting for pairing…")
                }
            }
            is LinkState.Failed -> Card(colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.errorContainer)) {
                Text(link.reason, Modifier.padding(16.dp))
            }
            else -> {}
        }

        Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
            Button(onClick = search, enabled = !ui.searching && link !is LinkState.Connecting && link !is LinkState.Pairing) {
                Text(if (ui.searching) "Searching…" else "Find scanner")
            }
            if (link is LinkState.Connecting || link is LinkState.Pairing) {
                OutlinedButton(onClick = vm::disconnect) { Text("Cancel") }
            }
            if (ui.searching) CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 3.dp)
        }

        if (!ui.searching && ui.found.isEmpty() && link == LinkState.Disconnected) {
            Text(
                "Nothing found yet. The scanner advertises as \"OBD-Scanner\" while it has power.",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }

        LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            items(ui.found, key = { it.device.address }) { f ->
                Card(
                    Modifier.fillMaxWidth().clickable(enabled = link !is LinkState.Connecting) { vm.connect(f) },
                ) {
                    Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text(f.name, style = MaterialTheme.typography.titleMedium)
                            Text(f.device.address, style = MaterialTheme.typography.bodySmall)
                        }
                        Text("${f.rssi} dBm", style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
        }
        Spacer(Modifier.height(8.dp))
    }
}

@Composable
fun Progress(text: String) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
        Text(text)
    }
}
