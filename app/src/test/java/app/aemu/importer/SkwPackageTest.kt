package app.aemu.importer

import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.*
import org.junit.Test

class SkwPackageTest {
    private fun source(bytes: ByteArray) = object : RandomSource {
        override val size = bytes.size.toLong()
        override fun read(pos: Long, dst: ByteBuffer) {
            while (dst.hasRemaining()) {
                val i = pos + dst.position()
                dst.put(if (i < bytes.size) bytes[i.toInt()] else 0)
            }
        }
    }

    private fun sample(parts: List<Pair<String, ByteArray>>): ByteArray {
        val data = 0x74 + parts.size * 32
        val head = ByteBuffer.allocate(data).order(ByteOrder.LITTLE_ENDIAN)
        intArrayOf(0x0a, 0x0d, 0x2e, 0x29, 0xa3, 0x20, 0xda, 0xba, 0xd7, 0x54, 0xd4, 0x9f, 0xce, 0xc1, 0xc3, 0x6e)
            .forEachIndexed { i, v -> head.put(0x58 + i, v.toByte()) }
        head.putInt(0x68, 32).putInt(0x6c, 0x74).putInt(0x70, data)
        var offset = data
        parts.forEachIndexed { i, (name, bytes) ->
            val at = 0x74 + i * 32
            name.toByteArray().copyInto(head.array(), at)
            head.putInt(at + 0x18, offset).putInt(at + 0x1c, bytes.size)
            offset += bytes.size
        }
        return head.array() + parts.flatMap { it.second.asList() }.toByteArray()
    }

    private val image = sample(listOf("BOOT" to ByteArray(100) { 1 }, "ST1" to ByteArray(0), "SYSTEM" to ByteArray(300) { 2 }))

    @Test fun readsTheTable() {
        assertTrue(SkwPackage.probe(image))
        val e = SkwPackage.entries(source(image))
        assertEquals(listOf("BOOT", "ST1", "SYSTEM"), e.map { it.name })
        assertEquals(listOf(100L, 0L, 300L), e.map { it.size })
        assertEquals(image.size.toLong(), e.last().offset + e.last().size)
    }

    @Test fun rejectsOtherFiles() {
        assertFalse(SkwPackage.probe(ByteArray(0)))
        assertFalse(SkwPackage.probe(ByteArray(4096)))
        assertFalse(SkwPackage.probe(ByteArray(4096) { 0xff.toByte() }))
    }

    @Test(expected = IOException::class) fun refusesATruncatedFile() {
        SkwPackage.entries(source(image.copyOf(image.size - 1)))
    }
}
