package app.aemu.wp8

import java.io.*
import java.util.zip.GZIPInputStream
import java.util.zip.GZIPOutputStream

/** Local, user-selected backups of stopped NT phones. Only restore your own files. */
internal class Wp8Save(private val disk: File) {
    private val state = File(disk.path + ".wp8-state")
    private val overlaySize = 1154695168L // runner-v1 layout including header
    private val buffer = ByteArray(65536)
    private val zeros = ByteArray(buffer.size)
    private val format = "WP8-RM820-save-1"

    private fun checkImage(overlay: File) {
        check(overlay.length() == overlaySize) { "Wrong NT save version" }
        fun bytes(file: File, offset: Long, count: Int) = RandomAccessFile(file, "r").use {
            it.seek(offset)
            ByteArray(count).also(it::readFully)
        }
        check(bytes(overlay, 0, 12).contentEquals("WP8-RM820-v1".toByteArray()) &&
            bytes(overlay, 16, 16).contentEquals(bytes(disk, 568, 16))) { "Wrong phone image" }
    }

    private fun valid(name: String): Boolean {
        if (name == "overlay.bin") return true
        val parts = name.split('/')
        return name.length <= 4096 && parts.size <= 128 && parts.first() == "Data" &&
            parts.none { it.isEmpty() || it == "." || it == ".." || '\\' in it || '\u0000' in it }
    }

    fun export(output: OutputStream) {
        checkImage(File(state, "overlay.bin"))
        DataOutputStream(GZIPOutputStream(output.buffered())).use { dst ->
            dst.writeUTF(format)
            fun write(file: File) {
                check(file.canonicalFile == file.absoluteFile) { "Unexpected phone link" }
                val name = file.relativeTo(state).invariantSeparatorsPath
                check(valid(name))
                dst.writeUTF(name)
                if (file.isDirectory) {
                    dst.writeLong(-1L)
                    checkNotNull(file.listFiles()).forEach(::write)
                } else {
                    check(file.isFile)
                    val length = file.length()
                    dst.writeLong(length)
                    file.inputStream().use { check(it.copyTo(dst, buffer.size) == length) }
                }
            }
            write(File(state, "overlay.bin"))
            write(File(state, "Data"))
            dst.writeUTF("")
        }
    }

    fun restore(input: InputStream) {
        check(!state.exists() || state.list()?.all { it == "runner-v1" } == true) {
            "Reset the current phone before restoring"
        }
        val temp = File(disk.path + ".restore")
        check(!temp.exists() || temp.deleteRecursively())
        check(temp.mkdir())
        try {
            DataInputStream(GZIPInputStream(input.buffered())).use { src ->
                check(src.readUTF() == format) { "Wrong save format" }
                var available = 8L shl 30
                var entries = 0
                while (true) {
                    val name = src.readUTF()
                    if (name.isEmpty()) break
                    check(valid(name) && ++entries <= 100000)
                    val dest = File(temp, name)
                    check(dest.canonicalFile == dest.absoluteFile && !dest.exists())
                    val length = src.readLong()
                    if (length == -1L) {
                        check(dest.mkdir())
                        continue
                    }
                    check(length in 0..available)
                    available -= length
                    RandomAccessFile(dest, "rw").use { out ->
                        var left = length
                        while (left > 0) {
                            val n = minOf(left, buffer.size.toLong()).toInt()
                            src.readFully(buffer, 0, n)
                            // Keep untouched registry pages sparse.
                            if (n == buffer.size && buffer.contentEquals(zeros)) out.seek(out.filePointer + n)
                            else out.write(buffer, 0, n)
                            left -= n
                        }
                        out.setLength(length)
                    }
                }
                check(src.read() == -1) // verify gzip trailer before publishing
            }
            checkImage(File(temp, "overlay.bin"))
            check(File(temp, "Data").isDirectory && File(temp, "runner-v1").createNewFile())
            if (state.exists()) {
                File(state, "runner-v1").delete()
                check(state.delete())
            }
            check(temp.renameTo(state))
        } finally {
            if (temp.exists()) temp.deleteRecursively()
        }
    }
}
