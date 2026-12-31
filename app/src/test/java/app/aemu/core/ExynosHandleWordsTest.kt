package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** The handle size Samsung's libgui wants (ExynosHandleProbe.handleWordsWanted); code as in the Galaxy Note9's 8.1 libgui at +0x49290 */
class ExynosHandleWordsTest {
    private fun code(vararg words: Long): ByteArray {
        val out = ByteArray(words.size * 4)
        words.forEachIndexed { i, w -> for (b in 0..3) out[i * 4 + b] = (w ushr (8 * b)).toByte() }
        return out
    }

    // ldp w8, w9, [x3, #4] ; add w8, w8, w9 ; cmp w8, #0x2f ; b.ne ; ldr w8, [x3, #0x18] ; mov w9, #0x1592 ; movk w9, #0x314, lsl #16
    private val note9 = code(0x2940a468, 0x0b090108, 0x7100bd1f, 0x540000c1, 0xb9401868, 0x5282b249, 0x72a06289)

    @Test fun readsTheNumberTheCodeComparesWith() {
        assertEquals(47, ExynosHandleProbe.handleWordsWanted(ByteArray(8) + note9 + ByteArray(8)))
    }

    @Test fun otherCodeHasNoAnswer() {
        assertNull(ExynosHandleProbe.handleWordsWanted(ByteArray(64)))
        // cmp without the ldp in front
        assertNull(ExynosHandleProbe.handleWordsWanted(code(0x7100bd1f, 0x54000001)))
        // the compare without the magic made behind it
        assertNull(ExynosHandleProbe.handleWordsWanted(code(0x2940a468, 0x0b090108, 0x7100bd1f, 0x540000c1)))
    }

    private val marker = byteArrayOf(0x41, 0x58, 0x45, 0x55, 0x53, 0x54, 0x49, 0x4e)

    @Test fun theLengthGoesIntoTheWrapperBehindItsMarker() {
        val wrapper = ByteArray(16) + marker + byteArrayOf(39, 0, 0, 0) + ByteArray(8)
        val patched = ExynosHandleProbe.withHandleWords(wrapper, 47)!!
        assertEquals(47, patched[24].toInt())
        assertEquals(39, wrapper[24].toInt())
        assertEquals(wrapper.size, patched.size)
    }

    @Test fun noMarkerOrAnImpossibleLengthChangesNothing() {
        assertNull(ExynosHandleProbe.withHandleWords(ByteArray(64), 47))
        assertNull(ExynosHandleProbe.withHandleWords(marker + ByteArray(8) + marker + ByteArray(8), 47))
        assertNull(ExynosHandleProbe.withHandleWords(marker + ByteArray(8), 12))
    }

    @Test fun twoDifferentNumbersAreNotRead() {
        val other = code(0x2940a468, 0x0b090108, 0x7100a11f, 0x540000c1, 0xb9401868, 0x5282b249, 0x72a06289)   // cmp w8, #0x28
        assertNull(ExynosHandleProbe.handleWordsWanted(note9 + other))
        assertEquals(47, ExynosHandleProbe.handleWordsWanted(note9 + note9))
    }
}
