package com.obdscanner

import com.obdscanner.ble.Reassembler
import com.obdscanner.data.DtcInfo
import com.obdscanner.data.LiveValue
import com.obdscanner.data.Pid
import com.obdscanner.data.Replies
import com.obdscanner.data.ScannerException
import com.obdscanner.data.Units
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

class ProtocolTest {

    /** Splits a reply the way the firmware's ble::sendResponse does. */
    private fun chunks(json: String, size: Int): List<ByteArray> {
        val bytes = json.toByteArray()
        val out = mutableListOf<ByteArray>()
        var off = 0
        do {
            val n = minOf(size, bytes.size - off)
            val flag: Byte = if (off + n < bytes.size) 1 else 0
            out += byteArrayOf(flag) + bytes.copyOfRange(off, off + n)
            off += n
        } while (off < bytes.size)
        return out
    }

    @Test
    fun reassemblesChunkedReply() {
        val json = """{"id":3,"data":{"vin":"JTDKN3DU5A0123456"}}"""
        val r = Reassembler()
        val parts = chunks(json, 7)
        assertTrue(parts.size > 1)
        parts.dropLast(1).forEach { assertNull(r.add(it)) }
        assertEquals(json, r.add(parts.last()))
        // Ready for the next reply.
        assertEquals("{}", r.add(byteArrayOf(0) + "{}".toByteArray()))
    }

    @Test
    fun keepsMultiByteCharactersSplitAcrossChunks() {
        val json = """{"id":1,"data":{"values":[{"pid":5,"name":"Coolant temp","unit":"°C","value":"90.0","v":90.00}]}}"""
        val r = Reassembler()
        var out: String? = null
        for (c in chunks(json, 5)) out = r.add(c)
        assertEquals(json, out)
    }

    @Test
    fun ignoresRepliesToOtherRequests() {
        assertNull(Replies.unwrap("""{"id":4,"data":{}}""", 5))
    }

    @Test
    fun parsesVinAndErrors() {
        assertEquals("JTDKN3DU5A0123456", Replies.vin(Replies.unwrap("""{"id":1,"data":{"vin":"JTDKN3DU5A0123456"}}""", 1)!!))
        try {
            Replies.vin(Replies.unwrap("""{"id":2,"data":{"error":"no VIN response"}}""", 2)!!)
            fail("expected an error")
        } catch (e: ScannerException) {
            assertEquals("no VIN response", e.message)
        }
    }

    @Test
    fun parsesScan() {
        val data = Replies.unwrap(
            """{"id":1,"data":{"ecus":[{"name":"Engine (ECM)","addr":"7E0"},{"name":"Body module","addr":"750:40"}],"obd":["7E8","7EA"]}}""",
            1,
        )!!
        val s = Replies.scan(data)
        assertEquals(2, s.modules.size)
        assertEquals("750:40", s.modules[1].addr)
        assertEquals(listOf("7E8", "7EA"), s.obdResponders)
    }

    @Test
    fun parsesCodes() {
        val data = Replies.unwrap(
            """{"id":9,"data":{"sections":[
              {"title":"OBD2 stored codes","sub":"ECU 7E8, mode 03","err":null,"codes":[{"c":"P0301","n":""},{"c":"P0171","n":""}]},
              {"title":"Airbag (SRS) (enhanced)","sub":"780 · UDS 19 02","err":null,"codes":[{"c":"U0100-87","n":"pending"}]},
              {"title":"Hybrid control (enhanced)","sub":"7E2","err":"timeout","codes":[]}]}}""",
            9,
        )!!
        val c = Replies.codes(data)
        assertEquals(3, c.size)
        assertEquals("P0301", c[0].codes[0].code)
        assertNull(c[0].error)
        assertEquals("pending", c[1].codes[0].note)
        assertEquals("timeout", c[2].error)
    }

    @Test
    fun parsesLiveIncludingOlderFirmwareWithoutPid() {
        val data = Replies.unwrap(
            """{"id":2,"data":{"values":[
              {"pid":13,"name":"Vehicle speed","unit":"km/h","value":"88.0","v":88.00},
              {"name":"Engine RPM","unit":"rpm","value":"2150"}]}}""",
            2,
        )!!
        val v = Replies.live(data)
        assertEquals(Pid.SPEED, v[0].pid)
        assertEquals(88.0, v[0].value, 0.001)
        assertEquals(-1, v[1].pid)
        assertEquals(2150.0, v[1].value, 0.001)
    }

    @Test
    fun parsesClear() {
        val data = Replies.unwrap(
            """{"id":5,"data":{"results":[{"name":"OBD2 mode 04","ok":true,"msg":"2 ECU(s) cleared"},{"name":"Hybrid control 7E2","ok":false,"msg":"refused or no response"}]}}""",
            5,
        )!!
        val r = Replies.clear(data)
        assertTrue(r[0].ok)
        assertFalse(r[1].ok)
    }

    @Test
    fun parsesPanelsAndConvertsTheirUnits() {
        val panels = Replies.panels(Replies.unwrap(
            """{"id":1,"data":{"panels":[
              {"id":"tpms","title":"Tire pressure","note":"raw 61 30 AC","error":null,"items":[
                {"name":"Tire 1","value":"240","unit":"kPa","v":239.6},
                {"name":"Tire 3","value":"236","unit":"kPa","v":236.1,"warn":true}]},
              {"id":"readiness","title":"Emissions readiness","note":"","error":null,"items":[
                {"name":"Check-engine light","value":"ON","warn":true},{"name":"Catalyst","value":"ready"}]},
              {"id":"new","title":"Something added later","note":"","error":"no reply","items":[]}]}}""",
            1,
        )!!)
        assertEquals(3, panels.size)
        val tire = panels[0].items[0]
        assertEquals("34.8", Units.show(tire, imperial = true).text)
        assertEquals("psi", Units.show(tire, imperial = true).unit)
        assertEquals("240", Units.show(tire, imperial = false).text)
        assertTrue(panels[0].items[1].warn)
        val mil = panels[1].items[0]
        assertEquals("ON", Units.show(mil, imperial = true).text)  // no unit: shown as sent
        assertEquals("no reply", panels[2].error)
    }

    @Test
    fun readsDashboardFlag() {
        val v = Replies.live(Replies.unwrap(
            """{"id":3,"data":{"values":[{"pid":13,"name":"Vehicle speed","unit":"km/h","value":"30.0","v":30,"dash":true},
              {"pid":51,"name":"Barometric pressure","unit":"kPa","value":"101","v":101}]}}""",
            3,
        )!!)
        assertTrue(v[0].dash)
        assertFalse(v[1].dash)
    }

    @Test
    fun describesCodes() {
        assertEquals("Cylinder 1 misfire detected", DtcInfo.describe("P0301"))
        assertEquals("System too lean (bank 1)", DtcInfo.describe("P0171"))
        assertEquals("Lost communication with engine control module (ECM / PCM)", DtcInfo.describe("U0100-87"))
        assertNull(DtcInfo.describe("P1349"))
        assertTrue(DtcInfo.isManufacturerSpecific("P1349"))
        assertTrue(DtcInfo.isManufacturerSpecific("B1123"))
        assertFalse(DtcInfo.isManufacturerSpecific("P0301"))
        assertFalse(DtcInfo.isManufacturerSpecific("B0100"))
        assertEquals("Chassis", DtcInfo.system("C1241"))
    }

    @Test
    fun convertsUnits() {
        val speed = LiveValue(Pid.SPEED, "Vehicle speed", "km/h", "100", 100.0)
        assertEquals("62.1", Units.show(speed, imperial = true).text)
        assertEquals("mph", Units.show(speed, imperial = true).unit)
        assertEquals("100", Units.show(speed, imperial = false).text)
        val coolant = LiveValue(Pid.COOLANT, "Coolant temp", "°C", "90.0", 90.0)
        assertEquals("194", Units.show(coolant, imperial = true).text)
        val rpm = LiveValue(Pid.RPM, "Engine RPM", "rpm", "2150", 2150.0)
        assertEquals("2150", Units.show(rpm, imperial = true).text)
    }
}
