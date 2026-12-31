/* Added for AEmulator Plus, 2026-12-26: Samsung 5.x firmware ships its apps' precompiled code as <name>.odex.xz.
 * GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicInteger

/**
 * The APKs of such firmware hold no classes.dex, and ART only looks for `<name>.odex`, so every `.odex.xz` is unpacked
 * next to itself. The original is then parked in system/.aemu-parked under its path with "#" for "/", where DeltaOta
 * looks for a file that is not in its place. A file that fails stays where it is for the next start.
 * No Android classes here, so it runs on a plain JVM.
 */
internal object OdexXz {
    private val PARTITIONS = listOf("system", "vendor", "system/vendor", "product", "system_ext", "odm", "oem")
    private val FOLDERS = listOf("app", "priv-app", "framework")
    private const val RESERVE = 64L shl 20
    private const val PARKED = "system/.aemu-parked"

    /** An .odex.xz to deal with: [odex] is what comes out of it; [park] is where [xz] goes, null if it is parked already. */
    class Item(val xz: File, val odex: File, val park: File?)

    /** Every .odex.xz still in the tree, and the parked ones that an update has changed since they were unpacked. */
    fun pending(root: File): List<Item> {
        val out = LinkedHashMap<String, Item>()
        val parked = File(root, PARKED)
        fun walk(d: File, depth: Int) {
            for (f in d.listFiles() ?: return) {
                if (Files.isSymbolicLink(f.toPath())) continue
                if (f.isDirectory) { if (depth < 4) walk(f, depth + 1); continue }
                if (!f.name.endsWith(".odex.xz")) continue
                // the guest knows the folder as "oat", also after TreeFixer.shelterOat has renamed it
                val path = f.relativeTo(root).invariantSeparatorsPath.replace("/.aemu-odex/", "/oat/")
                out[f.canonicalPath] = Item(f, File(f.path.removeSuffix(".xz")), File(parked, path.replace('/', '#')))
            }
        }
        for (p in PARTITIONS) for (d in FOLDERS) walk(File(root, "$p/$d"), 0)
        for (f in parked.listFiles().orEmpty()) {
            if (!f.isFile || !f.name.endsWith(".odex.xz")) continue
            val odex = File(root, f.name.removeSuffix(".xz").replace('#', '/'))
            // only a newer original: an .odex that is gone was removed on purpose (or with its app)
            if (odex.isFile && odex.lastModified() < f.lastModified()) out[f.canonicalPath] = Item(f, odex, null)
        }
        return out.values.toList()
    }

    /** [decode] turns the xz stream into the plain one. A file that fails is logged and left for the next start. */
    fun unpack(root: File, threads: Int, decode: (java.io.InputStream) -> java.io.InputStream, log: (String) -> Unit) {
        val files = pending(root)
        if (files.isEmpty()) return
        val done = AtomicInteger()
        val failed = AtomicInteger()
        val pool = Executors.newFixedThreadPool(threads.coerceIn(1, 8))
        try {
            files.map { item ->
                pool.submit {
                    runCatching { one(item, decode) }.onSuccess { done.incrementAndGet() }.onFailure {
                        if (failed.incrementAndGet() <= 3) log("odex: ${item.xz.name} not unpacked: ${it.message}")
                    }
                }
            }.forEach { it.get() }
        } finally { pool.shutdown() }
        log("odex: ${done.get()} compressed .odex.xz unpacked" + if (failed.get() > 0) ", ${failed.get()} FAILED (apps without them will crash)" else "")
    }

    private fun one(item: Item, decode: (java.io.InputStream) -> java.io.InputStream) {
        val xz = item.xz
        val odex = item.odex
        val dir = odex.parentFile ?: throw IOException("no folder")
        val part = File(dir, odex.name + ".part")
        dir.setWritable(true, true) // the folders of precompiled code are locked after an import
        // already unpacked (by an earlier version, which left the .xz beside it): only the .xz is left to park
        if (odex.length() > 0 && odex.lastModified() >= xz.lastModified()) return park(item)
        try {
            xz.inputStream().use { raw ->
                decode(raw).use { input ->
                    part.outputStream().use { out ->
                        val buffer = ByteArray(1 shl 18)
                        while (true) {
                            val n = input.read(buffer)
                            if (n < 0) break
                            if (dir.usableSpace < n + RESERVE) throw IOException("not enough free space")
                            out.write(buffer, 0, n)
                        }
                    }
                }
            }
            // the original is about to be moved away: what replaces it has to be an oat (ELF) file
            val magic = ByteArray(4)
            part.inputStream().use { it.read(magic) }
            if (!magic.contentEquals(byteArrayOf(0x7f, 'E'.code.toByte(), 'L'.code.toByte(), 'F'.code.toByte()))) throw IOException("not an oat file")
            part.setReadable(true, false)
            Files.move(part.toPath(), odex.toPath(), StandardCopyOption.REPLACE_EXISTING)
        } finally { part.delete() }
        park(item)
    }

    private fun park(item: Item) {
        val to = item.park ?: return
        item.xz.parentFile?.setWritable(true, true)
        to.parentFile?.mkdirs()
        Files.move(item.xz.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING)
    }
}
