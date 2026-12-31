/* Added for AEmulator Plus, 2026-12-28: Huawei / MediaTek "BFBF" signed partition images (system.img, vendor.img, cache.img, userdata.img,
 * boot.img, recovery.img ... of a Huawei MT67xx scatter-flash package, e.g. Y5 Lite 2018 CAG-L23). GPL-3.0; see NOTICE.md. */
package app.aemu.importer

import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * A Huawei MediaTek partition image is not the bare image the scatter file lists but a signed container around it:
 *
 *   0x0000  "BFBF" v2, chunk count, chunk size (50 MiB), partition name[32], u64 payload length, hash / signature   (0x100 bytes)
 *   0x0100  the same header once more (signed copy)
 *   0x4000  "SSSSCRO\0" + build tag + payload length again                                                           (0x40 bytes)
 *   0x4040  the payload: an Android sparse image (system, vendor, cache, userdata, log) or the raw image (boot, recovery, lk, logo ...)
 *   ....    a 0x230 byte signature trailer
 *
 * Without unwrapping, the importer sees neither the sparse magic nor an ext4 / boot image at offset 0, so it takes system.img for
 * "something unknown" and ends with "no system partition found". [unwrap] returns the payload alone, nothing is copied.
 */
object BfbfImage {
    private const val PAYLOAD_AT = 0x4040L
    private const val SSSS_AT = 0x4000L
    private val BFBF = byteArrayOf('B'.code.toByte(), 'F'.code.toByte(), 'B'.code.toByte(), 'F'.code.toByte())
    private val SSSS = "SSSSCRO".toByteArray(Charsets.ISO_8859_1)

    /** Payload length when [src] is a BFBF container, else -1. */
    private fun payloadLength(src: RandomSource): Long = runCatching {
        if (src.size <= PAYLOAD_AT) return -1L
        val b = ByteBuffer.allocate(0x40).order(ByteOrder.LITTLE_ENDIAN)
        src.read(0, b); b.flip()
        if (BFBF.indices.any { b.get(it) != BFBF[it] }) return -1L
        val len = b.getLong(0x30)
        if (len <= 0 || len > src.size - PAYLOAD_AT) return -1L
        val s = ByteBuffer.allocate(SSSS.size)
        src.read(SSSS_AT, s); s.flip()
        if (SSSS.indices.any { s.get(it) != SSSS[it] }) return -1L
        len
    }.getOrDefault(-1L)

    /** True when [src] starts with the Huawei "BFBF" header and the "SSSSCRO" payload header behind it. */
    fun probe(src: RandomSource): Boolean = payloadLength(src) > 0

    /** The payload of a BFBF container, or [src] itself when it is none. */
    fun unwrap(src: RandomSource): RandomSource {
        val len = payloadLength(src)
        return if (len > 0) SliceSource(src, PAYLOAD_AT, len) else src
    }
}
