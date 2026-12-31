package app.aemu.core

import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

class CciProductImeiTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun apkWith(root: File, dex: ByteArray) {
        val d = File(root, "system/app").apply { mkdirs() }
        ZipOutputStream(File(d, "SettingsProvider.apk").outputStream()).use { z ->
            z.putNextEntry(ZipEntry("classes.dex")); z.write(dex); z.closeEntry()
        }
    }

    @Test fun valueIsSixteenDigitsSoSubstring1To16Works() {
        val v = CciProductImei.value(VmSettings.DEFAULT_IMEI)
        assertEquals(16, v.length)
        assertTrue(v.all { it in '0'..'9' })
        assertEquals("49015420323751" + "01", v)
        assertEquals(15, v.substring(1, 16).length)
    }

    @Test fun shortOrOddImeiIsPaddedNotRejected() {
        assertEquals(16, CciProductImei.value("").length)
        assertEquals(16, CciProductImei.value("12ab").length)
        assertEquals("0000000000000001", CciProductImei.value(""))
    }

    @Test fun providerThatReadsThePropertyGetsIt() {
        val root = tmp.newFolder()
        apkWith(root, "xx${CciProductImei.PROP}yy".toByteArray())
        assertEquals("49015420323751" + "01", CciProductImei.defaults(root, emptyMap(), VmSettings.DEFAULT_IMEI))
    }

    @Test fun providerThatDoesNotReadItGetsNothing() {
        val root = tmp.newFolder()
        apkWith(root, "android_id only".toByteArray())
        assertNull(CciProductImei.defaults(root, emptyMap(), VmSettings.DEFAULT_IMEI))
    }

    @Test fun noProviderAtAllGetsNothing() {
        assertNull(CciProductImei.defaults(tmp.newFolder(), emptyMap(), VmSettings.DEFAULT_IMEI))
    }

    @Test fun aLongEnoughValueAlreadyThereIsKept() {
        val root = tmp.newFolder()
        apkWith(root, CciProductImei.PROP.toByteArray())
        assertNull(CciProductImei.defaults(root, mapOf(CciProductImei.PROP to "3554321098765432"), VmSettings.DEFAULT_IMEI))
    }

    @Test fun aTooShortValueIsReplacedBecauseItWouldCrashTheProvider() {
        val root = tmp.newFolder()
        apkWith(root, CciProductImei.PROP.toByteArray())
        assertNotNull(CciProductImei.defaults(root, mapOf(CciProductImei.PROP to "123456789012345"), VmSettings.DEFAULT_IMEI))
    }

    @Test fun odexNextToTheApkIsScannedToo() {
        val root = tmp.newFolder()
        val d = File(root, "system/app").apply { mkdirs() }
        File(d, "SettingsProvider.apk").writeBytes(ByteArray(4))      // an apk without classes.dex
        File(d, "SettingsProvider.odex").writeBytes("..${CciProductImei.PROP}..".toByteArray())
        assertTrue(CciProductImei.providerReads(root))
    }

    @Test fun theRealFirmwareDexMatches() {
        // the SettingsProvider.apk of the Cci penguin image keeps the name as a plain string in its dex
        assertTrue(CciProductImei.contains("a\u0000sys.product.imei\u0000b".toByteArray(), CciProductImei.PROP.toByteArray()))
        assertFalse(CciProductImei.contains("sys.product.ime".toByteArray(), CciProductImei.PROP.toByteArray()))
    }
}
