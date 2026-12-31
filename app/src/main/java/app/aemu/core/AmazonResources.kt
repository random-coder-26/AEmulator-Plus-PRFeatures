package app.aemu.core

import java.io.File

/**
 * Added for AEmulator Plus (2026-12-27). Fire OS (Fire Phone 4.6.1 / Android 4.4.4, "SD4930UR") keeps its own resource
 * packages next to framework-res.apk and names them in the environment variable AMAZON_EXTRA_RESOURCE_LIST, which the
 * firmware's init.rc exports to every process (a colon-separated list of apk paths).
 *
 * Two places read it:
 *  - libandroidfw (AssetManager::addDefaultAssets) adds each path to the system assets ("Failed to add Amazon Resource");
 *    with the variable unset it quietly adds none.
 *  - PackageManagerService.<init> (services.odex): `System.getenv("AMAZON_EXTRA_RESOURCE_LIST")` is logged as
 *    "amazonResourceList: <value>", then split(":") and every entry is put on the "already dexopted" list. There is no null
 *    check, so with the variable unset the constructor ends in a NullPointerException ("Failure starting core service"),
 *    the whole chain of services after the package manager then fails with BOOT FAILURE, system_server ends itself and
 *    the zygote kills itself after it, which the host reports as "zygote exited (code 137)".
 *
 * The variable is only supplied to a firmware that asks for it: one of the two readers above must contain the variable's
 * name (see [wanted]); any other tree, Amazon or not, gets nothing.
 *
 * The Fire OS update package carries no boot image, so there is no init.rc to take the export from. The list is the two
 * resource-only packages the firmware itself names as API libraries in /system/etc/api_versions.conf (amazon-res=0.16,
 * amazon-b-res=0.16; package ids 0x10 and 0x12). euclid-res.apk (package id 0x7b, api "euclid") is not on it: it is an
 * application-level resource package of the Euclid library, not a system asset.
 */
object AmazonResources {
    const val ENV = "AMAZON_EXTRA_RESOURCE_LIST"

    /** in the order of their package ids */
    private val PACKAGES = listOf("amazon-res.apk", "amazon-b-res.apk")

    /** the two readers of the variable; the name is in their string data */
    private val READERS = listOf("system/lib/libandroidfw.so", "system/framework/services.odex")

    /** true when the firmware itself reads [ENV] (the name is in libandroidfw.so or services.odex) */
    fun wanted(root: File): Boolean = READERS.any { containsText(File(root, it), ENV) }

    /** the value for [ENV], or null when the firmware does not read it or none of the packages is in /system/framework */
    fun value(root: File): String? {
        if (!wanted(root)) return null
        val present = PACKAGES.filter { File(root, "system/framework/$it").isFile }
        return if (present.isEmpty()) null else present.joinToString(":") { "/system/framework/$it" }
    }

    /** [env] with [ENV] set to [value] when the firmware's own exports (init.rc) did not set it; the firmware's value always wins */
    fun apply(env: MutableMap<String, String>, value: String?) {
        if (value != null && ENV !in env) env[ENV] = value
    }

    internal fun containsText(f: File, text: String): Boolean {
        if (!f.isFile) return false
        val needle = text.toByteArray(Charsets.US_ASCII)
        val buf = ByteArray(1 shl 16)
        return runCatching {
            f.inputStream().use { ins ->
                var have = 0
                var found = false
                while (!found) {
                    val n = ins.read(buf, have, buf.size - have)
                    if (n < 0) break
                    val end = have + n
                    found = indexOf(buf, end, needle) >= 0
                    // keep the tail, so a name split across two reads is still found
                    val keep = minOf(needle.size - 1, end)
                    System.arraycopy(buf, end - keep, buf, 0, keep)
                    have = keep
                }
                found
            }
        }.getOrDefault(false)
    }

    private fun indexOf(b: ByteArray, len: Int, n: ByteArray): Int {
        var i = 0
        while (i <= len - n.size) {
            var j = 0
            while (j < n.size && b[i + j] == n[j]) j++
            if (j == n.size) return i
            i++
        }
        return -1
    }
}
