package com.obdscanner.ui

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.obdscanner.ble.FoundScanner
import com.obdscanner.ble.LinkState
import com.obdscanner.ble.ScannerLink
import com.obdscanner.data.ClearResult
import com.obdscanner.data.CodeSection
import com.obdscanner.data.LiveValue
import com.obdscanner.data.ModuleScan
import com.obdscanner.data.Panel
import com.obdscanner.data.Replies
import com.obdscanner.data.ScannerException
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull

data class UiState(
    val found: List<FoundScanner> = emptyList(),
    val searching: Boolean = false,
    val vin: String? = null,
    val modules: ModuleScan? = null,
    val codes: List<CodeSection>? = null,
    val clearResults: List<ClearResult>? = null,
    val live: List<LiveValue> = emptyList(),
    val liveOn: Boolean = false,
    val liveError: String? = null,
    val canStatus: String? = null,
    /** Readings the firmware describes itself (tires, readiness, ...). */
    val panels: List<Panel>? = null,
    /** What the scanner is busy with, shown as a progress line. */
    val busy: String? = null,
    val imperial: Boolean = false,
    val message: String? = null,
)

class ScannerViewModel(app: Application) : AndroidViewModel(app) {

    val link = ScannerLink(app)
    val linkState: StateFlow<LinkState> = link.state

    // Imperial units by default where people use them.
    private val _ui = MutableStateFlow(UiState(imperial = java.util.Locale.getDefault().country in setOf("US", "LR", "MM")))
    val ui: StateFlow<UiState> = _ui.asStateFlow()

    private var searchJob: Job? = null
    private var liveJob: Job? = null

    init {
        viewModelScope.launch {
            link.state.collect { s ->
                when (s) {
                    LinkState.Ready -> {
                        onConnected()
                        if (liveUsers > 0) startLive()
                    }
                    is LinkState.Failed, LinkState.Disconnected -> stopLive()
                    else -> {}
                }
            }
        }
    }

    // ---- Finding and connecting ----------------------------------------------

    fun startSearch() {
        searchJob?.cancel()
        _ui.update { it.copy(found = emptyList(), searching = true) }
        searchJob = viewModelScope.launch {
            try {
                withTimeoutOrNull(15_000) {
                    link.scan().collect { f ->
                        _ui.update { st ->
                            val others = st.found.filter { it.device.address != f.device.address }
                            st.copy(found = (others + f).sortedByDescending { it.rssi })
                        }
                    }
                }
            } catch (e: ScannerException) {
                say(e.message)
            } finally {
                _ui.update { it.copy(searching = false) }
            }
        }
    }

    fun connect(f: FoundScanner) {
        searchJob?.cancel()
        link.connect(f.device)
    }

    fun disconnect() {
        stopLive()
        link.disconnect()
        _ui.update { UiState(imperial = it.imperial) }
    }

    private fun onConnected() {
        viewModelScope.launch {
            run("Reading VIN") { _ui.update { it.copy(vin = Replies.vin(link.request("vin"))) } }
            run("Reading CAN status") { _ui.update { it.copy(canStatus = Replies.status(link.request("status"))) } }
            run("Reading vehicle data") { readPanelsNow() }
        }
    }

    // ---- Commands ---------------------------------------------------------------

    fun readVin() = launchRun("Reading VIN") {
        _ui.update { it.copy(vin = Replies.vin(link.request("vin"))) }
    }

    fun readStatus() = launchRun("Reading CAN status") {
        _ui.update { it.copy(canStatus = Replies.status(link.request("status"))) }
    }

    fun readPanels() = launchRun("Reading vehicle data") { readPanelsNow() }

    private suspend fun readPanelsNow() {
        _ui.update { it.copy(panels = Replies.panels(link.request("panels", 20_000))) }
    }

    /** [body]: also probe the modules behind the body gateway, which takes about 20 s. */
    fun scanModules(body: Boolean) = launchRun(if (body) "Scanning body modules (about 20 s)" else "Scanning modules") {
        val r = link.request(if (body) "scanbody" else "scan", if (body) 60_000 else 20_000)
        _ui.update { it.copy(modules = Replies.scan(r)) }
    }

    fun readCodes() = launchRun("Reading trouble codes from every module") {
        val r = link.request("dtcs", 60_000)
        _ui.update { it.copy(codes = Replies.codes(r), clearResults = null) }
        readPanelsNow()
    }

    fun clearCodes() = launchRun("Clearing trouble codes") {
        val results = Replies.clear(link.request("clear", 60_000))
        _ui.update { it.copy(clearResults = results) }
        val r = link.request("dtcs", 60_000)  // show what's left
        _ui.update { it.copy(codes = Replies.codes(r)) }
        readPanelsNow()
    }

    fun setImperial(on: Boolean) = _ui.update { it.copy(imperial = on) }

    fun messageShown() = _ui.update { it.copy(message = null) }

    // ---- Live data --------------------------------------------------------------

    private var liveUsers = 0

    /** Screens that show live data call this while they're visible; polling runs while any is. */
    fun setLive(on: Boolean) {
        liveUsers = (liveUsers + if (on) 1 else -1).coerceAtLeast(0)
        if (liveUsers > 0) startLive() else stopLive()
    }

    private fun startLive() {
        if (liveJob?.isActive == true) return
        _ui.update { it.copy(liveOn = true, liveError = null) }
        liveJob = viewModelScope.launch {
            while (isActive) {
                try {
                    val values = Replies.live(link.request("live", 10_000))
                    _ui.update {
                        it.copy(
                            live = values,
                            liveError = if (values.isEmpty()) "No live data. Is the ignition on?" else null,
                        )
                    }
                    delay(250)
                } catch (e: ScannerException) {
                    _ui.update { it.copy(liveError = e.message) }
                    if (link.state.value != LinkState.Ready) break
                    delay(2_000)
                }
            }
            _ui.update { it.copy(liveOn = false) }
        }
    }

    private fun stopLive() {
        liveJob?.cancel()
        liveJob = null
        _ui.update { it.copy(liveOn = false) }
    }

    // ---- Helpers ----------------------------------------------------------------

    private fun launchRun(what: String, block: suspend () -> Unit) {
        viewModelScope.launch { run(what, block) }
    }

    private suspend fun run(what: String, block: suspend () -> Unit) {
        _ui.update { it.copy(busy = what) }
        try {
            block()
        } catch (e: ScannerException) {
            say(e.message)
        } catch (e: org.json.JSONException) {
            say("Unexpected reply from the scanner")
        } finally {
            _ui.update { if (it.busy == what) it.copy(busy = null) else it }
        }
    }

    private fun say(msg: String?) = _ui.update { it.copy(message = msg ?: "Something went wrong") }

    override fun onCleared() {
        link.disconnect()
    }
}
