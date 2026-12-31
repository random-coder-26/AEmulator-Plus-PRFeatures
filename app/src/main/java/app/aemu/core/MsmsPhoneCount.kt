// Added for AEmulator Plus (2026-12-28)
package app.aemu.core

import java.io.File

/**
 * Spreadtrum "MSMS" firmware (MocorDroid 2.3.5 / Android 4.0.3, e.g. GT-N9300): the SIM count comes from
 * `persist.msms.phone_count`, which the boot ramdisk's default.prop sets to 2 on a dual SIM phone and the framework
 * reads with a default of 1 (PhoneFactory.getPhoneCount()).
 *
 * The count decides how the phone app names its binder services. PhoneFactory.getServiceName("phone", id) gives "phone0",
 * "phone1" only when the count is above 1; at 1 every PhoneInterfaceManager is published as plain "phone". MsmsPhoneApp
 * then publishes its CompositePhoneInterfaceManager as "phone" as well, servicemanager answers
 * "add_service('phone') - ALREADY REGISTERED", ServiceManagerProxy.addService throws SecurityException and
 * com.android.phone dies in onCreate ("Unable to create application com.android.phone.MsmsPhoneApp"), on every restart,
 * until ActivityManager gives up ("crashed too many times"). No telephony: no SIM state, no SMS, no radio.
 *
 * An image whose tree has no ramdisk files (the boot image was not imported, or only system.img was) never gets the
 * property, so the framework falls back to 1. The firmware still says what it is: `ro.msms.phone_count=2sim` in
 * system/build.prop. This object reads that (or the ramdisk's own line, when the tree has one) and the VM start sets
 * the property to match, exactly what the phone's boot ramdisk does.
 */
object MsmsPhoneCount {
    const val PROP = "persist.msms.phone_count"
    private const val DECLARED = "ro.msms.phone_count"
    private val FILES = listOf("default.prop", "system/default.prop", "system/build.prop")

    /** The leading number of a value like "2", "2sim" or " 2 "; null when it does not start with a digit. */
    fun parse(value: String?): Int? {
        val v = value?.trim() ?: return null
        val digits = v.takeWhile { it.isDigit() }
        return digits.takeIf { it.isNotEmpty() && it.length <= 2 }?.toIntOrNull()
    }

    /**
     * The SIM count a Spreadtrum MSMS firmware declares, only when it is 2 or more (at 1 the framework default is already
     * right and nothing is changed). The ramdisk's [PROP] wins over the build.prop line when both exist.
     */
    fun dualCount(root: File): Int? {
        var fromBuild: Int? = null
        for (rel in FILES) {
            val props = runCatching {
                File(root, rel).takeIf { it.isFile }?.let { PropArea.parseProps(it.readText(Charsets.UTF_8)) }
            }.getOrNull() ?: continue
            parse(props[PROP])?.let { return it.takeIf { n -> n >= 2 } }
            if (fromBuild == null) fromBuild = parse(props[DECLARED])
        }
        return fromBuild?.takeIf { it in 2..4 }
    }
}
