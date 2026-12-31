/* AEmulator Plus. GPL-3.0; see LICENSE. */
package app.aemu.core

import java.io.File
import java.util.zip.ZipFile

/**
 * MediaTek dual SIM ("Gemini") telephony of Android 2.3 (Fly IQ235, MT6575). It never sends RIL_REQUEST_RADIO_POWER: both
 * radios are switched by one vendor request to the first modem, asks each modem for its card's ICCID to tell whether a
 * SIM is inserted, and expects the second modem on /dev/socket/rild2. No Android classes here.
 */
object MtkGemini {
    /** int[] { mode }: bit 0 = SIM 1 on, bit 1 = SIM 2 on, 0 = both off (airplane mode) */
    const val REQUEST_DUAL_SIM_MODE_SWITCH = 2012
    const val REQUEST_QUERY_ICCID = 2029

    private const val MARKER = "DUAL_SIM_MODE_SWITCH"
    private val NAMES = listOf("framework", "com.mediatek.framework")

    fun speaks(api: Int, framework: File): Boolean = api in 9..10 && NAMES.any { name ->
        fun has(bytes: ByteArray) = MARKER in bytes.toString(Charsets.ISO_8859_1)
        runCatching { has(File(framework, "$name.odex").readBytes()) }.getOrDefault(false) || runCatching {
            ZipFile(File(framework, "$name.jar")).use { zip ->
                has(zip.getInputStream(zip.getEntry("classes.dex")).use { it.readBytes() })
            }
        }.getOrDefault(false)
    }
}
