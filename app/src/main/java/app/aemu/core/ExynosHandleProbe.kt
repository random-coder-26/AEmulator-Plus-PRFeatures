package app.aemu.core

import java.io.File

/**
 * Exynos libgui of Android 11 (Vivo V2047A): BufferQueueProducer::queueBuffer() compares numFds + numInts of the queued
 * buffer's handle with 83 and then loads from byte 0x130 of it, or of NULL (SIGSEGV at 0x130, SurfaceFlinger dies).
 * The library logs nothing about it, so the code itself is looked at.
 */
object ExynosHandleProbe {
    /** arm64 code holding `cmp wN, #0x53` followed within four instructions by `ldr xT, [xM, #0x130]` */
    fun wants83Words(code: ByteArray): Boolean {
        fun word(at: Int) = (code[at].toInt() and 0xff) or ((code[at + 1].toInt() and 0xff) shl 8) or
            ((code[at + 2].toInt() and 0xff) shl 16) or ((code[at + 3].toInt() and 0xff) shl 24)
        var at = 0
        while (at + 4 <= code.size) {
            if (word(at) and 0xFFFFFC1F.toInt() == 0x71014C1F) {
                var next = at + 4
                while (next <= at + 16 && next + 4 <= code.size) {
                    if (word(next) and 0xFFFFFC00.toInt() == 0xF9409800.toInt()) return true
                    next += 4
                }
            }
            at += 4
        }
        return false
    }

    fun wants83Words(libgui: File): Boolean = runCatching { wants83Words(libgui.readBytes()) }.getOrDefault(false)

    /**
     * Added for AEmulator Plus (2026-12-29). Samsung's libgui of 8.x checks a queued buffer's handle in
     * GLConsumer / queueBuffer with `ldp w8, w9, [x3, #4]; add w8, w8, w9; cmp w8, #N` (numFds + numInts) after the
     * version (12) and before the magic at byte 0x18. N is 39 for the Galaxy S7 and 47 (0x2f) for the Galaxy Note9
     * (SM-N960F 8.1, Exynos 9810); with another N the handle is refused ("invalid gralloc handle"), libgui writes through
     * the null pointer it gets and SurfaceFlinger dies on the first frame (SIGSEGV at 0x90).
     * The number the code compares with, or null when the code has no such comparison.
     */
    fun handleWordsWanted(code: ByteArray): Int? {
        fun word(at: Int) = (code[at].toInt() and 0xff) or ((code[at + 1].toInt() and 0xff) shl 8) or
            ((code[at + 2].toInt() and 0xff) shl 16) or ((code[at + 3].toInt() and 0xff) shl 24)
        val seen = HashSet<Int>()
        var at = 0
        while (at + 4 <= code.size) {
            val w = word(at)
            // ldp wA, wB, [xN, #4] (32-bit, signed offset, imm7 = 1)
            if (w and 0xFFC00000.toInt() == 0x29400000 && (w ushr 15) and 0x7f == 1) {
                var next = at + 4
                while (next <= at + 16 && next + 4 <= code.size) {
                    val n = word(next)
                    // cmp wN, #imm12 (SUBS wzr, wN, #imm12, no shift)
                    if (n and 0xFFC0001F.toInt() == 0x7100001F) {
                        // ... and the magic 0x3141592 is made just behind it: mov wX, #0x1592 (so that no other comparison is taken for it)
                        var m = next + 4
                        while (m <= next + 32 && m + 4 <= code.size) {
                            if (word(m) and 0xFFFFFFE0.toInt() == 0x5282B240) { seen.add((n ushr 10) and 0xfff); break }
                            m += 4
                        }
                        break
                    }
                    next += 4
                }
            }
            at += 4
        }
        // a library that compares with two different numbers is not read at all: the wrapper keeps the length it was written for
        return seen.singleOrNull()
    }

    fun handleWordsWanted(libgui: File): Int? = runCatching { handleWordsWanted(libgui.readBytes()) }.getOrNull()

    private val WORDS_MARKER = byteArrayOf(0x41, 0x58, 0x45, 0x55, 0x53, 0x54, 0x49, 0x4e)    // "AXEU" "STIN" as two little-endian ints

    /**
     * Added for AEmulator Plus (2026-12-29). native/guest64/27/gralloc_exynos.c keeps the length of the handle it gives out (numFds +
     * numInts) in a data word behind the marker above. A copy of [wrapper] with [words] there; null when the marker is not found exactly
     * once or the number is out of the range the wrapper accepts (39 - 123).
     */
    fun withHandleWords(wrapper: ByteArray, words: Int): ByteArray? {
        if (words !in 39..123) return null
        var found = -1
        for (i in 0..wrapper.size - WORDS_MARKER.size - 4) {
            if (WORDS_MARKER.indices.all { wrapper[i + it] == WORDS_MARKER[it] }) {
                if (found >= 0) return null
                found = i
            }
        }
        if (found < 0) return null
        val out = wrapper.copyOf()
        for (b in 0..3) out[found + 8 + b] = (words ushr (8 * b)).toByte()
        return out
    }
}
