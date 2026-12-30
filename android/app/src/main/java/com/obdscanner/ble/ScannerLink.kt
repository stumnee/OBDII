package com.obdscanner.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.util.Log
import androidx.core.content.ContextCompat
import com.obdscanner.data.Replies
import com.obdscanner.data.ScannerException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.callbackFlow
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONObject
import java.util.UUID

/** A scanner found by a Bluetooth scan. */
data class FoundScanner(val device: BluetoothDevice, val name: String, val rssi: Int)

sealed interface LinkState {
    data object Disconnected : LinkState
    data object Connecting : LinkState
    /** Android is showing its pairing dialog; the user types the scanner's PIN. */
    data object Pairing : LinkState
    data object Ready : LinkState
    data class Failed(val reason: String) : LinkState
}

/**
 * Bluetooth LE link to the ESP32 scanner (firmware src/ble_link.cpp).
 *
 * The app writes "<id> <command>" to the request characteristic; the scanner
 * runs it and notifies {"id":<id>,"data":<reply>} on the response
 * characteristic, split into chunks (see [Reassembler]).
 * Callers must hold the Bluetooth permissions before using it.
 */
@SuppressLint("MissingPermission")
class ScannerLink(private val context: Context) {

    companion object {
        val SERVICE: UUID = UUID.fromString("7be0ac72-6412-4d96-b64e-cc724dec952d")
        val REQUEST: UUID = UUID.fromString("7be0ac73-6412-4d96-b64e-cc724dec952d")
        val RESPONSE: UUID = UUID.fromString("7be0ac74-6412-4d96-b64e-cc724dec952d")
        private val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
        private const val TAG = "ScannerLink"
    }

    private val adapter = context.getSystemService(BluetoothManager::class.java)?.adapter

    private val _state = MutableStateFlow<LinkState>(LinkState.Disconnected)
    val state: StateFlow<LinkState> = _state.asStateFlow()

    private var gatt: BluetoothGatt? = null
    private var device: BluetoothDevice? = null
    private var attempt = 0
    private val main = Handler(Looper.getMainLooper())
    private var requestChar: BluetoothGattCharacteristic? = null
    private var responseChar: BluetoothGattCharacteristic? = null
    private val reassembler = Reassembler()
    private val requestLock = Mutex()
    private var nextId = 1

    private val lock = Any()
    private var pendingId = -1
    private var pending: CompletableDeferred<JSONObject>? = null
    private var writeDone: CompletableDeferred<Int>? = null

    val bluetoothOn: Boolean get() = adapter?.isEnabled == true

    /** Scanners advertising the OBD service, until the collector stops. */
    fun scan(): Flow<FoundScanner> = callbackFlow {
        val scanner = adapter?.bluetoothLeScanner
        if (scanner == null) {
            close(ScannerException("Bluetooth is off"))
            return@callbackFlow
        }
        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val name = result.scanRecord?.deviceName ?: result.device.name ?: "OBD scanner"
                trySend(FoundScanner(result.device, name, result.rssi))
            }

            override fun onScanFailed(errorCode: Int) {
                close(ScannerException("Bluetooth scan failed (error $errorCode)"))
            }
        }
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(SERVICE)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(filters, settings, cb)
        awaitClose { runCatching { scanner.stopScan(cb) } }
    }

    fun connect(device: BluetoothDevice) {
        disconnect()
        this.device = device
        attempt = 1
        _state.value = LinkState.Connecting
        reassembler.reset()
        gatt = device.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE)
    }

    /**
     * Status 133 while connecting usually means the scanner missed the connect
     * handshake: its one radio is shared between Wi-Fi and Bluetooth. Another try
     * normally gets through.
     */
    private fun retryConnect(): Boolean {
        val d = device ?: return false
        if (attempt >= 4) return false
        attempt++
        Log.i(TAG, "Connect failed, attempt $attempt")
        main.postDelayed({
            if (_state.value == LinkState.Connecting && gatt == null) {
                gatt = d.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE)
            }
        }, 400L * attempt)
        return true
    }

    fun disconnect() {
        main.removeCallbacksAndMessages(null)
        device = null
        unregisterBondReceiver()
        gatt?.let {
            it.disconnect()
            it.close()
        }
        gatt = null
        requestChar = null
        responseChar = null
        failPending("Disconnected")
        _state.value = LinkState.Disconnected
    }

    /**
     * Sends one command and waits for its reply. Requests run one at a time.
     * Throws [ScannerException] on a failure the scanner reports, a timeout or
     * a lost link.
     */
    suspend fun request(command: String, timeoutMs: Long = 15_000): JSONObject = requestLock.withLock {
        val g = gatt
        val ch = requestChar
        if (_state.value != LinkState.Ready || g == null || ch == null) throw ScannerException("Not connected")

        val id = nextId++
        val reply = CompletableDeferred<JSONObject>()
        val written = CompletableDeferred<Int>()
        synchronized(lock) {
            pendingId = id
            pending = reply
            writeDone = written
        }
        try {
            val bytes = "$id $command".toByteArray()
            val started = if (Build.VERSION.SDK_INT >= 33) {
                g.writeCharacteristic(ch, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) ==
                    BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                ch.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                @Suppress("DEPRECATION")
                ch.value = bytes
                @Suppress("DEPRECATION")
                g.writeCharacteristic(ch)
            }
            if (!started) throw ScannerException("Bluetooth is busy, try again")
            val status = withTimeoutOrNull(5_000) { written.await() }
                ?: throw ScannerException("The scanner didn't confirm the request")
            if (status != BluetoothGatt.GATT_SUCCESS) {
                throw ScannerException("The scanner refused the request (status $status). Pair again?")
            }
            try {
                withTimeout(timeoutMs) { reply.await() }
            } catch (e: TimeoutCancellationException) {
                throw ScannerException("No answer to '$command' within ${timeoutMs / 1000} s")
            }
        } finally {
            synchronized(lock) {
                if (pendingId == id) {
                    pendingId = -1
                    pending = null
                }
                writeDone = null
            }
        }
    }

    private fun failPending(why: String) {
        synchronized(lock) {
            pending?.completeExceptionally(ScannerException(why))
            pending = null
            pendingId = -1
            writeDone?.complete(-1)
            writeDone = null
        }
    }

    private fun onReplyChunk(bytes: ByteArray) {
        val text = reassembler.add(bytes) ?: return
        try {
            val id = Replies.replyId(text)
            synchronized(lock) {
                if (id != pendingId) return  // a late reply to a request that timed out
                val data = Replies.unwrap(text, id) ?: return
                pending?.complete(data)
            }
        } catch (e: Exception) {
            Log.w(TAG, "Bad reply: $text", e)
            synchronized(lock) { pending?.completeExceptionally(ScannerException("Garbled reply from the scanner")) }
        }
    }

    // ---- Pairing ------------------------------------------------------------

    private var bondReceiver: BroadcastReceiver? = null

    private fun pairThenSubscribe(g: BluetoothGatt) {
        val device = g.device
        if (device.bondState == BluetoothDevice.BOND_BONDED) {
            subscribe(g)
            return
        }
        _state.value = LinkState.Pairing
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(c: Context, intent: Intent) {
                val d: BluetoothDevice? = if (Build.VERSION.SDK_INT >= 33) {
                    intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
                } else {
                    @Suppress("DEPRECATION")
                    intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
                }
                if (d?.address != device.address) return
                when (intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)) {
                    BluetoothDevice.BOND_BONDED -> {
                        unregisterBondReceiver()
                        subscribe(g)
                    }
                    BluetoothDevice.BOND_NONE -> {
                        unregisterBondReceiver()
                        fail("Pairing failed or was cancelled. Check the PIN and try again.")
                    }
                }
            }
        }
        bondReceiver = receiver
        // EXPORTED: the bond broadcast comes from the system Bluetooth service.
        // NOT_EXPORTED would make AndroidX demand an app-private permission from
        // the sender on Android 12 and older, and the broadcast would never arrive.
        // ACTION_BOND_STATE_CHANGED is protected, so only the system can send it.
        ContextCompat.registerReceiver(
            context, receiver, IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED),
            ContextCompat.RECEIVER_EXPORTED,
        )
        if (device.bondState != BluetoothDevice.BOND_BONDING && !device.createBond()) {
            unregisterBondReceiver()
            fail("Couldn't start pairing")
            return
        }
        watchBond(g)
    }

    /** Backup for the broadcast: some phones are slow or skip it. */
    private fun watchBond(g: BluetoothGatt) {
        main.postDelayed({
            if (g != gatt || _state.value != LinkState.Pairing) return@postDelayed
            if (g.device.bondState == BluetoothDevice.BOND_BONDED) {
                unregisterBondReceiver()
                subscribe(g)
            } else {
                watchBond(g)
            }
        }, 1_000)
    }

    private fun unregisterBondReceiver() {
        bondReceiver?.let { runCatching { context.unregisterReceiver(it) } }
        bondReceiver = null
    }

    private var subscribed = false

    private fun subscribe(g: BluetoothGatt) {
        if (subscribed) return
        subscribed = true
        val resp = responseChar ?: return fail("Scanner service incomplete")
        g.setCharacteristicNotification(resp, true)
        val cccd = resp.getDescriptor(CCCD) ?: return fail("Scanner can't send replies (no CCCD)")
        val value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        val started = if (Build.VERSION.SDK_INT >= 33) {
            g.writeDescriptor(cccd, value) == BluetoothStatusCodes.SUCCESS
        } else {
            @Suppress("DEPRECATION")
            cccd.value = value
            @Suppress("DEPRECATION")
            g.writeDescriptor(cccd)
        }
        if (!started) fail("Couldn't subscribe to the scanner's replies")
    }

    private fun fail(reason: String) {
        Log.w(TAG, reason)
        gatt?.let {
            it.disconnect()
            it.close()
        }
        gatt = null
        failPending(reason)
        _state.value = LinkState.Failed(reason)
    }

    // ---- GATT callbacks (binder thread) --------------------------------------

    private val callback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (g != gatt) return
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                g.requestMtu(247)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                unregisterBondReceiver()
                g.close()
                gatt = null
                if (_state.value == LinkState.Connecting && retryConnect()) return
                failPending("Connection lost")
                _state.value = if (_state.value == LinkState.Ready) {
                    LinkState.Failed("Connection lost")
                } else {
                    LinkState.Failed("Couldn't connect (status $status) after $attempt tries. Is the scanner powered and close by?")
                }
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            if (g == gatt) g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            if (g != gatt) return
            val svc = g.getService(SERVICE) ?: return fail("This device isn't an OBD scanner")
            subscribed = false
            requestChar = svc.getCharacteristic(REQUEST)
            responseChar = svc.getCharacteristic(RESPONSE)
            if (requestChar == null || responseChar == null) return fail("Scanner firmware too old")
            pairThenSubscribe(g)
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            if (g != gatt || d.uuid != CCCD) return
            if (status == BluetoothGatt.GATT_SUCCESS) _state.value = LinkState.Ready
            else fail("Couldn't subscribe to the scanner's replies (status $status)")
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
            synchronized(lock) { writeDone?.complete(status) }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (c.uuid == RESPONSE) onReplyChunk(value)
        }

        @Deprecated("Used before Android 13")
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION")
            if (Build.VERSION.SDK_INT < 33 && c.uuid == RESPONSE) onReplyChunk(c.value ?: return)
        }
    }
}
