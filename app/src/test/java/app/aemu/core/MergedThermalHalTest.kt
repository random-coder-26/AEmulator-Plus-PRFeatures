package app.aemu.core

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class MergedThermalHalTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun File.add(rel: String) = File(this, rel).apply { parentFile!!.mkdirs(); writeText("") }

    @Test fun mergedServiceWithThermalLibraryOn32Bit() {
        val root = tmp.newFolder()
        root.add("vendor/bin/hw/merged_hal_service")
        assertFalse(TreeFixer.hasMergedThermalHal(root))
        root.add("system/.aemu-parked/vendor#lib#hw#android.hardware.thermal@1.0-impl.so")
        assertTrue(TreeFixer.hasMergedThermalHal(root))
        root.add("system/lib64/libc.so")
        assertFalse(TreeFixer.hasMergedThermalHal(root))
    }
}
