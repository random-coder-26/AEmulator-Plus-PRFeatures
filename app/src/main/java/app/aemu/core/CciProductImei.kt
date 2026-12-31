/* AEmulator Plus addition, 2026-12-28. GPL-3.0; see LICENSE. */
package app.aemu.core

import java.io.File
import java.util.zip.ZipFile

/**
 * CCI Qualcomm 7x27 Froyo (Cci penguin, id 48fn65): system_server could not start, the zygote exited with 137.
 *
 *   SettingsProvider.onCreate -> ensureAndroidIdIsSet()
 *     imei = SystemProperties.get("sys.product.imei")              // "" here: nothing sets it
 *     if (imei != null && !imei.equals("000000000000000")) androidId = imei.substring(1, 16).concat("0")
 *     -> StringIndexOutOfBoundsException, "Unable to get provider ...SettingsProvider"
 *
 * The provider never loads, so StatusBarService, InputMethodManagerService and ConnectivityService fail on it, the last one with a
 * FATAL EXCEPTION IN SYSTEM PROCESS, and the zygote follows system_server down (exit code 137, "cause not established" in the log).
 * On a phone a vendor daemon fills the property from the modem's NV items. The value has to be at least 16 characters long (the
 * substring ends at 16), so a plain 15-digit IMEI would fail the same way; an IMEISV (IMEI's first 14 digits + "01", as GeckoModem
 * also builds it) is 16 digits and is what the property carries on devices of this kind.
 * No Android classes here, so it runs on a plain JVM.
 */
object CciProductImei {
    const val PROP = "sys.product.imei"

    /** The same IMEISV the fake modem reports. */
    fun value(imei: String): String {
        val digits = imei.filter { it in '0'..'9' }.padEnd(14, '0').take(14)
        return digits + "01"
    }

    /** Does the firmware's SettingsProvider read the property? (its dex, or the .odex next to the apk) */
    fun providerReads(root: File): Boolean {
        val needle = PROP.toByteArray(Charsets.US_ASCII)
        for (dir in listOf("system/app", "system/priv-app", "system/vendor/app")) {
            val d = File(root, dir)
            val apk = File(d, "SettingsProvider.apk").takeIf { it.isFile }
            val odex = File(d, "SettingsProvider.odex").takeIf { it.isFile }
            if (apk != null && runCatching { dexHas(apk, needle) }.getOrDefault(false)) return true
            if (odex != null && runCatching { contains(odex.readBytes(), needle) }.getOrDefault(false)) return true
        }
        return false
    }

    /**
     * The property to add, or null when nothing is needed: the provider does not read it, or a value (the firmware's own files,
     * the settings, run/props.extra) is already there and long enough for the substring.
     */
    fun defaults(root: File, current: Map<String, String>, imei: String): String? {
        if (current[PROP].orEmpty().length >= 16) return null
        if (!providerReads(root)) return null
        return value(imei)
    }

    private fun dexHas(apk: File, needle: ByteArray): Boolean = ZipFile(apk).use { z ->
        val e = z.getEntry("classes.dex") ?: return false
        contains(z.getInputStream(e).use { it.readBytes() }, needle)
    }

    internal fun contains(hay: ByteArray, needle: ByteArray): Boolean {
        if (needle.isEmpty() || hay.size < needle.size) return false
        outer@ for (i in 0..hay.size - needle.size) {
            for (j in needle.indices) if (hay[i + j] != needle[j]) continue@outer
            return true
        }
        return false
    }
}
