package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class AmazonResourcesTest {
    @get:Rule val tmp = TemporaryFolder()
    private val both = "/system/framework/amazon-res.apk:/system/framework/amazon-b-res.apk"

    /** [reader]: the file that holds the variable's name (null: no file mentions it) */
    private fun tree(reader: String?, vararg framework: String): File {
        val root = tmp.newFolder()
        val dir = File(root, "system/framework").apply { mkdirs() }
        File(root, "system/lib").mkdirs()
        for (n in framework) File(dir, n).writeText("x")
        File(root, "system/lib/libandroidfw.so").writeText("AssetManager \u0000ANDROID_ROOT\u0000")
        if (reader != null) File(root, reader).writeBytes(ByteArray(70000) + AmazonResources.ENV.toByteArray() + byteArrayOf(0))
        return root
    }

    @Test fun listsTheTwoSystemResourcePackagesInPackageIdOrder() {
        val root = tree("system/lib/libandroidfw.so", "framework-res.apk", "amazon-b-res.apk", "euclid-res.apk", "amazon-res.apk")
        assertEquals(both, AmazonResources.value(root))
    }

    @Test fun servicesOdexAloneIsEnough() {
        assertEquals(both, AmazonResources.value(tree("system/framework/services.odex", "amazon-res.apk", "amazon-b-res.apk")))
    }

    @Test fun keepsOnlyThePackagesThatAreThere() {
        assertEquals("/system/framework/amazon-b-res.apk", AmazonResources.value(tree("system/lib/libandroidfw.so", "amazon-b-res.apk")))
    }

    @Test fun firmwareThatDoesNotReadTheVariableGetsNothing() {
        // the resource packages are there, but nothing asks for the variable
        val root = tree(null, "amazon-res.apk", "amazon-b-res.apk")
        assertFalse(AmazonResources.wanted(root))
        assertNull(AmazonResources.value(root))
    }

    @Test fun readerWithoutThePackagesGetsNothing() {
        val root = tree("system/lib/libandroidfw.so", "framework-res.apk")
        assertTrue(AmazonResources.wanted(root))
        assertNull(AmazonResources.value(root))
    }

    @Test fun findsANameSplitAcrossTwoReads() {
        val f = tmp.newFile()
        // the name straddles the 64 KiB read boundary
        f.writeBytes(ByteArray(65536 - 10) + AmazonResources.ENV.toByteArray())
        assertTrue(AmazonResources.containsText(f, AmazonResources.ENV))
        assertFalse(AmazonResources.containsText(File(tmp.root, "missing"), AmazonResources.ENV))
    }

    @Test fun theFirmwaresOwnExportWins() {
        val env = linkedMapOf(AmazonResources.ENV to "/system/framework/own.apk")
        AmazonResources.apply(env, both)
        assertEquals("/system/framework/own.apk", env[AmazonResources.ENV])
    }

    @Test fun addsTheVariableWhenInitRcDidNotAndNothingWhenThereIsNoValue() {
        val env = linkedMapOf<String, String>()
        AmazonResources.apply(env, null)
        assertTrue(env.isEmpty())
        AmazonResources.apply(env, both)
        assertEquals(both, env[AmazonResources.ENV])
    }
}
