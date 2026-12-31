// Added for AEmulator Plus (2026-12-28)
package app.aemu.core

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class MsmsPhoneCountTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun tree(vararg files: Pair<String, String>): File {
        val root = tmp.newFolder()
        for ((rel, text) in files) File(root, rel).apply { parentFile.mkdirs() }.writeText(text)
        return root
    }

    @Test fun parsesTheLeadingNumber() {
        assertEquals(2, MsmsPhoneCount.parse("2sim"))
        assertEquals(2, MsmsPhoneCount.parse(" 2 "))
        assertEquals(1, MsmsPhoneCount.parse("1"))
        assertNull(MsmsPhoneCount.parse("sim2"))
        assertNull(MsmsPhoneCount.parse(""))
        assertNull(MsmsPhoneCount.parse(null))
        assertNull(MsmsPhoneCount.parse("123456"))
    }

    @Test fun gt_n9300_buildPropSaysTwoSims() {
        val root = tree("system/build.prop" to "ro.build.id=MocorDroid2.3.5\nro.msms.phone_count=2sim\n")
        assertEquals(2, MsmsPhoneCount.dualCount(root))
    }

    @Test fun ramdiskPropertyWinsOverBuildProp() {
        val root = tree(
            "default.prop" to "persist.msms.phone_count=1\n",
            "system/build.prop" to "ro.msms.phone_count=2sim\n",
        )
        assertNull(MsmsPhoneCount.dualCount(root))
        val two = tree(
            "default.prop" to "persist.msms.phone_count=2\n",
            "system/build.prop" to "ro.msms.phone_count=1\n",
        )
        assertEquals(2, MsmsPhoneCount.dualCount(two))
    }

    @Test fun singleSimAndOtherFirmwareAreLeftAlone() {
        assertNull(MsmsPhoneCount.dualCount(tree("system/build.prop" to "ro.msms.phone_count=1\n")))
        assertNull(MsmsPhoneCount.dualCount(tree("system/build.prop" to "ro.build.id=QP1A\n")))
        assertNull(MsmsPhoneCount.dualCount(tmp.newFolder()))
    }

    @Test fun implausibleCountIsIgnored() {
        assertNull(MsmsPhoneCount.dualCount(tree("system/build.prop" to "ro.msms.phone_count=9\n")))
    }
}
