package app.aemu.core

import java.io.File
import java.nio.file.Files
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** ARM32 host support (2026-12-30): what changes when the phone has no 64-bit ABI, and that nothing changes when it has. */
class HostAbiTest {
    @After fun reset() = HostAbi.forTest(null, null)

    private fun img(api: Int, abi: String = "armeabi-v7a", arch: GuestArch = GuestArch.ARM, settings: VmSettings = VmSettings(), engine: Engine = Engine.KK) = GuestImage(
        id = "t", name = "t", release = "x", api = api, brand = "", model = "", skin = "AOSP", engine = engine, abi = abi, arch = arch,
        bootclasspath = "", exports = emptyMap(), dirs = emptyList(), services = emptyList(), sdcardPath = "/sdcard",
        settings = settings, createdAt = 0,
    )

    private fun nativeDir(vararg libs: String): File = Files.createTempDirectory("native").toFile().also { d -> libs.forEach { File(d, it).writeText("x") } }

    @Test fun runnerAndBinderdNamesFollowTheHost() {
        HostAbi.forTest(true)
        assertEquals("libaemu64_29.so", HostAbi.runner("29"))
        assertEquals("libbinderd64_29.so", HostAbi.binderd("29"))
        assertEquals("libaemu64_29.so", Kernel64.forApi(29).runner)
        HostAbi.forTest(false)
        assertEquals("libaemu32_29.so", HostAbi.runner("29"))
        assertEquals("libbinderd32_29.so", HostAbi.binderd("29"))
        assertEquals("libaemu32_29.so", Kernel64.forApi(29).runner)
        assertEquals("libbinderd32_37.so", Kernel64.forApi(37).binderd)
    }

    @Test fun a64BitHostIsNeverChanged() {
        HostAbi.forTest(true, nativeDir())
        val s = VmSettings(translate32 = false, a32Jit = true, gpu = true, legacyEngine = true)
        assertEquals(s, HostAbi.adaptSettings(s))
        assertNull(HostAbi.unsupported(img(30, "arm64-v8a"), null))
        assertNull(HostAbi.unsupported(img(30, "x86_64", GuestArch.X86_64), null))
    }

    @Test fun a32BitHostTakesTheTranslatorSwitchesOutAndDrawsInSoftwareWithoutABridge() {
        HostAbi.forTest(false, nativeDir())
        val a = HostAbi.adaptSettings(VmSettings(translate32 = false, a32Jit = true, x86Jit = true, legacyEngine = true, gpu = true, hwui = true))
        assertTrue(a.translate32)
        assertFalse(a.a32Jit); assertFalse(a.x86Jit); assertFalse(a.legacyEngine)
        assertFalse(a.gpu); assertFalse(a.hwui)
    }

    @Test fun theGpuTurnsOnByItselfWhenTheBridgeIsShipped() {
        HostAbi.forTest(false, nativeDir("libaemugl.so"))
        val a = HostAbi.adaptSettings(VmSettings(gpu = true, hwui = true))
        assertTrue(a.gpu); assertTrue(a.hwui)
    }

    @Test fun a32BitFirmwareOfAndroid8RunsOnTheNativeEngineEvenWithTranslateOff() {
        HostAbi.forTest(false, nativeDir())
        val e = img(27, settings = VmSettings(translate32 = false)).effective()
        assertEquals(Engine.N64, e.engine)
        assertTrue(e.settings.translate32)
    }

    @Test fun oldFirmwareStaysOnTheUniversalEngine() {
        HostAbi.forTest(false, nativeDir())
        assertEquals(Engine.KK, img(19).effective().engine)
        assertEquals(Engine.KK, img(10).effective().engine)
    }

    @Test fun lollipopThroughNougatUseTheNativeEngineLikeOnA64BitPhone() {
        HostAbi.forTest(false, nativeDir())
        for (api in 21..25) assertEquals("api $api", Engine.N64, img(api).effective().engine)
    }

    @Test fun legacyEngineChoiceIsKeptWhereItsHelpersAreShipped() {
        HostAbi.forTest(false, nativeDir("libbinderd_gb.so", "libglserverd_gb.so", "libdhdrun_gb.so"))
        assertEquals(Engine.GB, img(9, settings = VmSettings(legacyEngine = true)).effective().engine)
    }

    @Test fun firmwareTheHostCannotRunIsRefusedWithAReason() {
        HostAbi.forTest(false, nativeDir())
        assertNotNull(HostAbi.unsupported(img(30, "arm64-v8a", engine = Engine.N64), null))
        assertNotNull(HostAbi.unsupported(img(30, "x86_64", GuestArch.X86_64, engine = Engine.N64), null))
        // (x86 without the ARMv7-A translator in the build, and 8.0+ x86, which needs the native engine)
        assertNotNull(HostAbi.unsupported(img(12, "x86", GuestArch.X86), null))
        assertNotNull(HostAbi.unsupported(img(27, "x86", GuestArch.X86, engine = Engine.N64), null))
        assertNull(HostAbi.unsupported(img(27, engine = Engine.N64), null))
    }

    @Test fun x86UpToNougatRunsOnA32BitPhoneWhenItsTranslatorIsShipped() {
        HostAbi.forTest(false, nativeDir("libqemu_aemuplus_x86.so"))
        for (api in listOf(4, 8, 10, 15, 19, 22, 25)) {
            val i = img(api, "x86", GuestArch.X86)
            assertEquals("api $api", Engine.KK, i.effective().engine)
            assertNull("api $api", HostAbi.unsupported(i, null))
        }
        assertNotNull(HostAbi.unsupported(img(26, "x86", GuestArch.X86), null))
    }

    @Test fun aTreeWithA64BitSideIsRefusedAnArmeabiNamedOneToo() {
        HostAbi.forTest(false, nativeDir())
        val dual = Files.createTempDirectory("dual").toFile()
        File(dual, "system/lib64").mkdirs(); File(dual, "system/lib64/libc.so").writeText("x")
        assertNotNull(HostAbi.unsupported(img(27, engine = Engine.N64), dual))
        val pure = Files.createTempDirectory("pure").toFile()
        File(pure, "system/lib").mkdirs(); File(pure, "system/lib/libc.so").writeText("x")
        assertNull(HostAbi.unsupported(img(27, engine = Engine.N64), pure))
        // the universal engine has no 64-bit programs to refuse
        assertNull(HostAbi.unsupported(img(19, engine = Engine.KK), dual))
    }

    @Test fun elfClassOfAProgram() {
        val d = Files.createTempDirectory("elf").toFile()
        fun elf(cls: Int) = ByteArray(20).also { it[0] = 0x7f; it[1] = 'E'.code.toByte(); it[2] = 'L'.code.toByte(); it[3] = 'F'.code.toByte(); it[4] = cls.toByte() }
        File(d, "a64").writeBytes(elf(2)); File(d, "a32").writeBytes(elf(1)); File(d, "sh").writeText("#!/system/bin/sh\n")
        assertTrue(HostAbi.is64BitElf(File(d, "a64")))
        assertFalse(HostAbi.is64BitElf(File(d, "a32")))
        assertFalse(HostAbi.is64BitElf(File(d, "sh")))
        assertFalse(HostAbi.is64BitElf(File(d, "missing")))
    }

    @Test fun hasIsFalseBeforeInit() {
        HostAbi.forTest(null, null)
        assertFalse(HostAbi.has("libaemugl.so"))
    }
}
