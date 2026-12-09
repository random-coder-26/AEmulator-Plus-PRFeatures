/* Added for AEmulator Plus, 2026-12-08: simulated device failure scenarios (Samsung upload mode,
 * modem/CP crashes, "Can't load Android system" recovery, Android Verified Boot non-green states,
 * and failed system update screens). GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.security.MessageDigest

/**
 * Android Verified Boot (AVB 2.0) boot states.
 *
 * GREEN is normal verified boot (default: no warning screen, no property overrides).
 * Non-green states show the corresponding AVB boot warning screen before Android starts
 * and expose standard `ro.boot.verifiedbootstate` / `ro.boot.vbmeta.device_state` /
 * `ro.boot.flash.locked` / `ro.boot.veritymode` properties to the guest.
 */
enum class AvbState(val id: String) {
    GREEN("green"),
    YELLOW("yellow"),
    ORANGE("orange"),
    RED_CORRUPT("red_corrupt"),
    RED_NO_OS("red_no_os");

    val isNonGreen: Boolean get() = this != GREEN

    /** True when the bootloader refuses to boot Android at all (AVB Red - no valid OS). */
    val blocksBoot: Boolean get() = this == RED_NO_OS

    /** True when the user must press Power to acknowledge and continue booting (AVB Red - corrupt). */
    val requiresPowerToContinue: Boolean get() = this == RED_CORRUPT

    /** Seconds before Yellow/Orange automatically continue booting unless paused with Power. */
    val autoContinueSeconds: Int get() = when (this) {
        YELLOW, ORANGE -> 5
        else -> 0
    }

    /** Seconds before Red states automatically power off if not acknowledged / rebooted. */
    val powerOffTimeoutSeconds: Int get() = when (this) {
        RED_CORRUPT, RED_NO_OS -> 30
        else -> 0
    }

    /** Bootloader properties injected into the guest when this AVB state is active. */
    fun bootProperties(): Map<String, String> = when (this) {
        GREEN -> emptyMap()
        YELLOW -> mapOf(
            "ro.boot.verifiedbootstate" to "yellow",
            "ro.boot.vbmeta.device_state" to "locked",
            "ro.boot.flash.locked" to "1",
            "ro.boot.veritymode" to "enforcing",
        )
        ORANGE -> mapOf(
            "ro.boot.verifiedbootstate" to "orange",
            "ro.boot.vbmeta.device_state" to "unlocked",
            "ro.boot.flash.locked" to "0",
            "ro.boot.veritymode" to "enforcing",
        )
        RED_CORRUPT, RED_NO_OS -> mapOf(
            "ro.boot.verifiedbootstate" to "red",
            "ro.boot.vbmeta.device_state" to "locked",
            "ro.boot.flash.locked" to "1",
            "ro.boot.veritymode" to "eio",
        )
    }

    companion object {
        fun fromId(id: String?): AvbState =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: GREEN
    }
}

/**
 * Boot-time failure mode optionally persisted in [VmSettings] so the VM boots straight into
 * the selected failure screen on startup (in addition to live triggering from the VM menu).
 */
enum class BootFailMode(val id: String) {
    NONE("none"),
    CANT_LOAD_ANDROID("cant_load_android"),
    SAMSUNG_UPLOAD("samsung_upload"),
    FAILED_UPDATE("failed_update");

    companion object {
        fun fromId(id: String?): BootFailMode =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: NONE
    }
}

/** Samsung Upload Mode (RAMDUMP) cause banners and diagnostic codes. */
enum class UploadCause(
    val id: String,
    val code: String,
    val rstStat: String,
    val banner: String,
    val panicLine: String,
) {
    KERNEL_PANIC(
        id = "kernel_panic",
        code = "0xc8 (KERNEL_PANIC)",
        rstStat = "0x20000000",
        banner = "KERNEL PANIC",
        panicLine = "Kernel panic - not syncing: Fatal exception in interrupt",
    ),
    CP_CRASH(
        id = "cp_crash",
        code = "0xca (CP_CRASH)",
        rstStat = "0x40000000",
        banner = "CP CRASH UPLOAD MODE",
        panicLine = "[CP] Modem subsystem fatal error: LTE RRC crash (RAMDUMP)",
    ),
    FORCED_UPLOAD(
        id = "forced_upload",
        code = "0xab (FORCED_UPLOAD)",
        rstStat = "0x10000000",
        banner = "FORCED UPLOAD by KEY PRESSING",
        panicLine = "Forced upload triggered by key pressing (s2mpu_key_panic)",
    ),
    WATCHDOG_RESET(
        id = "watchdog_reset",
        code = "0xba (WATCHDOG_RESET)",
        rstStat = "0x00000004",
        banner = "WATCHDOG RESET",
        panicLine = "Watchdog bark! AP watchdog timeout on CPU0",
    ),
    UNKNOWN(
        id = "unknown",
        code = "0xc9 (UNKNOWN_RESET)",
        rstStat = "0x00000001",
        banner = "UPLOAD MODE",
        panicLine = "Unknown reset cause: entering RAMDUMP mode",
    );

    companion object {
        fun fromId(id: String?): UploadCause =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: KERNEL_PANIC
    }
}

/** How a simulated modem / CP (Communication Processor) crash behaves. */
enum class ModemCrashMode(val id: String) {
    /** Live RIL/Radio HAL crash: signal drops to No Service, then modem automatically restarts. */
    SSR_RECOVER("ssr"),
    /** Live RIL/Radio HAL crash: modem stays offline / baseband unavailable until recovered or rebooted. */
    PERMANENT("permanent"),
    /** Fatal CP crash: halts the VM into Samsung CP Crash Upload Mode or Qualcomm/generic CP CrashDump. */
    FATAL_CRASH_SCREEN("fatal");

    companion object {
        fun fromId(id: String?): ModemCrashMode =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: SSR_RECOVER
    }
}

/** Diagnostic reason shown at the bottom of the "Can't load Android system" recovery screen. */
enum class RecoveryCorruptReason(val id: String, val logLine: String) {
    DATA_CORRUPT("data_corrupt", "E:Failed to mount /data (Invalid argument)"),
    RESCUE_PARTY("rescue_party", "Reason: RescueParty"),
    INIT_USER0_FAILED("init_user0_failed", "Reason: init_user0_failed"),
    FS_MGR_MOUNT_ALL("fs_mgr_mount_all", "Reason: fs_mgr_mount_all");

    companion object {
        fun fromId(id: String?): RecoveryCorruptReason =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: DATA_CORRUPT
    }
}

/** Visual style of a simulated failed system update screen. */
enum class FailedUpdateStyle(val id: String) {
    /** Automatically picks Samsung Update Error on Samsung VMs and AOSP Recovery Error on others. */
    AUTO("auto"),
    /** Classic black Android Recovery lying-down robot with red exclamation mark ("Error!"). */
    AOSP_ERROR("aosp_error"),
    /** Samsung blue/teal "Installing system update..." transitioning to dead-robot "Error!". */
    SAMSUNG_UPDATE_ERROR("samsung_update"),
    /** Samsung Odin / Smart Switch emergency recovery screen ("An error has occurred while updating..."). */
    SAMSUNG_SMART_SWITCH("samsung_smart_switch"),
    /** Android A/B seamless update failure with slot fallback log. */
    AB_SLOT_FAIL("ab_slot_fail");

    companion object {
        fun fromId(id: String?): FailedUpdateStyle =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: AUTO
    }
}

/** Failure details printed on the simulated failed update screen. */
enum class FailedUpdateReason(val id: String, val code: String, val detail: String) {
    SIGNATURE_FAILED(
        id = "sig",
        code = "E:error: 21",
        detail = "Finding update package...\nOpening update package...\nVerifying update package...\nE:footer is wrong\nE:Signature verification failed\nE:error: 21\nInstallation aborted.",
    ),
    STATUS_7(
        id = "status7",
        code = "ERROR: 7",
        detail = "Verifying current system...\nassert failed: apply_patch_check(\"/system/build.prop\")\nUpdater process ended with ERROR: 7\nError installing zip file '/cache/recovery/update.zip'",
    ),
    CORRUPT_PACKAGE(
        id = "corrupt",
        code = "E:error: 2",
        detail = "Finding update package...\nOpening update package...\nE:Failed to map file\nE:Update package is corrupt\nInstallation aborted.",
    ),
    AB_PAYLOAD_HASH(
        id = "ab_hash",
        code = "kDownloadPayloadVerificationError (12)",
        detail = "update_engine: Verifying payload metadata...\nupdate_engine: Hash mismatch on partition 'system'\nupdate_engine: ErrorCode::kDownloadPayloadVerificationError (12)\nSlot _b marked unbootable; reverting to slot _a.",
    );

    companion object {
        fun fromId(id: String?): FailedUpdateReason =
            entries.firstOrNull { it.id.equals(id?.trim(), ignoreCase = true) } ?: SIGNATURE_FAILED
    }
}

/**
 * Active simulated failure screen displayed over the VM's framebuffer/surface inside the guest frame.
 */
sealed class ActiveFailScreen {
    data class SamsungUploadMode(
        val cause: UploadCause,
        val model: String,
        val buildId: String,
        val baseband: String,
        val serial: String,
        val kernel: String,
        val is64Bit: Boolean,
        val timestampMs: Long = System.currentTimeMillis(),
    ) : ActiveFailScreen()

    data class ModemCrashDump(
        val model: String,
        val baseband: String,
        val soc: String,
        val reason: String,
        val timestampMs: Long = System.currentTimeMillis(),
    ) : ActiveFailScreen()

    data class CantLoadAndroidSystem(
        val reason: RecoveryCorruptReason,
        val brand: String,
        val model: String,
        val release: String,
        val buildId: String,
        val serial: String,
        val allowRealDataWipe: Boolean = false,
    ) : ActiveFailScreen()

    data class AvbWarning(
        val state: AvbState,
        val model: String,
        val keyFingerprint: String,
        /** True when gating an actual VM startup; false when previewed live over an already-booted VM. */
        val isBootGate: Boolean,
    ) : ActiveFailScreen()

    data class FailedUpdate(
        val style: FailedUpdateStyle,
        val reason: FailedUpdateReason,
        val model: String,
        val buildId: String,
        val release: String,
        val isSamsung: Boolean,
        val simulateProgressFirst: Boolean = true,
    ) : ActiveFailScreen()
}

/** Pure helper functions and policies for simulated device failure scenarios. */
object FailScenarioPolicy {
    /** Default automatic recovery delay for Subsystem Restart (SSR) modem crashes. */
    const val MODEM_SSR_RECOVER_MS = 6_000L

    private val SAMSUNG_MODEL_PREFIXES = listOf("SM-", "GT-", "SHV-", "SCH-", "SGH-", "SPH-", "SC-", "SCV", "SHW-", "EK-")

    /**
     * True when the VM represents a Samsung device (manufacturer/brand, TouchWiz/One UI skin, or Samsung model code).
     */
    fun isSamsungDevice(
        brand: String,
        skin: String,
        model: String,
        buildPropSamsung: Boolean = false,
    ): Boolean {
        if (buildPropSamsung) return true
        if (brand.equals("samsung", ignoreCase = true)) return true
        if (skin.contains("touchwiz", ignoreCase = true) ||
            skin.contains("one ui", ignoreCase = true) ||
            skin.contains("samsung", ignoreCase = true)
        ) return true
        val upperModel = model.trim().uppercase()
        return SAMSUNG_MODEL_PREFIXES.any { upperModel.startsWith(it) }
    }

    /** Resolves [FailedUpdateStyle.AUTO] to the concrete style appropriate for this device. */
    fun resolveUpdateStyle(requested: FailedUpdateStyle, isSamsung: Boolean): FailedUpdateStyle =
        if (requested != FailedUpdateStyle.AUTO) requested
        else if (isSamsung) FailedUpdateStyle.SAMSUNG_UPDATE_ERROR
        else FailedUpdateStyle.AOSP_ERROR

    /** Deterministic 8-hex-character AVB public key fingerprint displayed on AVB Yellow screens. */
    fun avbKeyFingerprint(vmId: String, buildId: String): String {
        val digest = MessageDigest.getInstance("SHA-256")
            .digest("$vmId:$buildId:aemu-avb".toByteArray(Charsets.UTF_8))
        return digest.take(4).joinToString("") { "%02x".format(it.toInt() and 0xff) }
    }

    /** True when the failure screen represents a halted/crashed OS (as opposed to an AVB boot warning). */
    fun haltsGuest(screen: ActiveFailScreen): Boolean = when (screen) {
        is ActiveFailScreen.SamsungUploadMode,
        is ActiveFailScreen.ModemCrashDump,
        is ActiveFailScreen.CantLoadAndroidSystem,
        is ActiveFailScreen.FailedUpdate -> true
        is ActiveFailScreen.AvbWarning -> screen.state.blocksBoot
    }

    /** Realistic CPU register lines shown in Samsung Upload Mode. */
    fun uploadRegisterDump(is64Bit: Boolean, cause: UploadCause): List<String> =
        if (is64Bit) {
            when (cause) {
                UploadCause.CP_CRASH -> listOf(
                    "PC : 0xffffffc0108a4120 [cpif_modem_crash+0x44/0x90]",
                    "LR : 0xffffffc0108a40ec [mif_handle_cp_crash+0x38/0x70]",
                    "SP : 0xffffffc014203d40  PSTATE: 0x600001c5",
                    "X0 : 0x00000000000000ca  X1 : 0xffffff80c804a000",
                    "X2 : 0x00000000deadc0de  X3 : 0xffffffc011294b10",
                )
                UploadCause.WATCHDOG_RESET -> listOf(
                    "PC : 0xffffffc010098410 [s3c2410wdt_irq+0x28/0x60]",
                    "LR : 0xffffffc010081c44 [handle_irq_event+0x54/0x98]",
                    "SP : 0xffffffc014003e10  PSTATE: 0x200001c5",
                    "X0 : 0x00000000000000ba  X1 : 0xffffff8004120000",
                    "X2 : 0x0000000000000001  X3 : 0xffffffc010f82100",
                )
                else -> listOf(
                    "PC : 0xffffffc0100851f4 [sec_debug_panic_handler+0x68/0xd4]",
                    "LR : 0xffffffc0100851d0 [panic+0x148/0x2c0]",
                    "SP : 0xffffffc014183cf0  PSTATE: 0x600001c5",
                    "X0 : 0x00000000000000c8  X1 : 0xffffffc011a42080",
                    "X2 : 0x0000000000000000  X3 : 0xffffff80d0419200",
                )
            }
        } else {
            when (cause) {
                UploadCause.CP_CRASH -> listOf(
                    "PC : 0xc04821a4 [modem_crash_handler+0x34/0x78]",
                    "LR : 0xc0482180 [ipc_cp_crash+0x24/0x50]",
                    "SP : 0xdf821e60  CPSR: 0x60000193",
                    "R0 : 0x000000ca  R1 : 0xde04a000  R2 : 0xdeadc0de",
                )
                else -> listOf(
                    "PC : 0xc0042f18 [sec_debug_panic_handler+0x48/0x9c]",
                    "LR : 0xc0042ef4 [panic+0x110/0x220]",
                    "SP : 0xdf813e20  CPSR: 0x60000193",
                    "R0 : 0x000000c8  R1 : 0xc07b4120  R2 : 0x00000000",
                )
            }
        }
}
