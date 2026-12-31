package app.aemu.core

/**
 * Which hall sensor a foldable's device state code asks for. It picks it from getSensorList() by string type or name, both
 * constants of the firmware's own jar (Pixel Fold: system/framework/felix-services.jar). They are read from the jar's dex
 * string tables and handed to the sensors HAL (native/sensorshal, HALL_ID_FILE).
 */
object HallSensorId {
    data class Id(val stringType: String?, val name: String?)

    private val TYPE = Regex("[a-z0-9_]+([.][a-z0-9_]+)+")

    fun pick(strings: Sequence<String>): Id {
        var type: String? = null
        var name: String? = null
        for (s in strings) {
            if (!s.contains("hall", true)) continue
            if (type == null && TYPE.matches(s) && s.contains("sensor")) type = s
            if (name == null && ' ' !in s.trim()) continue
            if (name == null && s.endsWith("Sensor") && s.contains("Hall") && s.length < 64) name = s
        }
        return Id(type, name)
    }

    /** The strings of one dex file; nothing for a file that is not one. */
    fun dexStrings(d: ByteArray): Sequence<String> {
        if (d.size < 0x70 || d[0] != 'd'.code.toByte() || d[1] != 'e'.code.toByte() || d[2] != 'x'.code.toByte()) return emptySequence()
        fun u4(o: Int) = (0..3).fold(0) { v, i -> v or ((d[o + i].toInt() and 255) shl (8 * i)) }
        val count = u4(0x38)
        val ids = u4(0x3c)
        if (count < 0 || ids < 0 || ids + count.toLong() * 4 > d.size) return emptySequence()
        return (0 until count).asSequence().mapNotNull { i ->
            var p = u4(ids + i * 4)
            if (p < 0 || p >= d.size) return@mapNotNull null
            while (p < d.size && d[p].toInt() and 0x80 != 0) p++   // uleb128 length
            val start = ++p
            while (p < d.size && d[p] != 0.toByte()) p++
            if (start > p) null else String(d, start, p - start, Charsets.UTF_8)
        }
    }
}
