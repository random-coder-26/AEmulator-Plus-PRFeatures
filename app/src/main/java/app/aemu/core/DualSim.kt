package app.aemu.core

import java.io.File

/** Whether a VM runs with two SIMs: the Dual SIM setting, or a firmware that declares itself a dual SIM one. */
object DualSim {
    private val MULTI_SIM_PROPS = listOf("persist.radio.multisim.config", "persist.multisim.config")
    private val SLOT_COUNT_PROPS = listOf("ro.multisim.simslotcount", "ro.telephony.sim.count")
    private val MULTI_SIM_VALUES = setOf("dsds", "dsda", "tsts")
    private val PROP_FILES = listOf("system/build.prop", "system/vendor/build.prop", "vendor/build.prop", "default.prop")

    // A 32-bit-only Treble tree gets a second modem only from the setting, whatever the firmware says about itself.
    fun wanted(settings: VmSettings, root: File): Boolean = settings.dualSim || (!isPure32Treble(root) && isDualSimFirmware(root))

    private fun isPure32Treble(root: File): Boolean =
        isPure32Tree(root) && listOf("vendor/etc/vintf/manifest.xml", "vendor/manifest.xml").any { File(root, it).isFile }

    /** Read from the firmware's own property files, never from the live property area (the app's overrides are there). */
    fun isDualSimFirmware(root: File): Boolean = PROP_FILES.any { name ->
        runCatching {
            val f = File(root, name)
            f.isFile && f.readLines().any { declaresDualSim(it) }
        }.getOrDefault(false)
    }

    private fun declaresDualSim(line: String): Boolean {
        val i = line.indexOf('=')
        if (i <= 0 || line.trimStart().startsWith("#")) return false
        val key = line.substring(0, i).trim()
        val value = line.substring(i + 1).trim()
        return when {
            key in MULTI_SIM_PROPS -> value in MULTI_SIM_VALUES
            key in SLOT_COUNT_PROPS -> (value.toIntOrNull() ?: 0) >= 2
            // Nokia X 4.1.2 says it only here: ro.product.screenshow=Nokia X Dual SIM
            key.startsWith("ro.product.") -> value.contains("Dual SIM", ignoreCase = true)
            else -> false
        }
    }
}
