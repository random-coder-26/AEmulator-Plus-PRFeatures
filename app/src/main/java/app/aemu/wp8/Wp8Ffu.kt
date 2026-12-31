package app.aemu.wp8

import java.io.DataInputStream
import java.io.File
import java.io.InputStream
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest

/** Streaming full-store FFU v1, 128 KiB chunks. Checks integrity, not signer identity. */
object Wp8Ffu {
    private const val BLOCK = 131072

    fun extract(source: InputStream, target: File, progress: (Int) -> Unit = {}) {
        val input = DataInputStream(source.buffered(BLOCK))
        val data = ByteArray(BLOCK)
        val buffer = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        fun magic(value: String) = require(String(data, 4, 12, Charsets.US_ASCII) == value)
        input.readFully(data)
        magic("SignedImage ")
        require(buffer.getInt(0) == 32 && buffer.getInt(16) == 128 && buffer.getInt(20) == 0x800c)
        val catalog = buffer.getInt(24)
        val hashSize = buffer.getInt(28)
        require(catalog in 0..(BLOCK - 32) && hashSize in 32..(16 shl 20) && hashSize % 32 == 0)
        val hashes = ByteArray(hashSize)
        val first = minOf(hashSize, BLOCK - 32 - catalog)
        data.copyInto(hashes, 0, 32 + catalog, 32 + catalog + first)
        var copied = first
        while (copied < hashSize) {
            input.readFully(data)
            val n = minOf(BLOCK, hashSize - copied)
            data.copyInto(hashes, copied, 0, n)
            copied += n
        }
        val digest = MessageDigest.getInstance("SHA-256")
        var cursor = 0
        fun chunk() {
            if (Thread.currentThread().isInterrupted) throw java.io.InterruptedIOException("Import cancelled")
            input.readFully(data)
            val actual = digest.digest(data)
            require(cursor + 32 <= hashSize && actual.indices.all { actual[it] == hashes[cursor + it] }) {
                "Corrupt FFU chunk ${cursor / 32}"
            }
            cursor += 32
        }
        chunk()
        magic("ImageFlash  ")
        val length = buffer.getInt(16)
        require(buffer.getInt(0) == 24 && buffer.getInt(20) == 128 && length in 1..(16 shl 20)) {
            "Unsupported FFU image header"
        }
        // Image manifest and store tables may each cross several authenticated chunks.
        fun section(offset: Int, size: Int): ByteArray {
            val result = ByteArray(size)
            var pos = 0
            var start = offset
            while (pos < size) {
                if (start >= BLOCK) {
                    chunk()
                    start -= BLOCK
                    continue
                }
                val n = minOf(size - pos, BLOCK - start)
                data.copyInto(result, pos, start, start + n)
                pos += n
                start += n
            }
            return result
        }
        val manifest = String(section(24, length), Charsets.US_ASCII)
        fun field(name: String) = requireNotNull(Regex("(?mi)^$name\\s*=\\s*(\\d+)").find(manifest)
            ?.groupValues?.get(1)?.toLongOrNull()) { "Invalid FFU field $name" }
        val sectors = field("MinSectorCount")
        require(field("SectorSize") == 512L && sectors in 256L..268435456L && sectors % 256 == 0L)
        val size = sectors * 512
        chunk()
        require(buffer.getInt(0) == 0 && buffer.getShort(4).toInt() == 1 && buffer.getShort(8).toInt() == 2 &&
            buffer.getInt(204) == BLOCK) { "Unsupported FFU store" }
        val count = buffer.getInt(208)
        val bytes = buffer.getInt(212)
        require(count in 1..524288 && bytes in 16..(16 shl 20))
        val platform = String(data, 12, 192, Charsets.US_ASCII).substringBefore('\u0000')
        require(platform.equals("Nokia.MSM8960.P4301_ATT", true)) {
            "This runner supports the Lumia 920 RM820 retail FFU. Found $platform"
        }
        val validation = buffer.getInt(220)
        require(validation in 0..(16 shl 20)) { "Invalid FFU validation table" }
        val table = ByteBuffer.wrap(section(248 + validation, bytes)).order(ByteOrder.LITTLE_ENDIAN)
        require(cursor + count * 32 == hashSize) { "FFU payload length mismatch" }
        // Validate all destinations before allocating the disk. A single chunk can have multiple copies.
        val touched = java.util.BitSet()
        repeat(count) {
            require(table.remaining() >= 8) { "Truncated FFU descriptor" }
            val copies = table.int
            require(copies in 1..256 && table.int == 1 && table.remaining() >= copies * 8) { "Invalid FFU descriptor" }
            repeat(copies) {
                val method = table.int
                val index = table.int
                require(method == 0 || method == 2) { "Invalid FFU location" }
                require(index.toLong() in 0 until size / BLOCK) { "FFU block outside disk" }
                touched.set(if (method == 0) index else (size / BLOCK).toInt() - 1 - index)
            }
        }
        require(!table.hasRemaining()) { "FFU descriptor length mismatch" }
        table.rewind()
        val free = target.absoluteFile.parentFile!!.usableSpace
        val needed = touched.cardinality().toLong() * BLOCK + (32L shl 20)
        if (needed > free) throw java.io.IOException("Not enough space: need ${needed shr 20} MB, ${free shr 20} MB free")
        require(target.createNewFile()) { "Destination exists" }
        try {
            RandomAccessFile(target, "rw").use { out ->
                out.setLength(size)
                var last = -1
                repeat(count) { i ->
                    require(!Thread.currentThread().isInterrupted) { "Import cancelled" }
                    val copies = table.int
                    require(copies in 1..256 && table.int == 1)
                    chunk()
                    repeat(copies) {
                        val method = table.int
                        val index = table.int.toLong()
                        require(index in 0 until size / BLOCK)
                        val offset = when (method) {
                            0 -> index * BLOCK
                            2 -> size - (index + 1) * BLOCK
                            else -> error("Invalid FFU location")
                        }
                        out.seek(offset)
                        out.write(data)
                    }
                    val percent = (i + 1) * 100 / count
                    if (percent != last) progress(percent)
                    last = percent
                }
                require(!table.hasRemaining() && input.read() == -1)
                for (offset in listOf(512L, size - 512)) {
                    out.seek(offset)
                    require(out.readLong() == 0x4546492050415254L) { "Missing GPT" }
                }
                fun sector(index: Long): ByteBuffer {
                    require(index in 0 until sectors) { "Invalid GPT sector" }
                    out.seek(index * 512)
                    return ByteBuffer.wrap(ByteArray(512).also(out::readFully)).order(ByteOrder.LITTLE_ENDIAN)
                }
                val gpt = sector(1)
                val entries = gpt.getInt(80)
                val start = gpt.getLong(72)
                require(entries in 1..4096 && start in 2L..4095L && gpt.getInt(84) == 128) { "Unsupported GPT" }
                var main = false
                var writable = false
                repeat(entries) { i ->
                    val row = sector(start + i / 4)
                    val off = (i % 4) * 128
                    val name = String(row.array(), off + 56, 72, Charsets.UTF_16LE).substringBefore('\u0000')
                    if (name.equals("MainOS", true) || name.equals("Data", true)) {
                        val firstSector = row.getLong(off + 32)
                        val lastSector = row.getLong(off + 40)
                        require(firstSector in 1..lastSector && lastSector < sectors) { "Invalid $name partition" }
                        if (name.equals("Data", true)) writable = true else {
                            val boot = sector(firstSector)
                            require(String(boot.array(), 3, 8, Charsets.US_ASCII) == "NTFS    " &&
                                boot.getShort(11).toInt() == 512 && boot.get(13).toInt() != 0 &&
                                boot.get(64).toInt() == -10) { "Unsupported MainOS NTFS layout" }
                            main = true
                        }
                    }
                }
                require(main && writable) { "Missing MainOS or Data partition" }
                out.fd.sync()
            }
        } catch (e: Throwable) {
            target.delete()
            throw e
        }
    }
}
