/* Added for AEmulator Plus, 2026-12-25: the performance overlay on the guest screen and its settings. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import android.os.SystemClock
import android.system.Os
import android.system.OsConstants
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.absoluteOffset
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Checkbox
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.AbsoluteAlignment
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.aemu.BuildConfig
import app.aemu.R
import app.aemu.core.FrameMeter
import app.aemu.core.GuestRunner
import app.aemu.core.GuestVm
import app.aemu.core.HostName
import app.aemu.core.HostNames
import app.aemu.core.PerfItem
import app.aemu.core.PerfMode
import app.aemu.core.PerfSampler
import app.aemu.core.PerfStats
import app.aemu.core.PerfText
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext

private val HOST_ITEMS = setOf(PerfItem.HOST_MODEL, PerfItem.HOST_CPU, PerfItem.HOST_GPU)

/** The slightly see-through dark grey block. It takes no touches: they go on to the guest. */
@Composable
private fun PerfBlock(lines: List<String>, modifier: Modifier = Modifier) {
    Column(modifier.background(Color(0xB3303030), RoundedCornerShape(4.dp)).padding(horizontal = 6.dp, vertical = 4.dp)) {
        lines.forEach { Text(it, color = Color.White, fontFamily = FontFamily.Monospace, fontSize = 11.sp, lineHeight = 14.sp, maxLines = 1) }
    }
}

/** The overlay over a running guest, in the top left corner of its screen ([left], [top]); refreshed once a second. */
@Composable
internal fun PerfOverlay(vm: GuestVm, guest: GuestScreen, shown: Set<PerfItem>, left: Int, top: Int) {
    var stats by remember { mutableStateOf(PerfStats()) }
    val meter = remember(guest) { FrameMeter() }
    val frames = PerfItem.FPS in shown || PerfItem.FRAME_TIME in shown
    DisposableEffect(guest, frames) {
        if (frames) {
            guest.bridgeFrames = { if (vm.glInApp) dev.lk.m7sense.GlBridge.frames() else 0L }
            guest.meter = meter
        }
        onDispose { guest.meter = null }
    }
    LaunchedEffect(vm, shown) {
        val sampler = PerfSampler(vm.img.id, listOf(vm.paths.root.absolutePath, vm.paths.root.canonicalPath), android.os.Process.myPid(),
            Os.sysconf(OsConstants._SC_CLK_TCK), Os.sysconf(OsConstants._SC_NPROCESSORS_CONF).toInt(), Os.sysconf(OsConstants._SC_PAGESIZE))
        val total = if (PerfItem.RAM in shown) GuestRunner.guestRamMb(vm.img.api, vm.settings.ramMb).toLong() else null
        val processes = PerfItem.CPU in shown || PerfItem.PROCS in shown || PerfItem.RAM in shown
        val host = if (shown.any { it in HOST_ITEMS }) withContext(Dispatchers.IO) { HostNames.current } else null
        while (true) {
            stats = withContext(Dispatchers.IO) {
                val now = SystemClock.uptimeMillis()
                val p = if (processes) sampler.sample(now, PerfItem.RAM in shown) else null
                val (fps, frameMs) = meter.read(SystemClock.uptimeMillis())
                PerfStats(fps, frameMs, p?.cpuPercent, p?.procs, p?.ramUsedMb, total,
                    if (PerfItem.TEMP in shown) sampler.temperature() else null,
                    host?.model, host?.cpu, host?.gpu)
            }
            delay(1000)
        }
    }
    Box(Modifier.fillMaxWidth()) {
        PerfBlock(PerfText.lines(shown, stats, BuildConfig.VERSION_NAME),
            Modifier.align(AbsoluteAlignment.TopLeft).absoluteOffset { IntOffset(left, top) }.padding(4.dp))
    }
}

private fun modeLabel(mode: PerfMode?) = when (mode) {
    null -> R.string.perf_mode_default
    PerfMode.OFF -> R.string.perf_mode_off
    PerfMode.FPS -> R.string.perf_mode_fps
    PerfMode.FULL -> R.string.perf_mode_full
    PerfMode.MANUAL -> R.string.perf_mode_manual
}

private fun itemLabel(item: PerfItem) = when (item) {
    PerfItem.TITLE -> R.string.perf_item_title
    PerfItem.HOST_MODEL -> R.string.perf_item_host_model
    PerfItem.HOST_CPU -> R.string.perf_item_host_cpu
    PerfItem.HOST_GPU -> R.string.perf_item_host_gpu
    PerfItem.FPS -> R.string.perf_item_fps
    PerfItem.FRAME_TIME -> R.string.perf_item_frame_time
    PerfItem.CPU -> R.string.perf_item_cpu
    PerfItem.PROCS -> R.string.perf_item_procs
    PerfItem.RAM -> R.string.perf_item_ram
    PerfItem.TEMP -> R.string.perf_item_temp
}

/**
 * The mode picker, the checkboxes of "Manual" and an example of the result. [followsDefault]: one system's setting, which can
 * be left on "Default" (a null [mode]).
 */
@Composable
internal fun PerfOverlaySetting(mode: PerfMode?, items: Set<PerfItem>, followsDefault: Boolean, set: (PerfMode?, Set<PerfItem>) -> Unit) {
    var open by remember { mutableStateOf(false) }
    ListItem(
        headlineContent = { Text(stringResource(R.string.perf_title)) },
        supportingContent = { Text(stringResource(R.string.perf_sub)) },
        trailingContent = {
            Box {
                TextButton(onClick = { open = true }) { Text(stringResource(modeLabel(mode))) }
                DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
                    val options: List<PerfMode?> = if (followsDefault) listOf(null) + PerfMode.entries else PerfMode.entries
                    for (m in options) DropdownMenuItem(text = { Text(stringResource(modeLabel(m))) }, onClick = { open = false; set(m, items) })
                }
            }
        },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
        modifier = Modifier.fillMaxWidth(),
    )
    if (mode == PerfMode.MANUAL) PerfItem.entries.forEach { item ->
        val on = item in items
        Row(Modifier.fillMaxWidth().clickable { set(mode, if (on) items - item else items + item) }.padding(start = 16.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Checkbox(checked = on, onCheckedChange = { set(mode, if (it) items + item else items - item) })
            Text(stringResource(itemLabel(item)), style = MaterialTheme.typography.bodyMedium)
        }
    }
    if (mode != null && mode != PerfMode.OFF) {
        val shown = app.aemu.core.PerfConfig(mode, items).shown
        val readable = remember { PerfSampler("", emptyList(), 0, 1, 1, 1).temperature() != null }
        // the names are this phone's own; the figures are made up
        val host by produceState<HostName?>(null) { value = withContext(Dispatchers.IO) { HostNames.current } }
        val example = PerfText.EXAMPLE.copy(hostModel = host?.model, hostCpu = host?.cpu, hostGpu = host?.gpu)
            .let { if (readable) it else it.copy(tempC = null) }
        val lines = PerfText.lines(shown, example, BuildConfig.VERSION_NAME)
        Text(stringResource(R.string.perf_example), style = MaterialTheme.typography.labelMedium, modifier = Modifier.padding(start = 16.dp, top = 4.dp, bottom = 4.dp))
        if (lines.isNotEmpty()) PerfBlock(lines, Modifier.padding(start = 16.dp, bottom = 8.dp))
        if (PerfItem.TEMP in shown && !readable) Text(stringResource(R.string.perf_no_temp),
            style = MaterialTheme.typography.bodySmall, modifier = Modifier.padding(start = 16.dp, bottom = 8.dp))
    }
}
