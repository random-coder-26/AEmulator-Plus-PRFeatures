// Added for AEmulator Plus (2026-12-26): SK-S170 "K4" download packages (*.skw).
package app.aemu.importer

import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * `.skw` download package of the K4 board (seen: Fly IQ285, `IQ285_SW_SW06_FLY_2012_02_23.skw`).
 * All integers are little endian.
 *
 *   +0x58  16 bytes  package signature
 *   +0x68  u32       size of a table record (32)
 *   +0x6C  u32       table offset (0x74)
 *   +0x70  u32       offset of the first payload (= end of the table)
 *   record +0x00 char[16] partition name, +0x10 u32 type, +0x14 u32 (unused here),
 *          +0x18 u32 payload offset (absolute), +0x1C u32 payload size (may be 0)
 *
 * The payloads are raw partition images (SYSTEM is ext4, BOOT / RECOVERY are Android boot images).
 */
internal object SkwPackage {
    private const val SIGNATURE_AT = 0x58
    private const val FIELDS_AT = 0x68
    private const val RECORD = 32
    private const val NAME = 16
    private const val MAX_ENTRIES = 128
    private const val HEADER = 0x74

    private val SIGNATURE = intArrayOf(
        0x0a, 0x0d, 0x2e, 0x29, 0xa3, 0x20, 0xda, 0xba, 0xd7, 0x54, 0xd4, 0x9f, 0xce, 0xc1, 0xc3, 0x6e,
    ).map { it.toByte() }.toByteArray()

    class Entry(val name: String, val offset: Long, val size: Long)

    fun probe(h: ByteArray): Boolean {
        if (h.size < HEADER) return false
        if (SIGNATURE.indices.any { h[SIGNATURE_AT + it] != SIGNATURE[it] }) return false
        val b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN)
        val table = b.getInt(FIELDS_AT + 4)
        val data = b.getInt(FIELDS_AT + 8)
        return b.getInt(FIELDS_AT) == RECORD && table == HEADER &&
            data > table && (data - table) % RECORD == 0 && (data - table) / RECORD <= MAX_ENTRIES
    }

    /** All records in table order. A payload that reaches beyond the end of the file means a truncated download. */
    fun entries(src: RandomSource): List<Entry> {
        val head = ByteArray(HEADER)
        if (src.size < HEADER) throw IOException("SKW package: file too small")
        src.read(0, ByteBuffer.wrap(head))
        if (!probe(head)) throw IOException("SKW package: bad header")
        val data = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN).getInt(FIELDS_AT + 8)
        if (data > src.size) throw IOException("SKW package: truncated partition table")
        val table = ByteBuffer.allocate(data - HEADER).order(ByteOrder.LITTLE_ENDIAN)
        src.read(HEADER.toLong(), table)
        return (0 until table.capacity() / RECORD).map { i ->
            val at = i * RECORD
            val raw = table.array().copyOfRange(at, at + NAME)
            val name = String(raw, Charsets.US_ASCII).substringBefore('\u0000')
            val offset = table.getInt(at + 0x18).toLong() and 0xffffffffL
            val size = table.getInt(at + 0x1c).toLong() and 0xffffffffL
            if (size > 0 && (offset < data || offset + size > src.size))
                throw IOException("SKW package: truncated file ($name needs ${offset + size} bytes, file has ${src.size})")
            Entry(name, offset, size)
        }
    }
}
