package app.aemu.importer

import java.io.File
import app.aemu.archive.ArcStreams
import java.io.FilterInputStream
import java.io.IOException
import java.io.InputStream
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.StandardOpenOption
import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import org.apache.commons.compress.archivers.zip.ZipArchiveInputStream
import org.apache.commons.compress.compressors.CompressorStreamFactory

/**
 * Samsung CSC (Consumer Software Customization) packages: the carrier / country defaults that live in
 * /system/csc (customer.xml, others.xml, sales_code.dat, ...). Samsung firmware reads them at boot and in several
 * system services; with no real CSC the importer only has an empty stub.
 *
 * Odin ships it as `GT-xxxx-CSC-<code>.tar.md5` holding `csc.rfs`, a small FAT volume with `csc.zip` inside; the
 * zip carries the files of the system/csc folder plus a few carrier apps and libraries. Everything under system/csc is taken, carrier apps
 * included (a multi-CSC package keeps them under <CODE>/system/app, where the PackageManager does not scan them). Modified for
 * AEmulator Plus (2026-12-26): the other data an update zip lays on /system (VODB, sipdb, CSCVersion.txt, SW_Configuration.xml) is
 * taken too; its code folders (system/app, priv-app, lib, framework, bin, ...), etc and build.prop never are.
 * Files are written to disk while the package is read, so the size of a file is no longer limited by memory.
 * Content-first: a zip, a (compressed) tar, a FAT image, an ext4 image (sparse or raw), or any nesting of those is understood whatever its name.
 *
 * Modified for AEmulator Plus (2026-12-26): the CSC tar of Android 5-6 Samsung firmware (multi-CSC, \"CSC_OJK_...tar.md5\") has no
 * csc.rfs. It holds cache.img.ext4 (Android sparse ext4) whose recovery/sec_csc.zip is the CSC update package (system/csc/customer.xml,
 * sales_code.dat, <CODE>/system/csc/..., plus VODB, sipdb, CSCVersion.txt and SW_Configuration.xml), and hidden.img.ext4 (preload apps; opened too, in case a package keeps CSC files there). The importer
 * skipped both images by name, so no CSC reached /system/csc and the guest fell back to the empty stub (no DefLanguage, no sales code).
 */
internal object CscPackage {
    // sanity limits against a corrupt or hostile archive (files go to disk, not to memory)
    private const val MAX_FILE = 1L shl 30
    private const val MAX_TOTAL = 4L shl 30
    private const val MAX_FILES = 20000
    private const val MAX_NESTED = 160L shl 20

    private val CONTAINER_EXT = Regex("(?i).*\\.(rfs|img|zip|tar|md5|bin|ext4|gz|xz|bz2|tgz|7z)$")
    private val CSC_WORD = Regex("(?i)(^|[^a-z])csc([^a-z]|$)")
    private val SAFE_NAME = Regex("[A-Za-z0-9._+-]+")
    /** cache.img.ext4 (recovery/sec_csc.zip) and hidden.img.ext4 (preload / HIDDEN_CSC): the volumes an Odin CSC tar of Android 5-6 carries. */
    private val CACHE_IMAGE = Regex("(?i)(cache|hidden)\\.(img(\\.ext4)?|ext4)")
    /** First folders of system/ in an update zip that are never taken: code, the firmware's own etc and its build.prop. */
    private val SYSTEM_EXCLUDED = setOf("app", "priv-app", "lib", "lib64", "framework", "bin", "xbin", "vendor", "etc", "build.prop")
    private val KNOWN = setOf("customer.xml", "others.xml", "sales_code.dat", "contents.db", "isnew_csc.txt", "feature.xml")

    /** A package or image whose file name says CSC ("GT-I5500-CSC-SERJJ2.tar.md5", "csc.rfs", "CSC_SER.zip"). */
    fun isCscContainer(base: String) = CONTAINER_EXT.matches(base) && CSC_WORD.containsMatchIn(base)

    /** "system/csc/customer.xml", "csc/customer.xml" or a bare "customer.xml" -> "system/csc/customer.xml"; anything else null. */
    fun target(path: String): String? {
        val parts = path.replace('\\', '/').split('/').filter { it.isNotEmpty() && it != "." }
        if (parts.isEmpty() || parts.any { it == ".." || !SAFE_NAME.matches(it) }) return null
        val i = parts.indexOfFirst { it.equals("csc", true) }
        val rest = when {
            i == 0 || (i == 1 && parts[0].equals("system", true)) -> parts.drop(i + 1)
            parts.size == 1 && parts[0].lowercase() in KNOWN -> parts
            else -> return null
        }
        if (rest.isEmpty()) return null
        val fixed = rest.dropLast(1) + rest.last().let { if (it.lowercase() in KNOWN) it.lowercase() else it }
        return "system/csc/" + fixed.joinToString("/")
    }

    /**
     * Other data of a CSC update zip that lands on /system: "system/VODB/...", "system/sipdb/...", "system/CSCVersion.txt".
     * Same path under system/; null for system/csc (see [target]), for the folders in [SYSTEM_EXCLUDED] and for anything unsafe.
     */
    fun systemExtra(path: String): String? {
        val parts = path.replace('\\', '/').split('/').filter { it.isNotEmpty() && it != "." }
        if (parts.size < 2 || !parts[0].equals("system", true) || parts.any { it == ".." || !SAFE_NAME.matches(it) }) return null
        if (parts[1].equals("csc", true) || parts[1].lowercase() in SYSTEM_EXCLUDED) return null
        return parts.joinToString("/")
    }

    /**
     * The CSC files of [input] as target path -> file. [scratch] receives temporary copies (and these files) that the caller deletes.
     * Fails when nothing that looks like CSC data (customer.xml or sales_code.dat) is found.
     */
    fun read(input: InputStream, name: String, scratch: File): Map<String, File> {
        val sink = Sink(Files.createTempDirectory(scratch.toPath(), "csc-out-").toFile())
        collect(input, name, scratch, 0, sink)
        require(sink.files.keys.any { it.endsWith("/customer.xml") || it.endsWith("/sales_code.dat") }) {
            "No CSC data (customer.xml, sales_code.dat) found in this file"
        }
        return sink.files
    }

    private class Sink(private val dir: File) {
        val files = LinkedHashMap<String, File>()
        private var total = 0L
        private var n = 0

        fun put(key: String, s: InputStream) = putWith(key) { out -> s.copyTo(out, 1 shl 16) }

        /** Lets [write] fill a new file of the output folder; a later file of the same name replaces the earlier one. */
        fun putWith(key: String, write: (java.io.OutputStream) -> Unit) {
            check(files.size < MAX_FILES) { "CSC package has too many files" }
            val f = File(dir, "f${n++}")
            var size = 0L
            f.outputStream().buffered(1 shl 16).use { o ->
                write(object : java.io.OutputStream() {
                    private fun add(k: Int) {
                        size += k
                        if (size > MAX_FILE || total + size > MAX_TOTAL) throw IOException("CSC package is too large")
                    }
                    override fun write(b: Int) { add(1); o.write(b) }
                    override fun write(b: ByteArray, off: Int, len: Int) { add(len); o.write(b, off, len) }
                })
            }
            total += size
            files.put(key, f)?.let { total -= it.length(); it.delete() }
        }
    }

    private class NoClose(s: InputStream) : FilterInputStream(s) { override fun close() {} }

    private fun collect(input: InputStream, name: String, scratch: File, depth: Int, sink: Sink) {
        require(depth <= 5) { "Too many nested archives" }
        val src = input.buffered(65536)
        src.mark(2048)
        val head = ByteArray(2048)
        var count = 0
        while (count < head.size) { val n = src.read(head, count, head.size - count); if (n < 0) break; count += n }
        src.reset()
        val h = head.copyOf(minOf(count, 512))
        // sparse image magic 0xED26FF3A (little endian), or the ext2/3/4 superblock magic 0xEF53 at 1024 + 0x38
        val sparseImg = count >= 4 && h[0] == 0x3A.toByte() && h[1] == 0xFF.toByte() && h[2] == 0x26.toByte() && h[3] == 0xED.toByte()
        val extImg = count >= 1082 && head[1080] == 0x53.toByte() && head[1081] == 0xEF.toByte()
        fun magic(offset: Int, value: String) = h.size >= offset + value.length &&
            String(h, offset, value.length, Charsets.ISO_8859_1) == value
        val lower = name.lowercase()
        if (magic(0, "PK\u0003\u0004")) {
            ZipArchiveInputStream(src).use { zip ->
                while (true) {
                    val e = zip.nextZipEntry ?: break
                    if (e.isDirectory) continue
                    val t = target(e.name) ?: systemExtra(e.name)
                    if (t != null) sink.put(t, NoClose(zip))
                    else if (isCscContainer(e.name.substringAfterLast('/'))) collect(NoClose(zip), e.name.substringAfterLast('/'), scratch, depth + 1, sink)
                }
            }
            return
        }
        val compressed = runCatching { CompressorStreamFactory.detect(src) }.getOrNull()
        if (compressed != null) {
            ArcStreams.byName(compressed, src).use {
                collect(it, lower.substringBeforeLast('.', lower), scratch, depth + 1, sink)
            }
            return
        }
        if (magic(257, "ustar") || lower.endsWith(".tar") || lower.endsWith(".tar.md5")) {
            TarArchiveInputStream(src).use { tar ->
                while (true) {
                    val e = tar.nextTarEntry ?: break
                    if (!e.isFile) continue
                    val base = PartitionNames.stripOdinMd5(e.name.substringAfterLast('/'))
                    val t = target(e.name)
                    if (t != null) sink.put(t, NoClose(tar))
                    // a CSC tar of the first Samsung Androids names its volume cache.rfs, with nothing about CSC in the name
                    else if (isCscContainer(base) || base.endsWith(".rfs", true) || CACHE_IMAGE.matches(base)) collect(NoClose(tar), base, scratch, depth + 1, sink)
                }
            }
            return
        }
        if (sparseImg || extImg) {
            val img = Files.createTempFile(scratch.toPath(), "csc-e-", ".img").toFile()
            try {
                img.outputStream().use { src.copyTo(it, 1 shl 16) }
                FileChannel.open(img.toPath(), StandardOpenOption.READ).use { ch ->
                    val raw = ChannelSource(ch)
                    val fs: RandomSource = if (SparseSource.probe(raw)) SparseSource(listOf(raw)) else raw
                    if (!Ext4Reader.probe(fs)) throw IOException("Not an ext4 volume")
                    readExt4(Ext4Reader(fs), scratch, depth, sink)
                }
            } finally { img.delete() }
            return
        }
        // Samsung XSR raw flash dump (cache.rfs of the I5700 Spica and its generation): the FAT volume is inside it
        val xsr = app.aemu.importer.tools.FirmwareToolset.isXsrDump(h)
        if (xsr || FatReader.probe(h)) {
            var img = Files.createTempFile(scratch.toPath(), "csc-", ".img").toFile()
            var flat: File? = null
            try {
                img.outputStream().use { src.copyTo(it, 1 shl 16) }
                if (xsr) {
                    flat = app.aemu.importer.tools.FirmwareToolset.unwrapXsr(img, scratch) { }
                    img.delete(); img = flat
                }
                val fat = FatReader.open(img) ?: throw IOException("Not a FAT volume")
                fat.use {
                    for (e in it.files()) {
                        val base = e.path.substringAfterLast('/')
                        val t = target(e.path)
                        if (t != null && e.size <= MAX_FILE) {
                            sink.putWith(t) { out -> it.copy(e, out, MAX_FILE) }
                        } else if (isCscContainer(base) && e.size in 1..MAX_NESTED) {
                            val nested = Files.createTempFile(scratch.toPath(), "csc-n-", ".bin").toFile()
                            try {
                                nested.outputStream().use { o -> it.copy(e, o) }
                                nested.inputStream().use { s -> collect(s, base, scratch, depth + 1, sink) }
                            } finally { nested.delete() }
                        }
                    }
                }
            } finally { img.delete(); flat?.delete() }
            return
        }
        throw IOException("Not a CSC package")
    }

    /** The files of an ext4 volume: CSC data directly, or a CSC package (recovery/sec_csc.zip) that is unpacked through a temp file. */
    private fun readExt4(fs: Ext4Reader, scratch: File, depth: Int, sink: Sink) {
        val nested = ArrayList<Pair<String, Ext4Reader.Node>>()
        fs.walk { path, node ->
            if (!node.isFile) return@walk
            val base = path.substringAfterLast('/')
            val t = target(path)
            if (t != null && node.size <= MAX_FILE) sink.putWith(t) { out -> fs.copy(node, out) }
            else if (isCscContainer(base) && node.size in 1..MAX_NESTED) nested.add(path to node)
        }
        for ((path, node) in nested) {
            val tmp = Files.createTempFile(scratch.toPath(), "csc-n-", ".bin").toFile()
            try {
                tmp.outputStream().use { fs.copy(node, it) }
                tmp.inputStream().use { collect(it, path.substringAfterLast('/'), scratch, depth + 1, sink) }
            } finally { tmp.delete() }
        }
    }
}
