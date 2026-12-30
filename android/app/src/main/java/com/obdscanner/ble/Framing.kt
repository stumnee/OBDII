package com.obdscanner.ble

import java.io.ByteArrayOutputStream

/**
 * Joins the scanner's notification chunks back into one reply.
 *
 * Each chunk is one flag byte (1 = more chunks follow, 0 = last chunk) and
 * then part of the reply JSON. See src/ble_link.h in the firmware.
 */
class Reassembler {
    private val buf = ByteArrayOutputStream()

    /** Adds one chunk; returns the whole reply when [chunk] was the last one, else null. */
    @Synchronized
    fun add(chunk: ByteArray): String? {
        if (chunk.isEmpty()) return null
        buf.write(chunk, 1, chunk.size - 1)
        if (chunk[0].toInt() != 0) return null
        val text = buf.toString(Charsets.UTF_8.name())
        buf.reset()
        return text
    }

    @Synchronized
    fun reset() = buf.reset()
}
