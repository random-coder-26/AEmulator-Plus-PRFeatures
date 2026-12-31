package app.aemu.archive

import java.io.IOException
import java.util.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** Entry-by-entry reading of a forward-only archive reader, with nothing on disk (low-space imports). */
class LazyArchiveTest {
    private val data = Array(6) { i -> ByteArray(1000 + i * 100).also { Random(i.toLong()).nextBytes(it) } }

    private inner class Fake : SevenZReader {
        var idx = -1
        var off = 0
        var closed = false
        override fun entries() = data.mapIndexed { i, d -> SevenZReader.Entry("e$i", d.size.toLong(), false) }
        override fun nextEntry(): SevenZReader.Entry? {
            idx++
            if (idx >= data.size) { idx = data.size; return null }
            off = 0
            return entries()[idx]
        }
        override fun read(b: ByteArray, o: Int, l: Int): Int {
            if (idx < 0 || idx >= data.size) return -1
            val n = minOf(l, data[idx].size - off)
            if (n <= 0) return -1
            System.arraycopy(data[idx], off, b, o, n)
            off += n
            return n
        }
        override fun close() { closed = true }
    }

    private fun lazy(cancelled: () -> Boolean = { false }) =
        LazyArchive(Fake(), LazyArchive.Opener { Fake() }, LazyArchive.Cancel { cancelled() })

    @Test fun aForwardPassNeverReopens() {
        val la = lazy()
        for (i in intArrayOf(0, 2, 3, 5)) assertArrayEquals(data[i], la.open(i).readBytes())
        assertEquals(0, la.reopenCount())
    }

    @Test fun anEarlierOrRepeatedEntryReopensAndInvalidatesTheOldStream() {
        val la = lazy()
        la.open(0).readBytes()
        val stale = la.open(5)
        assertArrayEquals(data[0], la.open(0).readBytes())
        assertEquals(1, la.reopenCount())
        assertTrue(runCatching { stale.read() }.exceptionOrNull() is IOException)
        assertArrayEquals(data[0], la.open(0).readBytes())   // the same entry twice
        assertEquals(2, la.reopenCount())
    }

    @Test fun anUnreadRestOfAnEntryIsSkipped() {
        val la = lazy()
        la.open(2).read(ByteArray(10))
        assertArrayEquals(data[3], la.open(3).readBytes())
    }

    @Test fun aMissingEntryFailsAndTheNextRequestStillWorks() {
        val la = lazy()
        assertTrue(runCatching { la.open(9) }.exceptionOrNull() is IOException)
        assertArrayEquals(data[1], la.open(1).readBytes())
    }

    @Test fun cancelAndCloseStopIt() {
        var stop = false
        val la = lazy { stop }
        assertArrayEquals(data[0], la.open(0).readBytes())
        stop = true
        assertEquals("cancelled", runCatching { la.open(3) }.exceptionOrNull()?.message)
        stop = false
        la.close()
        assertTrue(runCatching { la.open(0) }.exceptionOrNull() is IOException)
    }

    @Test fun closingHelperClosesTheChannelToo() {
        var extra = false
        LazyArchive.closing(Fake(), java.io.Closeable { extra = true }).close()
        assertTrue(extra)
    }
}
