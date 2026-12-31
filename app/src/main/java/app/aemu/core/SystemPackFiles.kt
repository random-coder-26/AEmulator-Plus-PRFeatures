/* AEmulator Plus, 2026-12-26: test feature, compressed system files. GPL-3.0; see LICENSE. */
package app.aemu.core

import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.ATOMIC_MOVE

/**
 * Compresses files of a stopped VM's system folders into <vm>/pack/<inode>.z and empties the originals in place
 * (same inode, size and time, so stat and guest ownership stay right). A file is filled when the guest opens it
 * (native/guest64/zpack.c, in the 64-bit runners and in libqemu_aemuplus_*); [reclaim] empties it again once the VM
 * is off.
 * Caller holds the storage lease. No Android classes here, so it runs on a plain JVM.
 */
internal class SystemPackFiles(
    private val dir: File,
    private val codec: Codec,
    private val host: Host,
    private val minSize: Long = 64L shl 10,
) {
    interface Codec {
        fun compress(out: OutputStream): OutputStream
        fun decompress(input: InputStream): InputStream
    }
    interface Host {
        /** inode number */
        fun inode(f: File): Long
        fun mode(f: File): Int
        fun chmod(f: File, mode: Int)
        fun freeBytes(f: File): Long
    }
    data class Result(val files: Int, val originalBytes: Long, val packedBytes: Long, val onDemandBytes: Long)
    private class Entry(val id: String, val size: Long, val mtime: Long, val mode: Int, val path: String)

    private val root = File(dir, "root")
    private val pack = File(dir, "pack")

    val isPacked get() = pack.isDirectory

    private fun blob(id: String, ext: String) = File(pack, "$id.$ext")

    private fun entries(): List<Entry> = pack.listFiles().orEmpty().filter { it.name.endsWith(".m") }.mapNotNull { m ->
        val p = m.readText().split(' ', limit = 4)
        if (p.size != 4) null else Entry(m.name.removeSuffix(".m"), p[0].toLong(), p[1].toLong(), p[2].toInt(), p[3])
    }

    /** Needed before the guest starts: what the app's own boot preparation may read or patch. */
    private fun eager(path: String) = EAGER_SUFFIXES.any { path.endsWith(it) } || "/bin/" in path ||
        path.startsWith("system/framework/") || path.startsWith("system/system/framework/")

    private fun candidates(): List<File> {
        val base = root.canonicalFile
        val seen = HashSet<Long>()
        return FOLDERS.map { File(root, it) }.filter { it.isDirectory }.map { it.canonicalFile }
            // a folder link may point elsewhere in the VM, never outside it
            .filter { it.path.startsWith(base.path + File.separator) }
            .flatMap { top ->
                top.walkTopDown().onEnter { !Files.isSymbolicLink(it.toPath()) }.filter { f ->
                    Files.isRegularFile(f.toPath(), NOFOLLOW_LINKS) && f.length() >= minSize &&
                        // parked originals are read by boot preparation, except the APEX packages
                        (".aemu-parked" !in f.path || f.name.endsWith(".apex") || f.name.endsWith(".capex"))
                }.toList()
            }
            .filter { seen.add(host.inode(it)) }
    }

    private fun writeInPlace(f: File, mode: Int, block: () -> Unit) {
        val locked = mode and 128 == 0
        if (locked) host.chmod(f, mode or 128)
        try { block() } finally { if (locked) host.chmod(f, mode) }
    }

    private fun empty(f: File, e: Entry) {
        blob(e.id, "busy").createNewFile()
        blob(e.id, "ok").delete()
        writeInPlace(f, e.mode) { java.io.RandomAccessFile(f, "rw").use { it.setLength(0); it.setLength(e.size) } }
        check(f.setLastModified(e.mtime * 1000)) { "Cannot set the time of ${e.path}" }
        blob(e.id, "busy").delete()
    }

    private fun fill(f: File, e: Entry) {
        blob(e.id, "busy").createNewFile()
        writeInPlace(f, e.mode) {
            blob(e.id, "z").inputStream().use { raw ->
                codec.decompress(raw).use { z -> FileOutputStream(f).use { z.copyTo(it, 1 shl 16) } }
            }
        }
        check(f.length() == e.size) { "Damaged ${e.path}" }
        f.setLastModified(e.mtime * 1000)
        blob(e.id, "ok").createNewFile()
        blob(e.id, "busy").delete()
    }

    private fun forget(e: Entry) = listOf("m", "z", "ok", "busy").forEach { blob(e.id, it).delete() }

    /** The file of an entry, also after it was renamed; null when it is gone. */
    private fun locator(): (Entry) -> File? {
        val byInode by lazy {
            // Android can decode guest filenames containing modified UTF-8 NULs into
            // Java strings that cannot be converted to a Path. Do not descend into them.
            root.walkTopDown().onEnter { '\u0000' !in it.name && !Files.isSymbolicLink(it.toPath()) }
                .filter { '\u0000' !in it.name && Files.isRegularFile(it.toPath(), NOFOLLOW_LINKS) }.associateBy { host.inode(it).toString(16) }
        }
        return { e ->
            val f = File(root, e.path)
            if (f.isFile && host.inode(f).toString(16) == e.id) f else byInode[e.id]
        }
    }

    /** still what [pack] or a fill left: not rewritten by the guest or the app since */
    private fun untouched(f: File, e: Entry) = f.length() == e.size && f.lastModified() / 1000 == e.mtime

    fun pack(progress: (String) -> Unit = {}): Result {
        reclaim()
        check(pack.isDirectory || pack.mkdir()) { "Cannot create the pack folder" }
        val base = root.canonicalFile
        for (f in candidates()) {
            val id = host.inode(f).toString(16)
            if (blob(id, "m").exists()) continue
            progress(f.name)
            val size = f.length()
            val mode = host.mode(f)
            val tmp = blob(id, "tmp")
            try {
                val mtime = f.lastModified() / 1000
                check(f.setLastModified(mtime * 1000))
                FileOutputStream(tmp).use { raw ->
                    val z = codec.compress(raw)
                    f.inputStream().use { it.copyTo(z, 1 shl 16) }
                    z.close()
                }
                if (tmp.length() > size * 7 / 10) { tmp.delete(); continue }
                Files.move(tmp.toPath(), blob(id, "z").toPath(), ATOMIC_MOVE)
                val rel = f.relativeTo(base).path
                val e = Entry(id, size, mtime, mode, rel)
                // busy first: an interrupted emptying is then repaired from the blob
                blob(id, "busy").createNewFile()
                blob(id, "m").writeText("$size $mtime $mode $rel")
                empty(f, e)
            } catch (e: java.io.IOException) {
                tmp.delete()
                throw e
            }
        }
        val all = entries()
        return Result(all.size, all.sumOf { it.size }, all.sumOf { blob(it.id, "z").length() },
            all.filter { !eager(it.path) }.sumOf { it.size })
    }

    /** VM off: empties every filled file again. A file that was rewritten stays as it is and leaves the pack. */
    fun reclaim(stop: () -> Boolean = { false }) {
        if (!isPacked) return
        val find = locator()
        for (e in entries()) {
            // 2026-12-28: a machine is being started and wants the storage lease; every entry is independent, so stopping here is safe
            if (stop()) return
            val f = find(e)
            if (f == null) forget(e)
            else if (blob(e.id, "busy").exists()) empty(f, e)
            else if (!untouched(f, e)) forget(e)
            else if (blob(e.id, "ok").exists()) empty(f, e)
        }
    }

    private fun restore(list: List<Entry>, progress: (String) -> Unit) {
        val find = locator()
        val todo = list.mapNotNull { e ->
            val f = find(e) ?: return@mapNotNull null
            val pending = blob(e.id, "busy").exists() || (!blob(e.id, "ok").exists() && untouched(f, e))
            if (pending) f to e else null
        }
        val need = todo.sumOf { it.second.size }
        check(host.freeBytes(dir) >= need + (100L shl 20)) { "Not enough space: ${(need shr 20) + 100} MB needed" }
        for ((f, e) in todo) { progress(f.name); fill(f, e) }
    }

    /** Before the guest starts: fills the [eager] files; everything else waits for the guest to open it. */
    fun prepareBoot(progress: (String) -> Unit = {}) {
        if (!isPacked) return
        reclaim()
        restore(entries().filter { eager(it.path) }, progress)
    }

    /** Before a boot that reads the tree without the runner's help (recovery, charging): fills everything, but keeps the pack so [reclaim] empties it again. */
    fun prepareBootFull(progress: (String) -> Unit = {}) {
        if (!isPacked) return
        reclaim()
        restore(entries(), progress)
    }

    /** Full restore; the pack is removed. */
    fun unpack(progress: (String) -> Unit = {}) {
        if (!isPacked) return
        restore(entries(), progress)
        check(pack.deleteRecursively()) { "Cannot remove the pack folder" }
    }

    companion object {
        /** the app's boot preparation opens these itself (TreeFixer, ApexUnpacker), where nothing would fill them */
        private val EAGER_SUFFIXES = listOf(".so", ".jar", ".apk", ".apex", ".capex", ".odex", ".vdex", ".oat", ".art", ".zip")
        val FOLDERS = listOf("system", "apex", "vendor", "product", "cust", "csc", "oem", "system_ext", "odm", "etc", "vendor_dlkm")
    }
}
