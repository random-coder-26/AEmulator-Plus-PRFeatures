/* Added for AEmulator Plus, 2026-12-24: Open GApps packages. GPL-3.0; see LICENSE. */
package app.aemu.core

import app.aemu.archive.ArcStreams
import java.io.ByteArrayInputStream
import java.io.DataInputStream
import java.io.FilterInputStream
import java.io.InputStream
import java.io.SequenceInputStream
import java.util.zip.CRC32
import java.util.zip.ZipFile

/**
 * Open GApps: one .tar.lz (or .tar.xz) per app, and an installer.sh whose lists say what each variant removes. The lists are
 * read from the package; the script's selection rules for a flash without a gapps-config are repeated here.
 */
internal object OpenGapps {
    private val ARCHIVE = Regex("(Core|GApps)/([A-Za-z0-9]+)(-lib)?-(all|common|arm|arm64|x86|x86_64)\\.tar\\.(lz|xz)")
    fun matches(zip: ZipFile): Boolean = zip.getEntry("installer.sh") != null && zip.getEntry("g.prop") != null &&
        zip.entries().asSequence().any { ARCHIVE.matches(it.name) }

    private fun text(zip: ZipFile, name: String): String =
        zip.getEntry(name)?.let { e -> zip.getInputStream(e).use { it.readBytes() }.toString(Charsets.UTF_8) }
            ?: throw AddonZip.Failure("$name is missing from the package")

    fun plan(zip: ZipFile, device: AddonZip.Device): AddonZip.Plan {
        val script = text(zip, "installer.sh")
        val lists = HashMap<String, List<String>>()
        for (m in Regex("(?m)^([a-z0-9_]+)_list=\"([^\"]*)\"").findAll(script))
            lists.putIfAbsent(m.groupValues[1], m.groupValues[2].split('\n').map { it.trim() }.filter { it.isNotEmpty() && '$' !in it })
        fun list(name: String) = lists[name].orEmpty()
        val props = PropArea.parseProps(text(zip, "g.prop"))
        val densities = text(zip, "app_densities.txt").lineSequence().map { it.trim().split('/') }.filter { it.size >= 3 }
            .groupBy({ it[0] + "/" + it[1] }, { it[2] })
        val sizes = text(zip, "app_sizes.txt").lineSequence().map { it.split('\t') }.filter { it.size == 3 }
            .associate { (it[0] + "/" + it[1]) to (it[2].trim().toLongOrNull() ?: 0L) }

        val archives = zip.entries().asSequence().mapNotNull { ARCHIVE.matchEntire(it.name) }.toList()
        val selected = archives.map { it.groupValues[2] }.toMutableSet()
        fun drop(app: String, unless: Boolean) { if (!unless) selected.remove(app) }
        drop("setupwizardtablet", device.tablet)
        drop("setupwizarddefault", !device.tablet)
        drop("backuprestore", !device.pixel)
        drop("datatransfertool", device.pixel)
        drop("pixellauncher", "wallpapers" in selected && "search" in selected)
        drop("googlenow", "search" in selected)
        drop("calsync", "calendargoogle" !in selected)
        drop("dialergoogle", "dialerframework" in selected)
        drop("messenger", "carrierservices" in selected)
        if ("chrome" in selected) drop("webviewgoogle", false)

        // what the script removes: its "stock" lists by their name, for the apps that take their place
        val removeLists = ArrayList(listOf("provision", "extsharedstock", "extservicesstock"))
        if ("calendargoogle" in selected) removeLists += "calendarstock"
        for ((app, name) in listOf("packageinstallergoogle" to "packageinstallerstock", "wallpapers" to "wallpapersstock",
                "contactsgoogle" to "contactsstock", "dialergoogle" to "dialerstock", "keyboardgoogle" to "keyboardstock",
                "taggoogle" to "tagstock", "webviewgoogle" to "webviewstock"))
            if (app in selected) removeLists += name
        // the big variants also replace the AOSP apps they have a Google one for
        if (props["ro.addon.open_type"] in setOf("stock", "super", "aroma")) {
            for ((app, name) in listOf("chrome" to "browser", "gmail" to "email", "photos" to "gallery", "messenger" to "mms",
                    "googletts" to "picotts"))
                if (app in selected) removeLists += name
            removeLists += "camerastock"
            if ("pixellauncher" in selected || "googlenow" in selected) removeLists += "launcher"
        }
        val remove = LinkedHashSet<String>()
        for (path in removeLists.flatMap(::list)) {
            remove += path
            if (!path.startsWith("product/")) { remove += "product/$path"; remove += "system_ext/$path" }
        }
        // copies of the Google apps in other places
        for (name in listOf("other", "privapp", "obsolete")) remove += list(name)
        remove += text(zip, "gapps-remove.txt").lineSequence().map { it.trim() }.filter { it.startsWith("/system/") }
            .map { it.removePrefix("/system/") }

        var bytes = 0L
        val chosen = ArrayList<AddonZip.Archive>()
        for (m in archives.filter { it.groupValues[2] in selected }) {
            val folder = m.value.substringAfter('/').substringBefore(".tar")
            val dpi = pickDensity(densities[m.groupValues[1] + "/" + folder].orEmpty(), device.density)
            val folders = listOfNotNull(dpi, "common")
            for (f in folders) bytes += (sizes["$folder/$f"] ?: 0L) * 1024
            chosen += AddonZip.Archive(m.value, folders.map { "$folder/$it/" })
        }
        // the installer leaves g.prop in /system/etc: it is how a later package knows what is installed
        return AddonZip.Plan(
            items = listOf(AddonZip.Item("system", "etc/g.prop", "g.prop", null)),
            archives = chosen, remove = emptySet(), removePaths = remove,
            android = props["ro.addon.platform"], abi = when (props["ro.addon.arch"]) {
                "arm" -> "armeabi-v7a"; "arm64" -> "arm64-v8a"; "x86" -> "x86"; "x86_64" -> "x86_64"; else -> null
            },
            sdk = props["ro.addon.sdk"]?.toIntOrNull(), packages = chosen.map { it.entry.substringAfter('/').substringBefore('-') },
            bytes = bytes,
        )
    }

    /** which_dpi of installer.sh: this density, else nodpi, else the closest higher one, else the closest lower one. */
    fun pickDensity(available: List<String>, density: Int?): String? {
        val numbers = available.flatMap { dir -> dir.split('-').mapNotNull { n -> n.toIntOrNull()?.let { it to dir } } }
        if (density != null) numbers.firstOrNull { it.first == density }?.let { return it.second }
        if ("nodpi" in available) return "nodpi"
        if (density == null) return numbers.maxByOrNull { it.first }?.second
        return numbers.filter { it.first > density }.minByOrNull { it.first }?.second
            ?: numbers.maxByOrNull { it.first }?.second
    }

    // ------------------------------------------------------------------ .tar.lz / .tar.xz

    /** Passes on everything but the last 20 bytes, which stay in [trailer] (the CRC and lengths of an lzip file). */
    private class HeldTrailer(private val raw: InputStream) : InputStream() {
        private val buf = ByteArray(1 shl 18)
        private var start = 0
        private var end = 0
        val trailer: ByteArray get() = buf.copyOfRange(start, end)

        override fun read(): Int {
            val one = ByteArray(1)
            return if (read(one, 0, 1) < 0) -1 else one[0].toInt() and 255
        }

        override fun read(b: ByteArray, off: Int, len: Int): Int {
            if (len == 0) return 0
            while (end - start <= 20) {
                if (start > 0) { buf.copyInto(buf, 0, start, end); end -= start; start = 0 }
                val n = raw.read(buf, end, buf.size - end)
                if (n < 0) return -1
                end += n
            }
            val n = minOf(len, end - start - 20)
            buf.copyInto(b, off, start, start + n)
            start += n
            return n
        }
    }

    /**
     * A single-member lzip file, checked against the CRC and length in its trailer. Its data is a plain LZMA stream with an
     * end marker, so it goes to the native decoder (libaemuarc) behind the header of a .lzma file.
     */
    private class Lzip private constructor(private val held: HeldTrailer, decoded: InputStream) : FilterInputStream(decoded) {
        private val crc = CRC32()
        private var count = 0L
        private var checked = false

        override fun read(): Int {
            val one = ByteArray(1)
            return if (read(one, 0, 1) < 0) -1 else one[0].toInt() and 255
        }

        override fun read(b: ByteArray, off: Int, len: Int): Int {
            val n = `in`.read(b, off, len)
            if (n > 0) { crc.update(b, off, n); count += n }
            if (n < 0 && !checked) {
                if (held.read(ByteArray(1), 0, 1) >= 0) throw AddonZip.Failure("a damaged .lz archive in the package")
                val t = held.trailer
                fun le(at: Int, size: Int) = (0 until size).fold(0L) { v, i -> v or ((t[at + i].toLong() and 255) shl (8 * i)) }
                if (t.size != 20 || le(0, 4) != crc.value || le(4, 8) != count)
                    throw AddonZip.Failure("a damaged .lz archive in the package")
                checked = true
            }
            return n
        }

        companion object {
            fun open(raw: InputStream): Lzip {
                val h = ByteArray(6)
                DataInputStream(raw).readFully(h)
                if (String(h, 0, 4) != "LZIP" || h[4].toInt() != 1) throw AddonZip.Failure("not an lzip archive")
                val coded = h[5].toInt() and 255
                val base = 1 shl (coded and 31)
                val dictionary = base - base / 16 * (coded ushr 5)
                // .lzma header: lc=3 lp=0 pb=2, the dictionary size, eight 0xFF for "size unknown"
                val alone = ByteArray(13) { i ->
                    when { i == 0 -> 0x5D; i < 5 -> (dictionary ushr (8 * (i - 1))).toByte(); else -> -1 }
                }
                val held = HeldTrailer(raw)
                return Lzip(held, ArcStreams.lzma(SequenceInputStream(ByteArrayInputStream(alone), held)))
            }
        }
    }

    /** Calls [file] for every regular file of the archive; [file] may read the whole entry or none of it. */
    fun untar(input: InputStream, xz: Boolean, file: (String, InputStream) -> Unit) {
        val data = DataInputStream((if (xz) ArcStreams.xz(input) else Lzip.open(input)).buffered(1 shl 16))
        data.use {
            val header = ByteArray(512)
            var longName: String? = null
            fun field(at: Int, len: Int) = String(header, at, len, Charsets.UTF_8).substringBefore('\u0000')
            fun skip(n: Long) {
                val buf = ByteArray(1 shl 16)
                var left = n
                while (left > 0) { val k = minOf(left, buf.size.toLong()).toInt(); data.readFully(buf, 0, k); left -= k }
            }
            while (true) {
                data.readFully(header)
                if (header.all { it.toInt() == 0 }) break
                val size = field(124, 12).trim().ifEmpty { "0" }.toLongOrNull(8) ?: throw AddonZip.Failure("a damaged tar in the package")
                val pad = (512 - size % 512) % 512
                when (val type = header[156].toInt().toChar()) {
                    'L' -> {
                        if (size > 4096) throw AddonZip.Failure("a damaged tar in the package")
                        val b = ByteArray(size.toInt()); data.readFully(b); skip(pad)
                        longName = String(b, Charsets.UTF_8).substringBefore('\u0000')
                    }
                    '0', '\u0000' -> {
                        val prefix = if (field(257, 6) == "ustar") field(345, 155) else ""
                        val name = longName ?: if (prefix.isEmpty()) field(0, 100) else prefix + "/" + field(0, 100)
                        longName = null
                        var left = size
                        val body = object : InputStream() {
                            override fun read(): Int = if (left <= 0) -1 else data.readUnsignedByte().also { left-- }
                            override fun read(b: ByteArray, off: Int, len: Int): Int {
                                if (len == 0) return 0
                                if (left <= 0) return -1
                                val k = minOf(left, len.toLong()).toInt()
                                data.readFully(b, off, k); left -= k
                                return k
                            }
                        }
                        file(name.removePrefix("./"), body)
                        skip(left + pad)
                    }
                    '5' -> { longName = null; skip(size + pad) }
                    else -> throw AddonZip.Failure("the package has a tar entry of type $type, which is not installed")
                }
            }
            // to the end, so that the archive's checksum is verified
            val rest = ByteArray(4096)
            while (data.read(rest) >= 0) Unit
        }
    }
}
