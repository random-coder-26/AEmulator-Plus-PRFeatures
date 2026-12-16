package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/**
 * 2026-12-16: regression tests for Samsung SM-A908B (Android 9 / API 28, msmnile) boot fixes:
 * - board health / Samsung exthealth HIDL VINTF declarations (prevents BatteryService NoSuchElementException)
 * - parking board-suffixed graphics.mapper@2.0-impl-*.so beside the engine's plain -impl.so
 * - skipping competing board graphics allocator and keymaster@4.x HAL services
 */
class SamsungPieHalTest {
    @get:Rule
    val tmp = TemporaryFolder()

    private fun writeFile(root: File, rel: String, content: String): File {
        val f = File(root, rel)
        f.parentFile?.mkdirs()
        f.writeText(content)
        return f
    }

    private val engineManifest28 = """
        <manifest version="1.0" type="device">
            <hal format="hidl">
                <name>android.hardware.graphics.allocator</name>
                <transport>hwbinder</transport>
                <version>2.0</version>
                <interface>
                    <name>IAllocator</name>
                    <instance>default</instance>
                </interface>
            </hal>
        </manifest>
    """.trimIndent() + "\n"

    private val samsungParkedManifest = """
        <manifest version="1.0" type="device">
            <hal format="hidl">
                <name>android.hardware.health</name>
                <transport>hwbinder</transport>
                <version>2.0</version>
                <interface>
                    <name>IHealth</name>
                    <instance>default</instance>
                    <instance>backup</instance>
                </interface>
            </hal>
            <hal format="hidl">
                <name>vendor.samsung.hardware.exthealth</name>
                <transport>hwbinder</transport>
                <version>1.0</version>
                <interface>
                    <name>IExtHealth</name>
                    <instance>exthealth</instance>
                </interface>
            </hal>
        </manifest>
    """.trimIndent() + "\n"

    @Test
    fun declareBoardHealthHalRestoresParkedSamsungBlocksOnApi28AndIsIdempotent() {
        val root = tmp.newFolder("a908b-api28")
        writeFile(root, "vendor/bin/hw/android.hardware.health@2.0-service.samsung", "")
        val vintfManifest = writeFile(root, "vendor/etc/vintf/manifest.xml", engineManifest28)
        val legacyManifest = writeFile(root, "vendor/manifest.xml", engineManifest28)
        writeFile(root, "system/.aemu-parked/vendor#etc#vintf#manifest.xml", samsungParkedManifest)

        val updatedFirst = TreeFixer.declareBoardHealthHal(root, api = 28)
        assertEquals(2, updatedFirst)

        for (manifest in listOf(vintfManifest, legacyManifest)) {
            val text = manifest.readText()
            assertTrue("health@2.0 must be restored", text.contains("<name>android.hardware.health</name>"))
            assertTrue("parked backup instance must be preserved", text.contains("<instance>backup</instance>"))
            assertTrue("exthealth@1.0 must be restored", text.contains("<name>vendor.samsung.hardware.exthealth</name>"))
            assertTrue("exthealth instance must be preserved", text.contains("<instance>exthealth</instance>"))
            assertTrue("manifest closing tag must remain last", text.trimEnd().endsWith("</manifest>"))
        }

        // Second run must be a no-op (no duplicate <hal> entries)
        val updatedSecond = TreeFixer.declareBoardHealthHal(root, api = 28)
        assertEquals(0, updatedSecond)
    }

    @Test
    fun declareBoardHealthHalFallsBackWhenParkedManifestIsAbsent() {
        val root = tmp.newFolder("a908b-fallback")
        writeFile(root, "vendor/bin/hw/android.hardware.health@2.0-service.samsung", "")
        val manifest = writeFile(root, "vendor/etc/vintf/manifest.xml", engineManifest28)

        val updated = TreeFixer.declareBoardHealthHal(root, api = 28)
        assertEquals(1, updated)
        val text = manifest.readText()
        assertTrue(text.contains("<name>android.hardware.health</name>"))
        assertTrue(text.contains("<name>vendor.samsung.hardware.exthealth</name>"))
        assertTrue(text.contains("<instance>exthealth</instance>"))
    }

    @Test
    fun declareBoardHealthHalSkipsWhenNoHealth2ServiceExists() {
        val root = tmp.newFolder("no-health2")
        writeFile(root, "vendor/bin/hw/android.hardware.health@2.0-service.charger", "")
        writeFile(root, "vendor/bin/hw/android.hardware.health@2.0-service.recovery", "")
        val manifest = writeFile(root, "vendor/etc/vintf/manifest.xml", engineManifest28)

        assertEquals(0, TreeFixer.declareBoardHealthHal(root, api = 28))
        assertEquals(engineManifest28, manifest.readText())
    }

    @Test
    fun declareBoardHealthHalWritesOnlyMissingEntriesToFragmentOnApi29Plus() {
        val root = tmp.newFolder("a908b-api29")
        writeFile(root, "vendor/bin/hw/android.hardware.health@2.0-service.samsung", "")
        val manifestWithHealth = engineManifest28.replace(
            "</manifest>",
            """
                <hal format="hidl">
                    <name>android.hardware.health</name>
                    <transport>hwbinder</transport>
                    <version>2.0</version>
                    <interface>
                        <name>IHealth</name>
                        <instance>default</instance>
                    </interface>
                </hal>
            </manifest>
            """.trimIndent(),
        )
        val monolithic = writeFile(root, "vendor/etc/vintf/manifest.xml", manifestWithHealth)
        writeFile(root, "system/.aemu-parked/vendor#etc#vintf#manifest.xml", samsungParkedManifest)

        val updated = TreeFixer.declareBoardHealthHal(root, api = 29)
        assertEquals(1, updated)
        assertEquals("monolithic manifest must stay untouched on API 29+", manifestWithHealth, monolithic.readText())

        val frag = File(root, "vendor/etc/vintf/manifest/aemu.board-health.xml")
        assertTrue("fragment must be created on API 29+", frag.isFile)
        val fragText = frag.readText()
        assertFalse("already-declared health HAL must not be duplicated into fragment", fragText.contains("<name>android.hardware.health</name>"))
        assertTrue("missing exthealth HAL must be declared in fragment", fragText.contains("<name>vendor.samsung.hardware.exthealth</name>"))

        // Idempotent on second run
        assertEquals(0, TreeFixer.declareBoardHealthHal(root, api = 29))
    }

    @Test
    fun parkBoardGraphicsMapperParksQtiMapperOnlyBesideEngineMapper() {
        val root = tmp.newFolder("mapper-park")
        val engine64 = writeFile(root, "vendor/lib64/hw/android.hardware.graphics.mapper@2.0-impl.so", "engine")
        val qti64 = writeFile(root, "vendor/lib64/hw/android.hardware.graphics.mapper@2.0-impl-qti-display.so", "qti")
        // 32-bit dir without the engine's plain -impl.so must NOT be parked
        val qti32 = writeFile(root, "vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl-qti-display.so", "qti32")

        val parked = TreeFixer.parkBoardGraphicsMapperBesideEngine(root)
        assertEquals(1, parked)
        assertTrue("engine 64-bit mapper must remain in place", engine64.isFile)
        assertFalse("board 64-bit qti mapper must be parked", qti64.exists())
        assertTrue(
            "parked file must live under system/.aemu-parked",
            File(root, "system/.aemu-parked/vendor#lib64#hw#android.hardware.graphics.mapper@2.0-impl-qti-display.so").isFile,
        )
        assertTrue("32-bit mapper without plain engine sibling must not be parked", qti32.isFile)
    }

    @Test
    fun boardAllocatorServiceRegexMatchesCompetingBoardServicesOnly() {
        val re = TreeFixer.BOARD_ALLOCATOR_SERVICE
        assertTrue(re.matches("vendor.qti.hardware.display.allocator@1.0-service"))
        assertTrue(re.matches("vendor.qti.hardware.display.allocator-service"))
        assertTrue(re.matches("android.hardware.graphics.allocator@3.0-service"))
        assertTrue(re.matches("android.hardware.graphics.allocator@4.0-service"))
        assertTrue(re.matches("android.hardware.graphics.allocator@4.0-service.qti"))

        assertFalse(re.matches("android.hardware.graphics.allocator@2.0-service"))
        assertFalse(re.matches("android.hardware.graphics.allocator-service.aemu"))
    }

    @Test
    fun boardKeymasterServiceRegexMatchesKeymaster4Only() {
        val re = TreeFixer.BOARD_KEYMASTER_SERVICE
        assertTrue(re.matches("android.hardware.keymaster@4.0-service"))
        assertTrue(re.matches("android.hardware.keymaster@4.0-service-qti"))
        assertTrue(re.matches("android.hardware.keymaster@4.1-service"))

        assertFalse(re.matches("android.hardware.keymaster@3.0-service"))
        assertFalse(re.matches("android.hardware.keymaster@3.0-service.aemu"))
    }
}
