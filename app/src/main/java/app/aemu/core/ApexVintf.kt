package app.aemu.core

import java.io.File

/**
 * The VINTF fragments of a vendor APEX (apex/<module>/etc/vintf/) copied into the vendor manifest directory. With the
 * APEXes unpacked here servicemanager does not honour them where they are: it refused every HAL they declare
 * (addService: -3), the audio effect factory among them, without which audioserver crashes.
 */
internal object ApexVintf {
    private const val PREFIX = "aemu.apex."
    private val HAL = Regex("<hal\\b[^>]*>.*?</hal>", RegexOption.DOT_MATCHES_ALL)
    private val NAME = Regex("<name>\\s*([^<\\s]+)\\s*</name>")
    private val FQNAME = Regex("[ \\t]*<fqname>\\s*([^<\\s]+)\\s*</fqname>[ \\t]*\\r?\\n?")

    fun install(root: File, log: (String) -> Unit) {
        val vendor = listOf("system/vendor", "vendor").map { File(root, it) }.firstOrNull { File(it, "etc/vintf").isDirectory } ?: return
        val dir = File(vendor, "etc/vintf/manifest")
        dir.listFiles().orEmpty().filter { it.name.startsWith(PREFIX) }.forEach { it.delete() }
        val modules = listOf("system/vendor/apex", "vendor/apex")
            .flatMap { File(root, it).listFiles().orEmpty().toList() }
            .map { it.canonicalFile }.distinct().sortedBy { it.name }
        // an instance declared twice makes libvintf throw the whole device manifest away
        val declared = HashSet<String>()
        (listOf(File(vendor, "etc/vintf/manifest.xml")) + dir.listFiles().orEmpty())
            .filter { it.isFile }
            .forEach { f -> HAL.findAll(f.readText()).forEach { declared += keys(it.value) } }
        var copied = 0
        for (m in modules) for (f in File(m, "etc/vintf").listFiles().orEmpty().filter { it.name.endsWith(".xml") }.sortedBy { it.name }) {
            var kept = 0
            val text = HAL.replace(f.readText()) { match ->
                val hal = match.value
                val name = NAME.find(hal)?.groupValues?.get(1) ?: ""
                val out = FQNAME.replace(hal) { q -> if ("$name ${q.groupValues[1]}" in declared) "" else q.value }
                val mine = keys(out)
                // nothing left of it: every instance is declared already
                if (FQNAME.containsMatchIn(hal) && !FQNAME.containsMatchIn(out) || mine.all { it in declared }) ""
                else { declared += mine; kept++; out }
            }
            if (kept == 0) continue
            dir.mkdirs()
            File(dir, "$PREFIX${m.name}.${f.name}").writeText(text)
            copied++
        }
        if (copied > 0) log("apex vintf: $copied vendor APEX fragment(s) copied into the vendor manifest")
    }

    /** "package instance" for every fqname of a <hal>; the whole block for one written another way */
    private fun keys(hal: String): List<String> {
        val name = NAME.find(hal)?.groupValues?.get(1) ?: return listOf(hal)
        val q = FQNAME.findAll(hal).map { "$name ${it.groupValues[1]}" }.toList()
        return q.ifEmpty { listOf(hal.replace(Regex("\\s+"), "")) }
    }
}
