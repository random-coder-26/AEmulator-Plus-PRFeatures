package app.aemu.core

/**
 * Added for AEmulator Plus (2026-12-29). Samsung Galaxy Note9 (SM-N960F, Android 8.1): keystore exited with 255 in every start (twelve
 * restarts, then init gave up) with
 *   keystore: Couldn't get skeymaster device!
 *   hwservicemanager: Cannot find entry vendor.samsung.security.skeymaster@3.0::ISKeymasterDevice/default in either framework or device manifest
 * Samsung's keystore asks for two services, the standard IKeymasterDevice and Samsung's own ISKeymasterDevice (an interface of its own, not
 * one derived from the standard one: SOD / encryptWithPasswordHWKey / generateCSR / testISKeymaster ride on it), and has no way on without
 * the second (it stops at the first null, there is no fallback). The firmware's manifest declares the second as hwbinder, served by its own
 * keymaster service; the engine's keymaster service (the one that is run here) serves the standard interface only, and the board's
 * declaration is not restored because no program of the board serves it (declareBoardVendorHidlHals).
 * The firmware ships the implementation, vendor.samsung.security.skeymaster@3.0-impl.so (HIDL_FETCH_ISKeymasterDevice): with no keystore
 * HAL module of the board (the TEE one is set aside) it logs "Could not find any keystore module, using software-only implementation" and
 * runs on libsoftkeymasterdevice. Declared as passthrough, keystore loads that implementation into its own process (the same way the
 * engine's keymaster service gets the standard one): no second service, nothing to be waited for.
 */
object SkeymasterHal {
    const val NAME = "vendor.samsung.security.skeymaster"
    const val IMPL = "vendor.samsung.security.skeymaster@3.0-impl.so"

    private val hwbinder = Regex("<transport(\\s[^>]*)?>\\s*hwbinder\\s*</transport>")

    /** The "arch" of a passthrough transport for the word sizes of the implementation in the tree; null when there is none. */
    fun arch(has64: Boolean, has32: Boolean): String? = when {
        has64 && has32 -> "32+64"
        has64 -> "64"
        has32 -> "32"
        else -> null
    }

    /** [block] (one <hal> element of the firmware's manifest) with its hwbinder transport made a passthrough one; null when it has none to change. */
    fun asPassthrough(block: String, arch: String): String? {
        if (!hwbinder.containsMatchIn(block)) return null
        return hwbinder.replace(block, "<transport arch=\"$arch\">passthrough</transport>")
    }

    /** a <hal> element declaring ISKeymasterDevice/default as a passthrough HAL of [arch] */
    fun passthroughBlock(arch: String): String = """    <hal format="hidl">
        <name>$NAME</name>
        <transport arch="$arch">passthrough</transport>
        <version>3.0</version>
        <interface>
            <name>ISKeymasterDevice</name>
            <instance>default</instance>
        </interface>
    </hal>
"""

    private val named = Regex("<name>\\s*" + Regex.escape(NAME) + "\\s*</name>")

    /** [manifest] with the passthrough declaration added; null when it is declared already or is no manifest */
    fun declareIn(manifest: String, arch: String): String? {
        if (named.containsMatchIn(manifest)) return null
        val at = manifest.lastIndexOf("</manifest>")
        if (at < 0) return null
        return manifest.substring(0, at) + passthroughBlock(arch) + manifest.substring(at)
    }

    private val halElement = Regex("[ \\t]*<hal\\b[^>]*>.*?</hal>[ \\t]*\\r?\\n?", RegexOption.DOT_MATCHES_ALL)

    /**
     * Added 2026-12-29 (second part). [manifest] with ISKeymasterDevice declared as a passthrough HAL of [arch], whatever it said before:
     * not declared at all -> the declaration is added; declared as hwbinder (the firmware's own manifest, which nothing here serves) ->
     * that element is made a passthrough one; declared as passthrough already -> null, nothing to change (so it is safe on every start).
     */
    fun ensurePassthrough(manifest: String, arch: String): String? {
        if (!named.containsMatchIn(manifest)) return declareIn(manifest, arch)
        var changed = false
        val out = halElement.replace(manifest) { m ->
            if (!named.containsMatchIn(m.value)) return@replace m.value
            val converted = asPassthrough(m.value, arch) ?: return@replace m.value
            changed = true
            converted
        }
        return if (changed) out else null
    }
}
