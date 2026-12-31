/* AEmulator Plus addition, 2026-12-28. GPL-3.0; see LICENSE. */
package app.aemu.core

import app.aemu.importer.BytesSource
import app.aemu.importer.VendorBoot
import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.GZIPOutputStream
import org.junit.Assert.*
import org.junit.Test

/**
 * OrangeFox / TWRP for a vendor_boot device (Galaxy A55 a55x): recovery.img is a "VNDRBOOT" v4 image whose recovery ramdisk
 * fragment (type 2) holds system/bin/recovery and twres/. "Import partition > recovery" used to answer "not a recovery
 * image" for it: BootImage.ramdisk only knows "ANDROID!" images, and VendorBoot.read always left the recovery fragment out.
 */
class RecoveryVendorBootTest {
    private val file = 0x81ed

    private fun newc(entries: List<Pair<String, ByteArray>>): ByteArray {
        val o = ByteArrayOutputStream()
        fun hex(v: Long) = o.write("%08x".format(v).toByteArray())
        fun pad() { while (o.size() % 4 != 0) o.write(0) }
        var ino = 1L
        for ((name, data) in entries + Pair("TRAILER!!!", ByteArray(0))) {
            o.write("070701".toByteArray())
            hex(ino++); hex(if (name == "TRAILER!!!") 0 else file.toLong()); hex(0); hex(0); hex(1); hex(0)
            hex(data.size.toLong()); hex(0); hex(0); hex(0); hex(0)
            hex(name.length + 1L); hex(0)
            o.write(name.toByteArray()); o.write(0); pad()
            o.write(data); pad()
        }
        return o.toByteArray()
    }

    private fun gzip(b: ByteArray) = ByteArrayOutputStream().also { o -> GZIPOutputStream(o).use { it.write(b) } }.toByteArray()

    /** vendor_boot v4, page 2048, a platform fragment (type 1) and a recovery fragment (type 2), padded like a partition. */
    private fun vendorBoot(platform: ByteArray, recovery: ByteArray): ByteArray {
        val page = 2048
        fun align(n: Int) = (n + page - 1) / page * page
        val section = platform + recovery
        val out = ByteBuffer.allocate(align(2128) + align(section.size) + page + page + 2 * page).order(ByteOrder.LITTLE_ENDIAN)
        out.put("VNDRBOOT".toByteArray())
        out.putInt(8, 4); out.putInt(12, page); out.putInt(24, section.size)
        out.putInt(2096, 2128); out.putInt(2100, 0)
        out.putInt(2112, 2 * 108); out.putInt(2116, 2); out.putInt(2120, 108); out.putInt(2124, 0)
        out.position(align(2128)); out.put(section)
        val table = align(2128) + align(section.size)       // dtb_size is 0, so the table follows the ramdisk's pages
        out.putInt(table, platform.size); out.putInt(table + 4, 0); out.putInt(table + 8, 1)
        out.putInt(table + 108, recovery.size); out.putInt(table + 112, platform.size); out.putInt(table + 116, 2)
        return out.array()
    }

    private val platform = gzip(newc(listOf("first_stage_ramdisk/fstab.s5e8845" to "x".toByteArray())))
    private val recovery = gzip(newc(listOf(
        "system/bin/recovery" to "ELF".toByteArray(),
        "twres/ui.xml" to "<x/>".toByteArray(),
        "prop.default" to "ro.build.version.sdk=34\n".toByteArray())))

    @Test fun recoveryFragmentIsTheRecovery() {
        val rd = RecoveryImage.ramdiskOf(vendorBoot(platform, recovery))
        assertNotNull(rd)
        assertTrue(RecoveryImage.hasProgram(rd!!))
        assertTrue(rd.any { it.name == "twres/ui.xml" })
        assertTrue("the platform fragment is not part of the recovery", rd.none { it.name.startsWith("first_stage_ramdisk") })
    }

    @Test fun theBootRamdiskStillLeavesTheRecoveryFragmentOut() {
        val vb = VendorBoot.read(BytesSource(vendorBoot(platform, recovery)))!!
        assertTrue(vb.ramdisk.any { it.name.startsWith("first_stage_ramdisk") })
        assertTrue(vb.ramdisk.none { it.name == "system/bin/recovery" })
    }

    @Test fun aVendorBootWithoutRecoveryHoldsNoProgram() {
        val rd = RecoveryImage.ramdiskOf(vendorBoot(platform, gzip(newc(listOf("lib/modules/a.ko" to "k".toByteArray())))))
        assertTrue(rd == null || !RecoveryImage.hasProgram(rd))
    }
}
