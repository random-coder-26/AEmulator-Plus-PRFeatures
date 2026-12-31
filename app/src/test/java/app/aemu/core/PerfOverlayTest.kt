/* Added for AEmulator Plus, 2026-12-25. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class PerfOverlayTest {
    @Test fun fullShowsTheExample() = assertEquals(
        listOf("AEmulator Plus 0.0.0.3.25", "OnePlus Ace 6T", "Qualcomm SM8845 | Adreno (TM) 829", "41 FPS | 15ms", "38% CPU | 10 procs", "2411/6144MB RAM", "38.1°C temp"),
        PerfText.lines(PerfConfig(PerfMode.FULL).shown, PerfText.EXAMPLE, "0.0.0.3.25"))

    @Test fun fpsAndManualShowOnlyWhatIsAsked() {
        assertEquals(listOf("41 FPS"), PerfText.lines(PerfConfig(PerfMode.FPS).shown, PerfText.EXAMPLE, "1"))
        assertEquals(listOf("15ms", "10 procs"),
            PerfText.lines(setOf(PerfItem.FRAME_TIME, PerfItem.PROCS), PerfText.EXAMPLE, "1"))
    }

    @Test fun unreadableTemperatureLeavesNoLine() = assertEquals(emptyList<String>(),
        PerfText.lines(setOf(PerfItem.TEMP), PerfText.EXAMPLE.copy(tempC = null), "1"))

    @Test fun ownChoiceWinsOverTheDefault() {
        val global = PerfConfig(PerfMode.FULL)
        assertEquals(global, PerfConfig.resolve("default", "", global))
        assertEquals(PerfMode.OFF, PerfConfig.resolve("off", "", global).mode)
        assertEquals(setOf(PerfItem.RAM), PerfConfig.resolve("manual", "ram", global).shown)
        assertEquals(PerfMode.OFF, PerfConfig().mode)
        assertEquals(emptySet<PerfItem>(), PerfItem.parse(""))
    }

    @Test fun meterCountsFramesAndSkipsIdleGaps() {
        val m = FrameMeter()
        m.count(100, 0)
        for (i in 1..30) m.count(100L + i, 5000L + i * 20)
        assertEquals(30 to 20, m.read(5600))
        assertEquals(0 to null, m.read(9000))
        m.count(3, 9100) // counter started over
        assertEquals(0 to null, m.read(9100))
    }

    @Test fun hostNames() {
        val none = { _: String -> null }
        assertEquals("Qualcomm SM8845", HostNames.cpu("QTI", "SM8845", null, emptyList(), none))
        val old = mapOf("ro.board.platform" to "kona")
        assertEquals("Qualcomm kona", HostNames.cpu(null, null, "Adreno (TM) 650", emptyList()) { old[it] })
        assertEquals("MediaTek mt6785", HostNames.cpu("unknown", "unknown", null, emptyList()) { if (it == "ro.board.platform") "mt6785" else null })
        assertEquals("OnePlus Ace 6T", HostNames.model("OnePlus", "XYZ1") { if (it == "ro.vendor.oplus.market.name") "OnePlus Ace 6T" else null })
        assertEquals("samsung SM-G991B", HostNames.model("samsung", "SM-G991B", none))
    }

    @Test fun databaseNameWinsButIsNotGuessed() {
        val chips = listOf(HostNames.Chip("Snapdragon 8 Elite Gen 5 SM8850", "SM8850", "canoe"),
            HostNames.Chip("Snapdragon 7 Gen 3 SM7550-AB", "SM7550-AB", "crow"))
        val none = { _: String -> null }
        assertEquals("Snapdragon 8 Elite Gen 5 SM8850", HostNames.cpu("QTI", "sm8850", null, chips, none))
        assertEquals("Snapdragon 7 Gen 3 SM7550-AB", HostNames.cpu("QTI", "SM7550", null, chips, none))
        // not in the database: its platform must not borrow a sibling's name
        assertEquals("Qualcomm SM8845", HostNames.cpu("QTI", "SM8845", null, chips) { if (it == "ro.board.platform") "canoe" else null })
        assertEquals("Snapdragon 7 Gen 3 SM7550-AB", HostNames.cpu(null, null, null, chips) { if (it == "ro.board.platform") "crow" else null })
    }

    @Test fun zonesAndUnits() {
        listOf("cpu-0-0-usr", "cpuss-0", "soc_thermal", "tsens_tz_sensor1", "mtktscpu", "BIG", "x86_pkg_temp")
            .forEach { assertEquals(it, true, PerfSampler.isSocZone(it)) }
        listOf("cpu-hw-trip-0", "cpu-hw-trip-1", "soc", "battery", "cpu-step", "gpu", "skin-therm").forEach { assertEquals(it, false, PerfSampler.isSocZone(it)) }
        assertEquals(38.1f, PerfSampler.celsius(38100)!!, 0.01f)
        assertEquals(38.1f, PerfSampler.celsius(381)!!, 0.01f)
        assertNull(PerfSampler.celsius(-40000))
    }

    @Test fun aFixedZoneDoesNotHideTheRealReadings() {
        val dir = kotlin.io.path.createTempDirectory("thermal").toFile()
        fun zone(n: Int, type: String, temp: Int) {
            val z = File(dir, "thermal_zone$n").apply { mkdirs() }
            File(z, "type").writeText(type); File(z, "temp").writeText("$temp")
        }
        zone(0, "cpu-fixed", 95000); zone(1, "cpu-0-0", 41000); zone(2, "cpu-0-1", 43000)
        assertEquals(43f, PerfSampler("", emptyList(), 0, 1, 1, 1, thermal = dir).temperature()!!, 0.01f)
        assertEquals(41f, PerfSampler.middle(listOf(95f, 41f))!!, 0.01f)
        assertEquals(false, PerfSampler.isSocZone("cpu-virt-max"))
        dir.deleteRecursively()
    }

    @Test fun onlyThisSystemsProcessesAreCounted() {
        val proc = kotlin.io.path.createTempDirectory("proc").toFile()
        fun process(pid: Int, ppid: Int, ticks: Int, cmd: String, env: String = "") {
            val d = File(proc, "$pid").apply { mkdirs() }
            File(d, "stat").writeText("$pid (a b) S $ppid 0 0 0 0 0 0 0 0 0 $ticks 0 0 0 0 0 1 0 ${pid * 10} 0\n")
            File(d, "cmdline").writeText(cmd.replace(' ', 0.toChar()))
            File(d, "environ").writeText(env)
            File(d, "statm").writeText("9 256 0 0 0 0 0\n")
        }
        process(1, 0, 500, "app.aemu:vm")
        process(2, 1, 100, "/lib/libqemu.so -L /d/images/abc123/root zygote")
        process(3, 2, 50, "system_server")                      // renamed itself: known by its parent
        process(4, 9, 10, "surfaceflinger", "AEMU64_ROOT=/d/r") // known by its environment
        process(5, 1, 900, "/lib/libbinderd64.so /d/images/abc123/root")
        process(6, 9, 900, "/lib/libqemu.so -L /d/images/zzz999/root")
        val sampler = PerfSampler("abc123", listOf("/d/r"), 1, 100, 4, 4096, proc, File(proc, "none"))
        val first = sampler.sample(1000, true)
        assertEquals(3, first.procs)
        assertNull(first.cpuPercent)
        assertEquals(3L, first.ramUsedMb)
        process(2, 1, 180, "/lib/libqemu.so -L /d/images/abc123/root zygote")
        assertEquals(20, sampler.sample(2000, true).cpuPercent) // 0.8 s of 4 cores in 1 s
        assertNull(sampler.temperature())
        proc.deleteRecursively()
    }
}
