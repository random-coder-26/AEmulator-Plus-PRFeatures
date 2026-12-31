package app.aemu.core

import org.junit.Assert.*
import org.junit.Test
import java.io.File

class AudioHalAbiTest {
    private fun fixture(): ByteArray = ByteArray(256).apply {
        byteArrayOf(0x7f, 69, 76, 70, 1, 1).copyInto(this)
        this[18] = 40
        "AudioStreamOutSink".toByteArray().copyInto(this, 64)
        byteArrayOf(0x13, 0xb5.toByte(), 0x0c, 0x46, 0x80.toByte(), 0x69,
            0x83.toByte(), 0x6e, 0x13, 0xb9.toByte(), 0x6f, 0xf0.toByte(), 0x25, 0x00).copyInto(this, 128)
    }
    /** LG-D722 5.0.1: the same +0x68 reader behind a different function prologue (only the reader itself is checked). */
    private fun fixtureOtherPrologue(): ByteArray = fixture().apply {
        byteArrayOf(0x2d, 0xe9.toByte(), 0xf0.toByte(), 0x41, 0x0c, 0x46).copyInto(this, 128)
    }
    @Test fun recognizesVerifiedThumbLayout() {
        assertTrue(AudioHalAbi.usesDirectTrackTail(fixture()))
        assertFalse(AudioHalAbi.usesDirectTrackTail(fixture().apply { this[134] = 0x03 })) // AOSP slot 0x60
        assertFalse(AudioHalAbi.usesDirectTrackTail(fixture().apply { this[64] = 0 }))
    }
    @Test fun recognizesReaderWithAnyPrologue() {
        assertTrue(AudioHalAbi.usesDirectTrackTail(fixtureOtherPrologue()))
        assertFalse(AudioHalAbi.usesDirectTrackTail(fixtureOtherPrologue().apply { this[134] = 0x03 })) // AOSP slot 0x60
        assertFalse(AudioHalAbi.usesDirectTrackTail(fixtureOtherPrologue().apply { this[138] = 0x24 })) // not mvn r0,#37
    }
    @Test fun rejectsWrongArchitectureAndTruncation() {
        assertFalse(AudioHalAbi.usesDirectTrackTail(byteArrayOf()))
        assertFalse(AudioHalAbi.usesDirectTrackTail(fixture().copyOf(135)))
        for (offset in listOf(0, 4, 5, 18, 19)) {
            assertFalse(AudioHalAbi.usesDirectTrackTail(fixture().apply { this[offset] = 2 }))
        }
    }
    @Test fun directTrackApiCoversKitKatThroughLollipop() {
        for (api in 19..22) assertTrue(api.toString(), AudioHalAbi.directTrackApi(api))
        for (api in listOf(0, 16, 18, 23, 29)) assertFalse(api.toString(), AudioHalAbi.directTrackApi(api))
    }

    // Added for AEmulator Plus (2026-12-27): the FM-volume HAL builds the 'HWDT' tag in r7 before "mov.w ip,#0x200", the AOSP HAL in r2 after it.
    private fun shippedHal(name: String): ByteArray? =
        listOf("src/main/assets/engines/kk/$name", "app/src/main/assets/engines/kk/$name").map(::File).firstOrNull { it.isFile }?.readBytes()

    private fun versionImm8(elf: ByteArray): Int {
        val at = (0..elf.size - 4).first { elf[it] == 0x4f.toByte() && elf[it + 1] == 0xf4.toByte() && elf[it + 3] == 0x7c.toByte() }
        return elf[at + 2].toInt() and 0xff
    }

    @Test fun fmVolumeHalGetsDeviceVersion1() {
        val hal = shippedHal("audio.primary.fmvol.so") ?: return
        assertEquals(0x00, versionImm8(hal))                                   // shipped as 0x200
        val patched = AudioHalAbi.withDeviceVersion(hal, 0x0100)
        assertNotNull(patched)
        assertEquals(0x80, versionImm8(patched!!))                             // mov.w ip,#0x100
        assertEquals(hal.size, patched.size)
        assertEquals(1, hal.indices.count { hal[it] != patched[it] })          // one byte changed
    }

    @Test fun aospHalStillPatches() {
        val hal = shippedHal("audio.primary.aosp.so") ?: return
        assertEquals(0x80, versionImm8(AudioHalAbi.withDeviceVersion(hal, 0x0100)!!))
    }

    @Test fun versionPatchRefusesUnknownHal() {
        assertNull(AudioHalAbi.withDeviceVersion(ByteArray(256), 0x0100))
        assertNull(AudioHalAbi.withDeviceVersion(shippedHal("audio.primary.ics.so") ?: return, 0x0100))
    }
}
