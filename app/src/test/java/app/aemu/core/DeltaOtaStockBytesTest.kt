package app.aemu.core

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.security.MessageDigest

/**
 * Verifies that [DeltaOta.stockBytes] and [DeltaOta.sidecarCopies] recover and update stock files
 * that [TreeFixer] modifies on first boot (such as Nexus 6 Android 5.0 permissions XMLs and
 * gralloc.default.so before an incremental 5.1 block OTA).
 */
class DeltaOtaStockBytesTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun sha1(b: ByteArray): String =
        MessageDigest.getInstance("SHA-1").digest(b).joinToString("") { "%02x".format(it) }

    private fun lfile(path: String, stock: ByteArray) =
        SystemLayout.LFile(path, stock.size.toLong(), sha1(stock), 0x1a4, LongArray(0))

    private fun put(root: File, rel: String, bytes: ByteArray): File =
        File(root, rel).apply { parentFile?.mkdirs(); writeBytes(bytes) }

    @Test fun recoversAndUpdatesBootPatchedPermissionsXmls() {
        val root = tmp.newFolder("root")
        val staging = tmp.newFolder("staging")

        val btLeStock = "<permissions><feature name=\"android.hardware.bluetooth_le\" /></permissions>\n".toByteArray()
        val handheldStock = "<permissions><feature name=\"android.hardware.bluetooth\" /><feature name=\"android.hardware.camera\" /></permissions>\n".toByteArray()
        val usbHostStock = "<permissions><feature name=\"android.hardware.usb.host\" /></permissions>\n".toByteArray()

        // Live files after TreeFixer.legacyOwnBluetoothOff() and legacyUsbHostOff() ran on first boot
        put(root, "system/etc/permissions/android.hardware.bluetooth_le.xml", "<permissions></permissions>\n".toByteArray())
        put(root, "system/etc/permissions/handheld_core_hardware.xml", "<permissions><feature name=\"android.hardware.camera\" /></permissions>\n".toByteArray())
        put(root, "system/etc/permissions/android.hardware.usb.host.xml", "<permissions></permissions>\n".toByteArray())

        // Stock backups written by TreeFixer into system/.aemu-parked/
        val btLeBak = put(root, "system/.aemu-parked/system#etc#permissions#android.hardware.bluetooth_le.xml.bt-orig", btLeStock)
        val handheldBak = put(root, "system/.aemu-parked/system#etc#permissions#handheld_core_hardware.xml.bt-orig", handheldStock)
        val usbHostBak = put(root, "system/.aemu-parked/system#etc#permissions#android.hardware.usb.host.xml.usb-orig", usbHostStock)

        assertArrayEquals(btLeStock, DeltaOta.stockBytes(root, "system/", lfile("etc/permissions/android.hardware.bluetooth_le.xml", btLeStock)))
        assertArrayEquals(handheldStock, DeltaOta.stockBytes(root, "system/", lfile("etc/permissions/handheld_core_hardware.xml", handheldStock)))
        assertArrayEquals(usbHostStock, DeltaOta.stockBytes(root, "system/", lfile("etc/permissions/android.hardware.usb.host.xml", usbHostStock)))

        // When the OTA updates handheld_core_hardware.xml, its .bt-orig backup must also be updated so a subsequent OTA sees the new stock bytes
        val updated = "<permissions><feature name=\"android.hardware.bluetooth\" /><feature name=\"android.hardware.camera\" /><feature name=\"android.software.webview\" /></permissions>\n".toByteArray()
        val stagedFile = File(staging, "new_handheld.xml").apply { writeBytes(updated) }
        var n = 0
        val copies = DeltaOta.sidecarCopies(
            root, "/system/etc/permissions/handheld_core_hardware.xml", stagedFile, 0x1a4,
            prevSize = handheldStock.size.toLong(), prevSha1 = sha1(handheldStock),
        ) { File(staging, "sc${n++}") }

        assertEquals(listOf(handheldBak.path), copies.map { it.dest.path })
        assertArrayEquals(updated, copies.single().file.readBytes())
        // Unrelated backups are not touched
        assertTrue(btLeBak.isFile)
        assertTrue(usbHostBak.isFile)
    }

    @Test fun recoversStockWhenBothBluetoothAndUsbHostEditedSameXml() {
        val root = tmp.newFolder("root")
        val staging = tmp.newFolder("staging")

        val stock = "<permissions><feature name=\"android.hardware.bluetooth\" /><feature name=\"android.hardware.usb.host\" /></permissions>\n".toByteArray()
        val afterBt = "<permissions><feature name=\"android.hardware.usb.host\" /></permissions>\n".toByteArray()
        val afterUsb = "<permissions></permissions>\n".toByteArray()

        put(root, "system/etc/permissions/combo.xml", afterUsb)
        val btBak = put(root, "system/.aemu-parked/system#etc#permissions#combo.xml.bt-orig", stock)
        val usbBak = put(root, "system/.aemu-parked/system#etc#permissions#combo.xml.usb-orig", afterBt)

        assertArrayEquals(stock, DeltaOta.stockBytes(root, "system/", lfile("etc/permissions/combo.xml", stock)))

        val updated = "<permissions><feature name=\"android.hardware.bluetooth\" /><feature name=\"android.hardware.usb.host\" /><feature name=\"android.hardware.wifi\" /></permissions>\n".toByteArray()
        val stagedFile = File(staging, "new_combo.xml").apply { writeBytes(updated) }
        var n = 0
        val copies = DeltaOta.sidecarCopies(root, "/system/etc/permissions/combo.xml", stagedFile, 0x1a4) { File(staging, "sc${n++}") }
        assertEquals(setOf(btBak.path, usbBak.path), copies.map { it.dest.path }.toSet())
    }

    @Test fun recoversAndUpdatesGpuNoteGrallocOriginal() {
        val root = tmp.newFolder("root")
        val staging = tmp.newFolder("staging")

        val stockGralloc = ByteArray(1024) { (it * 13 + 7).toByte() }
        val engineWrapper = "AEmulator gralloc (AOSP default) wrapper".toByteArray()

        // TreeFixer.gpuNoteGralloc(true) copied stock gralloc.default.so to system/lib/libgralloc_aosp.so
        // and replaced system/lib/hw/gralloc.default.so with the engine note wrapper.
        put(root, "system/lib/hw/gralloc.default.so", engineWrapper)
        val behind = put(root, "system/lib/libgralloc_aosp.so", stockGralloc)

        assertArrayEquals(stockGralloc, DeltaOta.stockBytes(root, "system/", lfile("lib/hw/gralloc.default.so", stockGralloc)))

        val newGralloc = ByteArray(1100) { (it * 29 + 3).toByte() }
        val stagedFile = File(staging, "new_gralloc.so").apply { writeBytes(newGralloc) }
        var n = 0
        val copies = DeltaOta.sidecarCopies(
            root, "/system/lib/hw/gralloc.default.so", stagedFile, 0x1a4,
            prevSize = stockGralloc.size.toLong(), prevSha1 = sha1(stockGralloc),
        ) { File(staging, "sc${n++}") }

        assertEquals(listOf(behind.path), copies.map { it.dest.path })
        assertArrayEquals(newGralloc, copies.single().file.readBytes())
    }

    @Test fun sidecarCopiesOnlyUpdatesDisplacedGrallocMatchingPreviousStock() {
        val root = tmp.newFolder("root")
        val staging = tmp.newFolder("staging")

        val stockGralloc = ByteArray(512) { (it * 5 + 1).toByte() }
        val engineNoteLayer = "AEmulator note layer forwarding to libgralloc_aosp.so".toByteArray()
        val exynosWrapper = "Exynos wrapper forwarding to libgralloc_rom.so".toByteArray()

        // 6.0 Exynos/Qualcomm chain: gralloc.default.so -> libgralloc_rom.so (note) -> libgralloc_aosp.so (stock)
        put(root, "system/lib/hw/gralloc.default.so", exynosWrapper)
        put(root, "system/lib/libgralloc_rom.so", engineNoteLayer)
        val behind = put(root, "system/lib/libgralloc_aosp.so", stockGralloc)

        assertArrayEquals(stockGralloc, DeltaOta.stockBytes(root, "system/", lfile("lib/hw/gralloc.default.so", stockGralloc)))

        val newGralloc = ByteArray(600) { (it * 7 + 2).toByte() }
        val stagedFile = File(staging, "new_gralloc.so").apply { writeBytes(newGralloc) }
        var n = 0
        val copies = DeltaOta.sidecarCopies(
            root, "/system/lib/hw/gralloc.default.so", stagedFile, 0x1a4,
            prevSize = stockGralloc.size.toLong(), prevSha1 = sha1(stockGralloc),
        ) { File(staging, "sc${n++}") }

        // Only libgralloc_aosp.so (which held stock) is updated; engine libgralloc_rom.so is left alone
        assertEquals(listOf(behind.path), copies.map { it.dest.path })

        // And if an engine libgralloc_aosp.so does not match previous stock, it is not overwritten
        val otherStock = ByteArray(400) { 0x42 }
        val noCopies = DeltaOta.sidecarCopies(
            root, "/system/lib/hw/gralloc.default.so", stagedFile, 0x1a4,
            prevSize = otherStock.size.toLong(), prevSha1 = sha1(otherStock),
        ) { File(staging, "sc${n++}") }
        assertTrue(noCopies.isEmpty())
    }

    @Test fun recoversCodecsOrigAndVendorAliasSuffixedBackups() {
        val root = tmp.newFolder("root")

        val codecsStock = "<MediaCodecs><Decoders><MediaCodec name=\"OMX.qcom.video.decoder.avc\" /></Decoders></MediaCodecs>\n".toByteArray()
        put(root, "system/etc/media_codecs.xml", "<MediaCodecs><Decoders></Decoders></MediaCodecs>\n".toByteArray())
        put(root, "system/.aemu-codecs-orig/system#etc#media_codecs.xml", codecsStock)
        assertArrayEquals(codecsStock, DeltaOta.stockBytes(root, "system/", lfile("etc/media_codecs.xml", codecsStock)))

        val vendorPermStock = "<permissions><feature name=\"android.hardware.usb.host\" /></permissions>\n".toByteArray()
        put(root, "system/vendor/etc/permissions/usb.xml", "<permissions></permissions>\n".toByteArray())
        put(root, "system/.aemu-parked/vendor#etc#permissions#usb.xml.usb-orig", vendorPermStock)
        assertArrayEquals(vendorPermStock, DeltaOta.stockBytes(root, "system/", lfile("vendor/etc/permissions/usb.xml", vendorPermStock)))

        // A genuinely modified file with no matching backup still returns null
        assertNull(DeltaOta.stockBytes(root, "system/", lfile("etc/permissions/missing.xml", "abc".toByteArray())))
    }
}
