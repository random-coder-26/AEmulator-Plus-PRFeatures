package app.aemu.core

import org.junit.Assert.*
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * GrallocProbe.windowSlotShift: Spreadtrum Mocor 2.3.5 (HTM GT-N9300) builds its ANativeWindow with one extra word in front of `flags`;
 * the constructor of its FramebufferNativeWindow stores common.version = 0x6c where AOSP before 4.2 stores 0x68 (the real libui:
 * `movs r1,#0x6c ... str r1,[r0,#4]` at the start of _ZN7android23FramebufferNativeWindowC2Ev, in Thumb).
 */
class WindowSlotShiftTest {
    private val ctor = "_ZN7android23FramebufferNativeWindowC2Ev"

    /** a minimal ELF32 ARM shared object whose .dynsym has [name] as a function at the start of [code] */
    private fun elf(code: ByteArray, thumb: Boolean, name: String = ctor): ByteArray {
        val codeOff = 0x40
        val strtab = byteArrayOf(0) + name.toByteArray(Charsets.US_ASCII) + byteArrayOf(0)
        val strOff = codeOff + ((code.size + 3) and 3.inv())
        val symOff = (strOff + strtab.size + 3) and 3.inv()
        val symSize = 32
        val shOff = symOff + symSize
        val total = shOff + 3 * 40
        val b = ByteBuffer.allocate(total).order(ByteOrder.LITTLE_ENDIAN)
        b.put(byteArrayOf(0x7f, 'E'.code.toByte(), 'L'.code.toByte(), 'F'.code.toByte(), 1, 1, 1)); b.position(16)
        b.putShort(3); b.putShort(40); b.putInt(1); b.putInt(0); b.putInt(52); b.putInt(shOff); b.putInt(0)
        b.putShort(52); b.putShort(32); b.putShort(1); b.putShort(40); b.putShort(3); b.putShort(0)
        // PT_LOAD over the whole file, vaddr = file offset
        b.position(52); b.putInt(1); b.putInt(0); b.putInt(0); b.putInt(0); b.putInt(total); b.putInt(total); b.putInt(5); b.putInt(4096)
        b.position(codeOff); b.put(code)
        b.position(strOff); b.put(strtab)
        b.position(symOff + 16)                                      // symbol 0 is the null symbol
        b.putInt(1); b.putInt(codeOff or (if (thumb) 1 else 0)); b.putInt(code.size); b.put(0x12); b.put(0); b.putShort(1)
        b.position(shOff + 40)                                       // section 1: .dynsym (type 11, link 2), section 2: .dynstr
        b.putInt(0); b.putInt(11); b.putInt(2); b.putInt(0); b.putInt(symOff); b.putInt(symSize); b.putInt(2); b.putInt(1); b.putInt(4); b.putInt(16)
        b.putInt(0); b.putInt(3); b.putInt(2); b.putInt(0); b.putInt(strOff); b.putInt(strtab.size); b.putInt(0); b.putInt(0); b.putInt(1); b.putInt(0)
        return b.array()
    }

    private fun thumb(vararg h: Int): ByteArray = ByteArray(h.size * 2).also { for ((i, v) in h.withIndex()) { it[2 * i] = v.toByte(); it[2 * i + 1] = (v shr 8).toByte() } }
    private fun arm(vararg w: Int): ByteArray = ByteArray(w.size * 4).also { for ((i, v) in w.withIndex()) for (k in 0..3) it[4 * i + k] = (v shr (8 * k)).toByte() }

    // push {r4,r5,r6,r7,lr}; movs r6,#0; mov r4,r0; str r2,[r0]; movs r1,#VERSION; movs r2,#0x10; str r1,[r0,#4]; str r6,[r0,#0x24]
    private fun mocorThumb(version: Int) = thumb(0xb5f0, 0x2600, 0x4604, 0x6002, 0x2100 or version, 0x2210, 0x6041, 0x6246)

    @Test fun mocorWindowIsFourBytesLate() {
        assertEquals(4, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6c), true), 10))
        assertEquals(4, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6c), true), 15))
    }

    @Test fun aospWindowBeforeFourTwoHasNoShift() {
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x68), true), 10))
    }

    @Test fun fourTwoAndLaterAreNeverShifted() {
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6c), true), 17))
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6c), true), 19))
    }

    @Test fun anImplausibleSizeIsNotTaken() {
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x90), true), 10))
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6d), true), 10))   // not a multiple of 4 away from 0x68
    }

    @Test fun aStrayZeroStoreBeforeTheVersionIsSkipped() {
        // movs r6,#0; str r6,[r7,#4]; then the real pair
        val code = thumb(0x2600, 0x607e, 0x2100 or 0x6c, 0x6041)
        assertEquals(4, GrallocProbe.windowSlotShift(elf(code, true), 10))
    }

    @Test fun armCodeIsReadToo() {
        // mov r1,#0x6c ; str r1,[r0,#4]
        assertEquals(4, GrallocProbe.windowSlotShift(elf(arm(0xe3a0106c.toInt(), 0xe5801004.toInt()), false), 10))
        assertEquals(0, GrallocProbe.windowSlotShift(elf(arm(0xe3a01068.toInt(), 0xe5801004.toInt()), false), 10))
    }

    @Test fun noConstructorMeansNoShift() {
        assertEquals(0, GrallocProbe.windowSlotShift(elf(mocorThumb(0x6c), true, "_ZN7android7SomethingElseEv"), 10))
        assertEquals(0, GrallocProbe.windowSlotShift(null, 10))
        assertEquals(0, GrallocProbe.windowSlotShift(ByteArray(0), 10))
    }
}
