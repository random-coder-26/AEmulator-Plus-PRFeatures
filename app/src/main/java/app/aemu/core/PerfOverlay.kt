/* Added for AEmulator Plus, 2026-12-25: performance overlay (modes, lines, frame meter). GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.util.Locale

enum class PerfMode(val id: String) {
    OFF("off"), FPS("fps"), FULL("full"), MANUAL("manual");

    companion object {
        /** null for "default" (follow the app-wide choice) and for anything unknown. */
        fun parse(id: String?): PerfMode? = entries.firstOrNull { it.id == id }
    }
}

/** The things the overlay can show, in the order it shows them. */
enum class PerfItem(val id: String) {
    TITLE("title"), HOST_MODEL("hostmodel"), HOST_CPU("hostcpu"), HOST_GPU("hostgpu"), FPS("fps"), FRAME_TIME("frametime"), CPU("cpu"), PROCS("procs"), RAM("ram"), TEMP("temp");

    companion object {
        val ALL: Set<PerfItem> = entries.toSet()
        fun parse(text: String?): Set<PerfItem> =
            if (text == null) ALL else text.split(',').mapNotNullTo(LinkedHashSet()) { id -> entries.firstOrNull { it.id == id } }
        fun encode(items: Set<PerfItem>): String = entries.filter { it in items }.joinToString(",") { it.id }
    }
}

/** What is in effect: [items] is only read in [PerfMode.MANUAL]. */
data class PerfConfig(val mode: PerfMode = PerfMode.OFF, val items: Set<PerfItem> = PerfItem.ALL) {
    val shown: Set<PerfItem> get() = when (mode) {
        PerfMode.OFF -> emptySet()
        PerfMode.FPS -> setOf(PerfItem.FPS)
        PerfMode.FULL -> PerfItem.ALL
        PerfMode.MANUAL -> items
    }

    companion object {
        /** A system's own choice wins; "default" follows the app-wide one. */
        fun resolve(vmMode: String, vmItems: String, global: PerfConfig): PerfConfig =
            PerfMode.parse(vmMode)?.let { PerfConfig(it, PerfItem.parse(vmItems)) } ?: global
    }
}

/** One reading; a null value was not measured or cannot be read. */
data class PerfStats(
    val fps: Int? = null,
    val frameMs: Int? = null,
    val cpuPercent: Int? = null,
    val procs: Int? = null,
    val ramUsedMb: Long? = null,
    val ramTotalMb: Long? = null,
    val tempC: Float? = null,
    val hostModel: String? = null,
    val hostCpu: String? = null,
    val hostGpu: String? = null,
)

object PerfText {
    val EXAMPLE = PerfStats(41, 15, 38, 10, 2411, 6144, 38.1f, "OnePlus Ace 6T", "Qualcomm SM8845", "Adreno (TM) 829")

    fun lines(shown: Set<PerfItem>, s: PerfStats, version: String): List<String> {
        fun row(vararg parts: String?) = parts.filterNotNull().joinToString(" | ").takeIf { it.isNotEmpty() }
        fun part(item: PerfItem, text: () -> String) = if (item in shown) text() else null
        fun n(v: Any?) = v?.toString() ?: "--"
        return listOfNotNull(
            part(PerfItem.TITLE) { "AEmulator Plus $version" },
            s.hostModel?.let { m -> part(PerfItem.HOST_MODEL) { m } },
            row(s.hostCpu?.let { c -> part(PerfItem.HOST_CPU) { c } }, s.hostGpu?.let { g -> part(PerfItem.HOST_GPU) { g } }),
            row(part(PerfItem.FPS) { "${n(s.fps)} FPS" }, part(PerfItem.FRAME_TIME) { "${n(s.frameMs)}ms" }),
            row(part(PerfItem.CPU) { "${n(s.cpuPercent)}% CPU" }, part(PerfItem.PROCS) { "${n(s.procs)} procs" }),
            part(PerfItem.RAM) { "${n(s.ramUsedMb)}/${n(s.ramTotalMb)}MB RAM" },
            // no readable sensor: the line is left out
            s.tempC?.let { t -> part(PerfItem.TEMP) { String.format(Locale.ROOT, "%.1f°C temp", t) } },
        )
    }
}

/**
 * Turns a running count of screen updates into "frames per second" and "time between updates".
 * The screen thread feeds [count]; the overlay reads [read].
 */
class FrameMeter {
    private class Step(val at: Long, val frames: Long, val gap: Float?)
    private val steps = ArrayDeque<Step>()
    private var last = -1L
    private var lastAt = 0L

    @Synchronized fun count(total: Long, now: Long) {
        // the first reading, or a counter that started over (the guest restarted)
        if (last < 0 || total < last) { last = total; lastAt = 0L; return }
        val n = total - last
        if (n == 0L) return
        last = total
        // a long pause is an idle screen, not a slow frame
        val gap = if (lastAt > 0 && now - lastAt <= IDLE_MS) (now - lastAt).toFloat() / n else null
        lastAt = now
        steps.addLast(Step(now, n, gap))
        trim(now)
    }

    /** Frames in the last second, and the median time between them (null on a still screen). */
    @Synchronized fun read(now: Long): Pair<Int, Int?> {
        trim(now)
        val gaps = steps.mapNotNull { it.gap }.sorted()
        return steps.sumOf { it.frames }.toInt() to gaps.getOrNull(gaps.size / 2)?.let { Math.round(it) }
    }

    private fun trim(now: Long) { while (steps.isNotEmpty() && now - steps.first().at >= WINDOW_MS) steps.removeFirst() }

    private companion object { const val WINDOW_MS = 1000L; const val IDLE_MS = 250L }
}
