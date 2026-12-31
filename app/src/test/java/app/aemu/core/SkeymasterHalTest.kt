package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SkeymasterHalTest {
    private val block = """    <hal format="hidl">
        <name>vendor.samsung.security.skeymaster</name>
        <transport>hwbinder</transport>
        <version>3.0</version>
        <interface>
            <name>ISKeymasterDevice</name>
            <instance>default</instance>
        </interface>
    </hal>
"""

    @Test fun hwbinderBecomesPassthroughForTheWordSizesThere() {
        val out = SkeymasterHal.asPassthrough(block, "64")!!
        assertEquals(block.replace("<transport>hwbinder</transport>", "<transport arch=\"64\">passthrough</transport>"), out)
    }

    @Test fun archFollowsTheImplementation() {
        assertEquals("32+64", SkeymasterHal.arch(true, true))
        assertEquals("64", SkeymasterHal.arch(true, false))
        assertEquals("32", SkeymasterHal.arch(false, true))
        assertNull(SkeymasterHal.arch(false, false))
    }

    @Test fun aBlockWithoutHwbinderIsLeftAlone() {
        assertNull(SkeymasterHal.asPassthrough(block.replace("hwbinder", "passthrough"), "64"))
    }

    @Test fun theLegacyManifestGetsTheDeclarationOnce() {
        val manifest = "<manifest version=\"1.0\" type=\"device\">\n    <hal format=\"hidl\">\n        <name>android.hardware.keymaster</name>\n    </hal>\n</manifest>\n"
        val out = SkeymasterHal.declareIn(manifest, "64")!!
        assertTrue(out.endsWith("</hal>\n</manifest>\n"))
        assertTrue(out.contains("<transport arch=\"64\">passthrough</transport>"))
        assertEquals(1, Regex("skeymaster</name>").findAll(out).count())
        assertNull(SkeymasterHal.declareIn(out, "64"))
        assertNull(SkeymasterHal.declareIn("not a manifest", "64"))
    }

    @Test fun anHwbinderDeclarationOfTheFirmwareBecomesPassthrough() {
        val manifest = "<manifest version=\"1.0\" type=\"device\">\n$block    <hal format=\"hidl\">\n        <name>android.hardware.keymaster</name>\n    </hal>\n</manifest>\n"
        val out = SkeymasterHal.ensurePassthrough(manifest, "64")!!
        assertTrue(out.contains("<transport arch=\"64\">passthrough</transport>"))
        assertTrue(!out.contains("hwbinder"))
        assertEquals(1, Regex("skeymaster</name>").findAll(out).count())
        assertTrue(out.contains("<name>android.hardware.keymaster</name>"))   // the neighbouring HAL is untouched
        assertNull(SkeymasterHal.ensurePassthrough(out, "64"))                 // nothing left to do on the next start
    }

    @Test fun ensurePassthroughAddsTheDeclarationWhereThereIsNone() {
        val manifest = "<manifest version=\"1.0\" type=\"device\">\n</manifest>\n"
        val out = SkeymasterHal.ensurePassthrough(manifest, "32+64")!!
        assertTrue(out.contains("<transport arch=\"32+64\">passthrough</transport>"))
        assertNull(SkeymasterHal.ensurePassthrough(out, "32+64"))
    }

    @Test fun ensurePassthroughLeavesOtherHwbinderHalsAlone() {
        val other = "    <hal format=\"hidl\">\n        <name>android.hardware.audio</name>\n        <transport>hwbinder</transport>\n    </hal>\n"
        val manifest = "<manifest version=\"1.0\" type=\"device\">\n$other</manifest>\n"
        val out = SkeymasterHal.ensurePassthrough(manifest, "64")!!
        assertTrue(out.contains(other))
    }
}
