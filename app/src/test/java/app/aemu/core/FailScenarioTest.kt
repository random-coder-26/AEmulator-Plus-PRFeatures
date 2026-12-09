package app.aemu.core

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class FailScenarioTest {

    @Test
    fun avbStateParsingAndFlags() {
        for (state in AvbState.entries) {
            assertEquals(state, AvbState.fromId(state.id))
            assertEquals(state, AvbState.fromId("  ${state.id.uppercase()}  "))
        }
        assertEquals(AvbState.GREEN, AvbState.fromId(null))
        assertEquals(AvbState.GREEN, AvbState.fromId(""))
        assertEquals(AvbState.GREEN, AvbState.fromId("unknown"))

        assertFalse(AvbState.GREEN.isNonGreen)
        assertTrue(AvbState.YELLOW.isNonGreen)
        assertTrue(AvbState.ORANGE.isNonGreen)
        assertTrue(AvbState.RED_CORRUPT.isNonGreen)
        assertTrue(AvbState.RED_NO_OS.isNonGreen)

        assertFalse(AvbState.GREEN.blocksBoot)
        assertFalse(AvbState.YELLOW.blocksBoot)
        assertFalse(AvbState.ORANGE.blocksBoot)
        assertFalse(AvbState.RED_CORRUPT.blocksBoot)
        assertTrue(AvbState.RED_NO_OS.blocksBoot)

        assertTrue(AvbState.RED_CORRUPT.requiresPowerToContinue)
        assertFalse(AvbState.ORANGE.requiresPowerToContinue)
        assertFalse(AvbState.RED_NO_OS.requiresPowerToContinue)

        assertEquals(5, AvbState.YELLOW.autoContinueSeconds)
        assertEquals(5, AvbState.ORANGE.autoContinueSeconds)
        assertEquals(0, AvbState.RED_CORRUPT.autoContinueSeconds)
        assertEquals(30, AvbState.RED_CORRUPT.powerOffTimeoutSeconds)
        assertEquals(30, AvbState.RED_NO_OS.powerOffTimeoutSeconds)
        assertEquals(0, AvbState.ORANGE.powerOffTimeoutSeconds)
    }

    @Test
    fun avbBootPropertiesMatchSpec() {
        assertTrue(AvbState.GREEN.bootProperties().isEmpty())

        val yellow = AvbState.YELLOW.bootProperties()
        assertEquals("yellow", yellow["ro.boot.verifiedbootstate"])
        assertEquals("locked", yellow["ro.boot.vbmeta.device_state"])
        assertEquals("1", yellow["ro.boot.flash.locked"])
        assertEquals("enforcing", yellow["ro.boot.veritymode"])

        val orange = AvbState.ORANGE.bootProperties()
        assertEquals("orange", orange["ro.boot.verifiedbootstate"])
        assertEquals("unlocked", orange["ro.boot.vbmeta.device_state"])
        assertEquals("0", orange["ro.boot.flash.locked"])
        assertEquals("enforcing", orange["ro.boot.veritymode"])

        for (red in listOf(AvbState.RED_CORRUPT, AvbState.RED_NO_OS)) {
            val props = red.bootProperties()
            assertEquals("red", props["ro.boot.verifiedbootstate"])
            assertEquals("locked", props["ro.boot.vbmeta.device_state"])
            assertEquals("1", props["ro.boot.flash.locked"])
            assertEquals("eio", props["ro.boot.veritymode"])
        }
    }

    @Test
    fun enumFromIdRoundTripsAndDefaults() {
        for (m in BootFailMode.entries) assertEquals(m, BootFailMode.fromId(m.id))
        assertEquals(BootFailMode.NONE, BootFailMode.fromId("nope"))

        for (c in UploadCause.entries) assertEquals(c, UploadCause.fromId(c.id))
        assertEquals(UploadCause.KERNEL_PANIC, UploadCause.fromId("nope"))

        for (m in ModemCrashMode.entries) assertEquals(m, ModemCrashMode.fromId(m.id))
        assertEquals(ModemCrashMode.SSR_RECOVER, ModemCrashMode.fromId("nope"))

        for (r in RecoveryCorruptReason.entries) assertEquals(r, RecoveryCorruptReason.fromId(r.id))
        assertEquals(RecoveryCorruptReason.DATA_CORRUPT, RecoveryCorruptReason.fromId("nope"))

        for (s in FailedUpdateStyle.entries) assertEquals(s, FailedUpdateStyle.fromId(s.id))
        assertEquals(FailedUpdateStyle.AUTO, FailedUpdateStyle.fromId("nope"))

        for (r in FailedUpdateReason.entries) assertEquals(r, FailedUpdateReason.fromId(r.id))
        assertEquals(FailedUpdateReason.SIGNATURE_FAILED, FailedUpdateReason.fromId("nope"))
    }

    @Test
    fun samsungDeviceDetection() {
        assertTrue(FailScenarioPolicy.isSamsungDevice("samsung", "", "Pixel", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("generic", "TouchWiz", "Device", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("generic", "One UI 6", "Device", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("generic", "", "SM-G930U", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("generic", "", "GT-I9500", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("generic", "", "SC-02H", false))
        assertTrue(FailScenarioPolicy.isSamsungDevice("google", "", "Pixel 7", true))

        assertFalse(FailScenarioPolicy.isSamsungDevice("google", "Pixel", "Pixel 7", false))
        assertFalse(FailScenarioPolicy.isSamsungDevice("Sony", "Xperia", "R800i", false))
        assertFalse(FailScenarioPolicy.isSamsungDevice("LGE", "AOSP", "Nexus 5", false))
    }

    @Test
    fun resolveUpdateStyleAutoAndExplicit() {
        assertEquals(
            FailedUpdateStyle.SAMSUNG_UPDATE_ERROR,
            FailScenarioPolicy.resolveUpdateStyle(FailedUpdateStyle.AUTO, isSamsung = true),
        )
        assertEquals(
            FailedUpdateStyle.AOSP_ERROR,
            FailScenarioPolicy.resolveUpdateStyle(FailedUpdateStyle.AUTO, isSamsung = false),
        )
        assertEquals(
            FailedUpdateStyle.SAMSUNG_SMART_SWITCH,
            FailScenarioPolicy.resolveUpdateStyle(FailedUpdateStyle.SAMSUNG_SMART_SWITCH, isSamsung = false),
        )
        assertEquals(
            FailedUpdateStyle.AB_SLOT_FAIL,
            FailScenarioPolicy.resolveUpdateStyle(FailedUpdateStyle.AB_SLOT_FAIL, isSamsung = true),
        )
    }

    @Test
    fun avbKeyFingerprintIsDeterministicEightHexChars() {
        val fp1 = FailScenarioPolicy.avbKeyFingerprint("vm-1", "TQ3A.230901")
        val fp2 = FailScenarioPolicy.avbKeyFingerprint("vm-1", "TQ3A.230901")
        val fp3 = FailScenarioPolicy.avbKeyFingerprint("vm-2", "TQ3A.230901")
        assertEquals(fp1, fp2)
        assertNotEquals(fp1, fp3)
        assertTrue(fp1.matches(Regex("[0-9a-f]{8}")))
    }

    @Test
    fun haltsGuestPolicy() {
        assertTrue(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.SamsungUploadMode(
                    UploadCause.KERNEL_PANIC, "SM-G930U", "NRD90M", "G930UUEU4BQH7", "1234", "3.18", true,
                ),
            ),
        )
        assertTrue(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.ModemCrashDump("Pixel", "g5123", "Tensor", "err_fatal"),
            ),
        )
        assertTrue(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.CantLoadAndroidSystem(
                    RecoveryCorruptReason.DATA_CORRUPT, "google", "Pixel", "13", "TQ3A", "1234",
                ),
            ),
        )
        assertTrue(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.FailedUpdate(
                    FailedUpdateStyle.AOSP_ERROR, FailedUpdateReason.SIGNATURE_FAILED, "Pixel", "TQ3A", "13", false,
                ),
            ),
        )
        assertFalse(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.AvbWarning(AvbState.ORANGE, "Pixel", "deadbeef", isBootGate = true),
            ),
        )
        assertFalse(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.AvbWarning(AvbState.YELLOW, "Pixel", "deadbeef", isBootGate = true),
            ),
        )
        assertFalse(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.AvbWarning(AvbState.RED_CORRUPT, "Pixel", "deadbeef", isBootGate = true),
            ),
        )
        assertTrue(
            FailScenarioPolicy.haltsGuest(
                ActiveFailScreen.AvbWarning(AvbState.RED_NO_OS, "Pixel", "deadbeef", isBootGate = true),
            ),
        )
    }

    @Test
    fun uploadRegisterDumpFormatting() {
        val arm64Cp = FailScenarioPolicy.uploadRegisterDump(is64Bit = true, cause = UploadCause.CP_CRASH)
        assertTrue(arm64Cp.any { it.contains("PSTATE") })
        assertTrue(arm64Cp.any { it.contains("cpif_modem_crash") })

        val arm64Wdt = FailScenarioPolicy.uploadRegisterDump(is64Bit = true, cause = UploadCause.WATCHDOG_RESET)
        assertTrue(arm64Wdt.any { it.contains("wdt") })

        val arm32Panic = FailScenarioPolicy.uploadRegisterDump(is64Bit = false, cause = UploadCause.KERNEL_PANIC)
        assertTrue(arm32Panic.any { it.contains("CPSR") })
        assertTrue(arm32Panic.any { it.contains("sec_debug_panic_handler") })
    }

    @Test
    fun vmSettingsJsonRoundTripForFailSimulationFields() {
        val original = VmSettings(
            avbState = AvbState.RED_CORRUPT.id,
            bootFailMode = BootFailMode.CANT_LOAD_ANDROID.id,
        )
        val restored = VmSettings.fromJson(original.toJson())
        assertEquals(AvbState.RED_CORRUPT.id, restored.avbState)
        assertEquals(BootFailMode.CANT_LOAD_ANDROID.id, restored.bootFailMode)

        // Legacy JSON missing the new fields or null falls back to defaults.
        val legacy = VmSettings.fromJson(JSONObject())
        assertEquals(AvbState.GREEN.id, legacy.avbState)
        assertEquals(BootFailMode.NONE.id, legacy.bootFailMode)
        val fromNull = VmSettings.fromJson(null)
        assertEquals(AvbState.GREEN.id, fromNull.avbState)
        assertEquals(BootFailMode.NONE.id, fromNull.bootFailMode)

        // Unknown values normalize safely back to GREEN / NONE.
        val bad = VmSettings.fromJson(JSONObject().put("avbState", "purple").put("bootFailMode", "bogus"))
        assertEquals(AvbState.GREEN.id, bad.avbState)
        assertEquals(BootFailMode.NONE.id, bad.bootFailMode)
    }
}
