package com.obdscanner.data

import org.json.JSONObject

data class Module(val name: String, val addr: String)

data class ModuleScan(val modules: List<Module>, val obdResponders: List<String>)

data class TroubleCode(val code: String, val note: String)

/** One block of codes: one module and, for generic OBD2, one mode (stored, pending, permanent). */
data class CodeSection(val title: String, val sub: String, val error: String?, val codes: List<TroubleCode>)

/** [dash]: the firmware marks it as a headline reading for the dashboard. */
data class LiveValue(
    val pid: Int,
    val name: String,
    val unit: String,
    val display: String,
    val value: Double,
    val dash: Boolean = false,
)

data class ClearResult(val name: String, val ok: Boolean, val msg: String)

/** One row of a [Panel]. [v] and [unit] let the app convert units it knows. */
data class PanelItem(val name: String, val value: String, val unit: String, val v: Double, val warn: Boolean)

/**
 * A block of readings the firmware describes (tire pressures, readiness, ...).
 * The app draws whatever panels the scanner sends, so new ones need no app update.
 */
data class Panel(val id: String, val title: String, val note: String, val error: String?, val items: List<PanelItem>)

/** Dashboard tiles when the firmware doesn't mark any (older firmware). */
object Pid {
    const val LOAD = 0x04
    const val COOLANT = 0x05
    const val RPM = 0x0C
    const val SPEED = 0x0D
    const val THROTTLE = 0x11
    const val FUEL = 0x2F
    const val VOLTAGE = 0x42
    const val HYBRID_BATTERY = 0x5B
}

class ScannerException(message: String) : Exception(message)

/** Parses the scanner's reply JSON. The same bodies the web API at /api/... returns. */
object Replies {

    /**
     * Unwraps a Bluetooth reply `{"id":7,"data":{...}}`.
     * Returns null when it answers another request (a late reply to one that timed out).
     */
    fun unwrap(json: String, expectedId: Int): JSONObject? {
        val o = JSONObject(json)
        if (o.optInt("id", -1) != expectedId) return null
        return o.getJSONObject("data")
    }

    fun replyId(json: String): Int = JSONObject(json).optInt("id", -1)

    /** Throws when the scanner reported a failure. */
    fun checkError(data: JSONObject): JSONObject {
        if (data.has("error")) throw ScannerException(data.getString("error"))
        return data
    }

    fun vin(data: JSONObject): String = checkError(data).getString("vin")

    fun status(data: JSONObject): String = checkError(data).getString("can")

    fun scan(data: JSONObject): ModuleScan {
        checkError(data)
        val ecus = data.getJSONArray("ecus")
        val obd = data.getJSONArray("obd")
        return ModuleScan(
            modules = List(ecus.length()) {
                val e = ecus.getJSONObject(it)
                Module(e.getString("name"), e.getString("addr"))
            },
            obdResponders = List(obd.length()) { obd.getString(it) },
        )
    }

    fun codes(data: JSONObject): List<CodeSection> {
        checkError(data)
        val sections = data.getJSONArray("sections")
        return List(sections.length()) { i ->
            val s = sections.getJSONObject(i)
            val codes = s.getJSONArray("codes")
            CodeSection(
                title = s.getString("title"),
                sub = s.optString("sub"),
                error = if (s.isNull("err")) null else s.getString("err"),
                codes = List(codes.length()) {
                    val c = codes.getJSONObject(it)
                    TroubleCode(c.getString("c"), c.optString("n"))
                },
            )
        }
    }

    fun live(data: JSONObject): List<LiveValue> {
        checkError(data)
        val values = data.getJSONArray("values")
        return List(values.length()) {
            val v = values.getJSONObject(it)
            val display = v.getString("value")
            LiveValue(
                pid = v.optInt("pid", -1),
                name = v.getString("name"),
                unit = v.getString("unit"),
                display = display,
                value = if (v.has("v")) v.getDouble("v") else display.toDoubleOrNull() ?: Double.NaN,
                dash = v.optBoolean("dash", false),
            )
        }
    }

    fun panels(data: JSONObject): List<Panel> {
        checkError(data)
        val panels = data.getJSONArray("panels")
        return List(panels.length()) { i ->
            val p = panels.getJSONObject(i)
            val items = p.optJSONArray("items")
            Panel(
                id = p.optString("id"),
                title = p.optString("title"),
                note = p.optString("note"),
                error = if (p.isNull("error")) null else p.optString("error"),
                items = List(items?.length() ?: 0) {
                    val o = items!!.getJSONObject(it)
                    PanelItem(
                        name = o.optString("name"),
                        value = o.optString("value"),
                        unit = o.optString("unit"),
                        v = if (o.has("v")) o.getDouble("v") else Double.NaN,
                        warn = o.optBoolean("warn", false),
                    )
                },
            )
        }
    }

    fun clear(data: JSONObject): List<ClearResult> {
        checkError(data)
        val results = data.getJSONArray("results")
        return List(results.length()) {
            val r = results.getJSONObject(it)
            ClearResult(r.getString("name"), r.getBoolean("ok"), r.optString("msg"))
        }
    }
}
