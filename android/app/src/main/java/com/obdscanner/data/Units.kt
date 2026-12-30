package com.obdscanner.data

import java.util.Locale
import kotlin.math.abs

/** A reading ready to show: number text and unit, in metric or imperial. */
data class Shown(val text: String, val unit: String)

object Units {
    fun show(v: LiveValue, imperial: Boolean): Shown = convert(v.value, v.unit, v.display, imperial)

    fun show(i: PanelItem, imperial: Boolean): Shown = convert(i.v, i.unit, i.value, imperial)

    /** [display] is the firmware's own text, used as is when there's nothing to convert. */
    fun convert(value: Double, unit: String, display: String, imperial: Boolean): Shown {
        if (!imperial || value.isNaN()) return Shown(display, unit)
        return when (unit) {
            "km/h" -> Shown(fmt(value * 0.621371), "mph")
            "°C" -> Shown(fmt(value * 9.0 / 5.0 + 32.0), "°F")
            "kPa" -> Shown(fmt(value * 0.145038), "psi")
            "bar" -> Shown(fmt(value * 14.5038), "psi")
            "g/s" -> Shown(fmt(value * 0.132277), "lb/min")
            "km" -> Shown(fmt(value * 0.621371), "mi")
            "L/h" -> Shown(fmt(value * 0.264172), "gal/h")
            "L" -> Shown(fmt(value * 0.264172), "gal")
            else -> Shown(display, unit)
        }
    }

    /** Same rounding as the firmware: one decimal below 100, none above. */
    fun fmt(x: Double): String =
        if (abs(x) >= 100) String.format(Locale.US, "%.0f", x) else String.format(Locale.US, "%.1f", x)
}
