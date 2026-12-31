/* Added for AEmulator Plus, 2026-12-25: CPU, process count, RAM and temperature for the performance overlay. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.io.File

/**
 * Reads this machine's guest processes from /proc. Every guest process is a process of the phone: one is the guest's when
 * its command line or AEMU64_ROOT names this image, or when its parent is a guest process (a fork that renamed itself).
 * The emulator's own helpers (binder, GL server) and other running machines are not counted.
 */
class PerfSampler(
    imageId: String,
    rootPaths: Collection<String>,
    private val selfPid: Int,
    private val ticksPerSecond: Long,
    private val cpus: Int,
    private val pageBytes: Long,
    private val proc: File = File("/proc"),
    private val thermal: File = File("/sys/class/thermal"),
) {
    data class Sample(val cpuPercent: Int?, val procs: Int, val ramUsedMb: Long?)

    private class Stat(val ppid: Int, val ticks: Long, val started: Long)

    private val marker = "/images/$imageId/"
    private val roots = rootPaths.map { "AEMU64_ROOT=$it" }.toSet()
    private var previous: Map<Pair<Int, Long>, Long>? = null
    private var previousAt = 0L
    private var ramMb: Long? = null
    private var ramAt = 0L
    private var sensors: List<File>? = null

    private fun stat(pid: Int): Stat? = runCatching {
        // fields after the name, which may hold spaces: state ppid ... utime(11) stime(12) ... starttime(19)
        val f = File(proc, "$pid/stat").readText().substringAfterLast(')').trim().split(' ')
        Stat(f[1].toInt(), f[11].toLong() + f[12].toLong(), f[19].toLong())
    }.getOrNull()

    private fun text(pid: Int, name: String): String =
        runCatching { String(File(proc, "$pid/$name").readBytes(), Charsets.ISO_8859_1) }.getOrDefault("")

    private fun guestProcesses(): Map<Int, Stat> {
        val all = HashMap<Int, Stat>()
        proc.list()?.forEach { name ->
            val pid = name.toIntOrNull() ?: return@forEach
            if (pid != selfPid) stat(pid)?.let { all[pid] = it }
        }
        val known = HashMap<Int, Boolean>()
        fun isGuest(pid: Int, depth: Int): Boolean {
            known[pid]?.let { return it }
            val s = all[pid] ?: return false
            known[pid] = false
            val cmd = text(pid, "cmdline")
            val program = cmd.substringBefore(0.toChar()).substringAfterLast('/')
            val helper = program.startsWith("libbinderd") || program.startsWith("libglserverd")
            val result = !helper && (cmd.contains(marker) || text(pid, "environ").split(0.toChar()).any { it in roots } ||
                (depth < 32 && isGuest(s.ppid, depth + 1)))
            known[pid] = result
            return result
        }
        return all.filterKeys { isGuest(it, 0) }
    }

    /** PSS shares common pages out between the processes that map them; resident size is the fallback. */
    private fun memoryKb(pid: Int): Long =
        runCatching {
            File(proc, "$pid/smaps_rollup").useLines { l -> l.first { it.startsWith("Pss:") } }.split(Regex("\\s+"))[1].toLong()
        }.getOrNull()
            ?: runCatching { File(proc, "$pid/statm").readText().split(' ')[1].toLong() * pageBytes / 1024 }.getOrDefault(0L)

    /** [nowMs] is a monotonic clock. RAM is read every [RAM_EVERY_MS] only: walking the memory maps is not free. */
    fun sample(nowMs: Long, wantRam: Boolean): Sample {
        val guest = guestProcesses()
        // a pid can be used again: the start time tells the two apart
        val ticks = guest.entries.associate { (pid, s) -> (pid to s.started) to s.ticks }
        val before = previous
        val cpu = if (before == null || nowMs <= previousAt) null else {
            val used = ticks.entries.sumOf { (key, t) -> (t - (before[key] ?: 0L)).coerceAtLeast(0) }
            val available = (nowMs - previousAt) / 1000.0 * ticksPerSecond * cpus
            Math.round(used * 100.0 / available).toInt().coerceIn(0, 100)
        }
        previous = ticks
        previousAt = nowMs
        if (!wantRam) ramMb = null
        else if (ramMb == null || nowMs - ramAt >= RAM_EVERY_MS) {
            ramMb = guest.keys.sumOf { memoryKb(it) } / 1024
            ramAt = nowMs
        }
        return Sample(cpu, guest.size, ramMb)
    }

    /** The middle reading of the phone's CPU / SoC zones in °C, null when the phone does not let an app read one. */
    fun temperature(): Float? {
        val zones = sensors ?: (thermal.listFiles()?.filter { z ->
            z.name.startsWith("thermal_zone") && runCatching { isSocZone(File(z, "type").readText().trim()) }.getOrDefault(false)
        }?.map { File(it, "temp") } ?: emptyList()).also { sensors = it }
        // Not the hottest: some phones list a fixed limit as a zone (95 °C), which would hide every real reading below it.
        return middle(zones.mapNotNull { f -> runCatching { celsius(f.readText().trim().toLong()) }.getOrNull() })
    }

    companion object {
        const val RAM_EVERY_MS = 5000L

        // Not a bare "soc": on Qualcomm that zone is the battery's state of charge.
        private val SOC_ZONE = Regex("^(cpu|soc[-_]|tsens|mtktscpu|apss|x86_pkg_temp|big|mid|little)", RegexOption.IGNORE_CASE)
        private val NOT_A_SENSOR = Regex("step|lmh|bcl|cool|trip|limit|thresh|hotplug|virt|max", RegexOption.IGNORE_CASE)

        fun isSocZone(type: String): Boolean = SOC_ZONE.containsMatchIn(type) && !NOT_A_SENSOR.containsMatchIn(type)

        /** The median, the lower one of two: a few odd zones do not move it. */
        fun middle(values: List<Float>): Float? = values.sorted().getOrNull((values.size - 1) / 2)

        /** Zones report millidegrees, tenths or whole degrees; anything outside 1..150 °C is no temperature. */
        fun celsius(raw: Long): Float? {
            val c = if (raw > 1000) raw / 1000f else if (raw > 200) raw / 10f else raw.toFloat()
            return c.takeIf { it > 1f && it < 150f }
        }
    }
}
