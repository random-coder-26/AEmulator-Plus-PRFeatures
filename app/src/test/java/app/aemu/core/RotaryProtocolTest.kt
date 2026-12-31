package app.aemu.core

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertEquals
import org.junit.Test

/** Added for AEmulator Plus, 2026-12-29: the bezel of a Tizen watch ([RotaryProtocol]). */
class RotaryProtocolTest {
    private fun records(a: ByteArray): List<Triple<Int, Int, Int>> {
        val b = ByteBuffer.wrap(a).order(ByteOrder.LITTLE_ENDIAN)
        return List(a.size / 16) { b.int; b.int; Triple(b.short.toInt(), b.short.toInt(), b.int) }
    }

    @Test fun oneClockwiseDetentIsAWheelStepAndASync() {
        assertEquals(listOf(Triple(2, 8, RotaryProtocol.CLOCKWISE), Triple(0, 0, 0)), records(RotaryProtocol().frame(1, 5_000_000_123L)))
    }

    @Test fun counterClockwiseIsTheOtherSign() {
        val r = records(RotaryProtocol().frame(-2, 0L))
        assertEquals(4, r.size)
        assertEquals(Triple(2, 8, -RotaryProtocol.CLOCKWISE), r[0])
        assertEquals(Triple(2, 8, -RotaryProtocol.CLOCKWISE), r[2])
    }

    @Test fun noClicksNoEvents() = assertEquals(0, RotaryProtocol().frame(0, 1L).size)

    @Test fun theBezelButtonsAreNotLinuxKeys() {
        assertEquals(NavButton.BEZEL_CW, NavControls.parse("back,bezel_cw").last())
        assertEquals(InputService.KEY_BEZEL_CCW, NavButton.BEZEL_CCW.scanCode)
    }
}
