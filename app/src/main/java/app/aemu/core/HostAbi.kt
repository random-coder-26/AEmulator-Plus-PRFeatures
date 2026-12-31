/* AEmulator Plus addition, 2026-12-30: ARM32 host support. GPL-3.0; see NOTICE.md. */
package app.aemu.core

import android.content.Context
import android.os.Build
import java.io.File

/**
 * What the PHONE is, as far as the engines care: a 64-bit ARM phone (arm64-v8a, the native64 engine and the translators) or a
 * 32-bit-only one (armeabi-v7a: no 64-bit ABI in Build.SUPPORTED_64_BIT_ABIS, which also covers a 64-bit SoC running a
 * 32-bit-only Android).
 *
 * On a 32-bit host the engines are:
 *  - Android 1.0 - 4.4 (and 5.0 - 7.1 skins with a boot path of their own): the universal engine (KK), libqemu_aemuplus_arm.so as a
 *    TCG translator on an ARM32 host (the same build as on arm64, built for ARMv7-A: native/ARM32-OLD-GUESTS.md);
 *  - Android 5.0 - 17 firmware that has only a 32-bit side: the NATIVE engine (Engine.N64 in the code, "native32" in
 *    native/guest32): libaemu32_<tag>.so runs the firmware's own ARM programs on the phone's CPU, no translator at all;
 *  - x86-32 firmware up to Android 7.x: the universal engine with libqemu_aemuplus_x86.so (also built for ARMv7-A);
 *  - everything else (arm64, x86-64 or 8.0+ x86 firmware, a firmware with a 64-bit side) cannot run: [unsupported] says why.
 *
 * Everything that depends on a library the 32-bit build does not ship yet (the GPU bridge, the SELinux daemon, the VPN hub, ...)
 * is detected by the file being there ([has]), not by the host's bitness: the day the library lands in jniLibs/armeabi-v7a the
 * feature turns on by itself.
 */
object HostAbi {
    /** unit tests: null = the real phone */
    @Volatile private var forced64: Boolean? = null
    @Volatile private var nativeDir: File? = null

    /** Called once per process (AemuApp.onCreate); [has] answers false until then. */
    fun init(ctx: Context) {
        nativeDir = File(ctx.applicationInfo.nativeLibraryDir)
    }

    /** Unit tests only. */
    internal fun forTest(is64: Boolean?, nativeLibraryDir: File? = null) {
        forced64 = is64
        nativeDir = nativeLibraryDir
    }

    private val detected64: Boolean by lazy {
        // (a plain JVM has no Build fields: the unit tests see a 64-bit host)
        runCatching { Build.SUPPORTED_64_BIT_ABIS?.isNotEmpty() }.getOrNull() ?: true
    }

    /** the phone can run 64-bit ARM code */
    val is64: Boolean get() = forced64 ?: detected64

    /** the phone has no 64-bit ABI: the engines of this build are the ARMv7-A ones */
    val is32BitOnly: Boolean get() = !is64

    /** the guest runner of the native engine for the Android release with this kernel tag (native/guest64/<tag> or native/guest32/<tag>) */
    fun runner(tag: String): String = if (is32BitOnly) "libaemu32_$tag.so" else "libaemu64_$tag.so"

    /** the binder daemon of the native engine for this kernel tag */
    fun binderd(tag: String): String = if (is32BitOnly) "libbinderd32_$tag.so" else "libbinderd64_$tag.so"

    /** this build ships [name] for the phone's ABI (always false before [init], so a unit test never finds one by accident) */
    fun has(name: String): Boolean = nativeDir?.let { File(it, name).isFile } == true

    /** the open GPU bridge's host renderer (libaemugl.so) or the universal engine's GL server is there: the guest can draw on the phone's GPU */
    val gpuBridgeShipped: Boolean get() = has("libaemugl.so") || has("libglserverd_kk.so")

    /** the legacy 2.x engine's own helpers (a setting for firmware older than 4.0) */
    val legacyEngineShipped: Boolean get() = has("libbinderd_gb.so") && has("libglserverd_gb.so") && has("libdhdrun_gb.so")

    /**
     * Why a firmware cannot run on this phone at all, or null. Only a 32-bit host has a reason: an arm64 one runs everything
     * the engines know. [root] is the unpacked tree when there is one (a tree with a 64-bit side cannot be started here even if
     * ro.product.cpu.abi names a 32-bit ABI first).
     */
    fun unsupported(img: GuestImage, root: File? = null): String? {
        if (is64) return null
        // x86-32 up to 7.x runs on the universal engine, whose translator is also built for ARMv7-A
        val x86OnKk = img.arch == GuestArch.X86 && img.api < GuestArch.X86.n64MinApi && has(GuestArch.X86.qemuLib)
        if (img.arch.foreign && !x86OnKk)
            return "This is an ${img.arch.id} firmware. It is run by a translator that exists only for 64-bit phones, and this phone is 32-bit (${abiList()})."
        if (img.abi == "arm64-v8a")
            return "This firmware is built for arm64-v8a, and this phone is 32-bit (${abiList()}): 64-bit programs cannot run on it. Only 32-bit ARM firmware works here."
        if (img.engine == Engine.N64 && root != null && !isPure32Tree(root))
            return "This firmware has a 64-bit side (lib64 / app_process64), and this phone is 32-bit (${abiList()}). Only a firmware with 32-bit programs alone can run here."
        return null
    }

    /**
     * The firmware's settings as a 32-bit phone can honour them. Applied by [GuestImage.effective], so the VM, the tree fixer and
     * the settings sheet all see the same thing; nothing here is written back to the stored image.
     */
    fun adaptSettings(s: VmSettings): VmSettings {
        // Android 5.0 - 7.1: the open GLES bridge works there (native/glbridge/host.c falls back to EGL images of textures);
        // the Vulkan bridge is only offered from 8.0. GuestVm keeps the GPU off for guests the open bridge does not serve.
        var base = if (Compat.preOreo && s.vulkan) s.copy(vulkan = false) else s
        // the closed 2.x engine's helpers have only a GNU hash table, which the linker of 5.x cannot load
        if (Compat.sdk in 1 until 23 && base.legacyEngine) base = base.copy(legacyEngine = false)
        if (is64) return base
        var o = base
        // no translator for the guest's 32-bit programs: the native engine runs them on the CPU itself
        if (!o.translate32) o = o.copy(translate32 = true)
        // (the A32 JIT and the x86 JIT are 64-bit-host translators)
        if (o.a32Jit) o = o.copy(a32Jit = false)
        if (o.x86Jit) o = o.copy(x86Jit = false)
        if (o.engineJit) o = o.copy(engineJit = false)
        // the legacy 2.x engine's helpers are not built for ARMv7-A
        if (o.legacyEngine && !legacyEngineShipped) o = o.copy(legacyEngine = false)
        // no host renderer shipped: the guest draws in software, as with the GPU switch off
        if ((o.gpu || o.hwui) && !gpuBridgeShipped) o = o.copy(gpu = false, hwui = false)
        return o
    }

    /** "armeabi-v7a, armeabi" for messages */
    fun abiList(): String = runCatching { Build.SUPPORTED_ABIS.joinToString() }.getOrDefault("armeabi-v7a")

    /**
     * The native32 engine confines the guest with a seccomp filter (SIGSEGV-free redirection of the calls that must see the guest's
     * world, native/guest32/README.md). null: cannot be told. A kernel built without CONFIG_SECCOMP has no "Seccomp:" line in
     * /proc/<pid>/status; KitKat-era kernels (3.4 and older) often have none.
     */
    fun kernelHasSeccomp(): Boolean? = runCatching {
        File("/proc/self/status").readLines().any { it.startsWith("Seccomp:") }
    }.getOrNull()

    /** true when [f] is an ELF file of the 64-bit class (a program a 32-bit phone cannot start); false for a script, a 32-bit ELF or an unreadable file */
    fun is64BitElf(f: File): Boolean = runCatching {
        f.inputStream().use { i ->
            val b = ByteArray(5)
            i.read(b) == 5 && b[0] == 0x7f.toByte() && b[1] == 'E'.code.toByte() && b[2] == 'L'.code.toByte() &&
                b[3] == 'F'.code.toByte() && b[4] == 2.toByte()
        }
    }.getOrDefault(false)
}
