package com.obdscanner.data

/**
 * Plain-language hints for trouble codes. Only generic (SAE-defined) codes are
 * listed; manufacturer codes (P1xxx, B1xxx, ...) mean different things per make,
 * so for those only the system is named.
 */
object DtcInfo {

    fun system(code: String): String = when (code.firstOrNull()) {
        'P' -> "Powertrain"
        'C' -> "Chassis"
        'B' -> "Body"
        'U' -> "Network"
        else -> "Unknown"
    }

    /** True for codes whose meaning is set by the car maker, not the standard. */
    fun isManufacturerSpecific(code: String): Boolean {
        if (code.length < 2) return false
        return when (code[0]) {
            'P' -> code[1] == '1' || code[1] == '3' && code.getOrNull(2)?.let { it >= '4' } == true
            'B', 'C', 'U' -> code[1] == '1' || code[1] == '2'
            else -> false
        }
    }

    /** A short description, or null when this list doesn't know the code. */
    fun describe(code: String): String? {
        val base = code.substringBefore('-')  // "U0100-87" -> "U0100"
        known[base]?.let { return it }
        if (base.length == 5 && base.startsWith("P030")) {
            val cyl = base[4]
            if (cyl in '1'..'8') return "Cylinder $cyl misfire detected"
        }
        return null
    }

    private val known = mapOf(
        "P0010" to "Camshaft position actuator circuit (bank 1)",
        "P0011" to "Camshaft timing over-advanced (bank 1)",
        "P0012" to "Camshaft timing over-retarded (bank 1)",
        "P0016" to "Crankshaft / camshaft position correlation (bank 1)",
        "P0100" to "Mass air flow (MAF) circuit",
        "P0101" to "Mass air flow (MAF) range / performance",
        "P0102" to "Mass air flow (MAF) circuit low",
        "P0103" to "Mass air flow (MAF) circuit high",
        "P0110" to "Intake air temperature sensor circuit",
        "P0113" to "Intake air temperature sensor circuit high",
        "P0115" to "Engine coolant temperature sensor circuit",
        "P0117" to "Engine coolant temperature sensor circuit low",
        "P0118" to "Engine coolant temperature sensor circuit high",
        "P0120" to "Throttle position sensor circuit",
        "P0125" to "Coolant too cold for closed-loop fuel control",
        "P0128" to "Coolant below thermostat regulating temperature",
        "P0130" to "O2 sensor circuit (bank 1, sensor 1)",
        "P0133" to "O2 sensor slow response (bank 1, sensor 1)",
        "P0135" to "O2 sensor heater circuit (bank 1, sensor 1)",
        "P0136" to "O2 sensor circuit (bank 1, sensor 2)",
        "P0141" to "O2 sensor heater circuit (bank 1, sensor 2)",
        "P0171" to "System too lean (bank 1)",
        "P0172" to "System too rich (bank 1)",
        "P0174" to "System too lean (bank 2)",
        "P0175" to "System too rich (bank 2)",
        "P0300" to "Random / multiple cylinder misfire detected",
        "P0325" to "Knock sensor 1 circuit (bank 1)",
        "P0335" to "Crankshaft position sensor A circuit",
        "P0340" to "Camshaft position sensor A circuit (bank 1)",
        "P0400" to "Exhaust gas recirculation (EGR) flow",
        "P0401" to "Exhaust gas recirculation (EGR) flow insufficient",
        "P0420" to "Catalyst efficiency below threshold (bank 1)",
        "P0430" to "Catalyst efficiency below threshold (bank 2)",
        "P0440" to "Evaporative emission (EVAP) system",
        "P0441" to "EVAP system incorrect purge flow",
        "P0442" to "EVAP system small leak detected",
        "P0446" to "EVAP vent control circuit",
        "P0455" to "EVAP system large leak detected",
        "P0456" to "EVAP system very small leak detected",
        "P0500" to "Vehicle speed sensor A",
        "P0505" to "Idle air control system",
        "P0560" to "System voltage",
        "P0562" to "System voltage low",
        "P0563" to "System voltage high",
        "P0600" to "Serial communication link",
        "P0700" to "Transmission control system (more codes in the transmission module)",
        "P0715" to "Transmission input / turbine speed sensor A circuit",
        "P0741" to "Torque converter clutch circuit performance or stuck off",
        "U0001" to "High-speed CAN communication bus",
        "U0073" to "Control module communication bus A off",
        "U0100" to "Lost communication with engine control module (ECM / PCM)",
        "U0101" to "Lost communication with transmission control module (TCM)",
        "U0121" to "Lost communication with ABS control module",
        "U0140" to "Lost communication with body control module",
        "U0151" to "Lost communication with airbag (SRS) control module",
        "U0155" to "Lost communication with instrument cluster",
    )
}
