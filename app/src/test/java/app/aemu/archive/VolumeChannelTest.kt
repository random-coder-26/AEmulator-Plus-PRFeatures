package app.aemu.archive

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.channels.Channels
import java.nio.channels.FileChannel
import java.nio.channels.NonWritableChannelException
import java.nio.file.Files
import java.nio.file.StandardOpenOption
import java.util.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** The volumes of a split archive read in place as one file (low-space imports). */
class VolumeChannelTest {
    private val sizes = intArrayOf(1000, 0, 4096, 1, 777, 0)
    private val all = ByteArray(sizes.sum()).also { Random(1).nextBytes(it) }

    private fun channels(): List<FileChannel> {
        var at = 0
        return sizes.map { n ->
            val f = Files.createTempFile("vol", ".bin")
            f.toFile().deleteOnExit()
            Files.write(f, all.copyOfRange(at, at + n))
            at += n
            FileChannel.open(f, StandardOpenOption.READ)
        }
    }

    @Test fun positionalReadsMatchTheJoinedFile() {
        val rnd = Random(7)
        VolumeChannel(channels()).use { v ->
            assertEquals(all.size.toLong(), v.size())
            repeat(1000) {
                val pos = rnd.nextInt(all.size + 10)
                val b = ByteBuffer.allocate(1 + rnd.nextInt(3000))
                val n = v.read(b, pos.toLong())
                if (pos >= all.size) assertEquals(-1, n)
                else {
                    assertEquals(minOf(b.capacity(), all.size - pos), n)
                    assertArrayEquals(all.copyOfRange(pos, pos + n), b.array().copyOf(n))
                }
            }
        }
    }

    @Test fun sequentialReadsCrossVolumesAndStopAtTheEnd() {
        VolumeChannel(channels()).use { v ->
            v.position(990)
            val b = ByteBuffer.allocate(30)
            assertEquals(30, v.read(b))
            assertEquals(1020L, v.position())
            assertArrayEquals(all.copyOfRange(990, 1020), b.array())
            v.position(all.size.toLong())
            assertEquals(-1, v.read(ByteBuffer.allocate(4)))
        }
    }

    @Test fun transferToAndReadOnly() {
        VolumeChannel(channels()).use { v ->
            val out = ByteArrayOutputStream()
            assertEquals((all.size - 5).toLong(), v.transferTo(5, 100_000, Channels.newChannel(out)))
            assertArrayEquals(all.copyOfRange(5, all.size), out.toByteArray())
            assertTrue(runCatching { v.write(ByteBuffer.allocate(1)) }.exceptionOrNull() is NonWritableChannelException)
        }
    }

    @Test fun closingLeavesTheVolumesOpen() {
        val ch = channels()
        VolumeChannel(ch).close()
        assertTrue(ch.all { it.isOpen })
        ch.forEach { it.close() }
    }
}
