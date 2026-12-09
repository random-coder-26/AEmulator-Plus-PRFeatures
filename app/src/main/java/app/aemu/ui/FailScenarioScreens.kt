/* Added for AEmulator Plus, 2026-12-08: authentic visual screens for simulated VM failure scenarios
 * (Samsung Upload Mode, fatal CP/Modem CrashDump, "Can't load Android system" recovery,
 * Android Verified Boot non-green warning screens, and failed system update screens).
 * GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.aemu.core.ActiveFailScreen
import app.aemu.core.AvbState
import app.aemu.core.FailScenarioPolicy
import app.aemu.core.FailedUpdateStyle
import app.aemu.core.InputService
import app.aemu.core.UploadCause
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Renders the currently active simulated failure screen inside the VM's display container.
 * Scales typography proportionally to the guest screen width so it looks authentic on small
 * legacy panels as well as modern high-res displays.
 */
@Composable
fun FailScenarioScreen(
    screen: ActiveFailScreen,
    keyEvents: Flow<Int>,
    hasRecovery: Boolean,
    onContinueBoot: () -> Unit,
    onReboot: (recovery: Boolean) -> Unit,
    onPowerOff: () -> Unit,
    onWipeDataAndReboot: (realWipe: Boolean) -> Unit,
) {
    BoxWithConstraints(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black),
    ) {
        // Scale text cleanly relative to a ~360dp phone screen so narrow/split-screen panes stay legible.
        val scale = (maxWidth.value / 360f).coerceIn(0.62f, 1.35f)
        fun spScaled(base: Float): TextUnit = (base * scale).sp

        when (screen) {
            is ActiveFailScreen.SamsungUploadMode -> SamsungUploadModeView(
                screen = screen,
                keyEvents = keyEvents,
                spScaled = ::spScaled,
                onReboot = { onReboot(false) },
            )
            is ActiveFailScreen.ModemCrashDump -> ModemCrashDumpView(
                screen = screen,
                keyEvents = keyEvents,
                spScaled = ::spScaled,
                onReboot = { onReboot(false) },
            )
            is ActiveFailScreen.CantLoadAndroidSystem -> CantLoadAndroidSystemView(
                screen = screen,
                keyEvents = keyEvents,
                spScaled = ::spScaled,
                onTryAgain = { onReboot(false) },
                onWipeData = { onWipeDataAndReboot(screen.allowRealDataWipe) },
            )
            is ActiveFailScreen.AvbWarning -> AvbWarningView(
                screen = screen,
                keyEvents = keyEvents,
                hasRecovery = hasRecovery,
                spScaled = ::spScaled,
                onContinue = onContinueBoot,
                onReboot = onReboot,
                onPowerOff = onPowerOff,
            )
            is ActiveFailScreen.FailedUpdate -> FailedUpdateView(
                screen = screen,
                keyEvents = keyEvents,
                hasRecovery = hasRecovery,
                spScaled = ::spScaled,
                onReboot = onReboot,
            )
        }
    }
}

// =========================================================================
// 1. Samsung Upload Mode (RAMDUMP Mode)
// =========================================================================

@Composable
private fun SamsungUploadModeView(
    screen: ActiveFailScreen.SamsungUploadMode,
    keyEvents: Flow<Int>,
    spScaled: (Float) -> TextUnit,
    onReboot: () -> Unit,
) {
    val bannerColor = when (screen.cause) {
        UploadCause.FORCED_UPLOAD -> Color(0xFFD99A00)
        UploadCause.CP_CRASH -> Color(0xFFC6164F)
        else -> Color(0xFFCC1111)
    }
    val bannerTextColor = if (screen.cause == UploadCause.FORCED_UPLOAD) Color.Black else Color.White
    val registers = remember(screen.is64Bit, screen.cause) {
        FailScenarioPolicy.uploadRegisterDump(screen.is64Bit, screen.cause)
    }
    val timestamp = remember(screen.timestampMs) {
        SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(screen.timestampMs))
    }
    var volDownCount by remember { mutableIntStateOf(0) }
    var lastKeyWasVolDown by remember { mutableStateOf(false) }

    LaunchedEffect(keyEvents) {
        keyEvents.collect { code ->
            when (code) {
                InputService.KEY_VOLUMEDOWN -> {
                    lastKeyWasVolDown = true
                    volDownCount++
                }
                InputService.KEY_POWER -> {
                    if (lastKeyWasVolDown) onReboot()
                    lastKeyWasVolDown = false
                }
                else -> lastKeyWasVolDown = false
            }
        }
    }

    val blink by rememberInfiniteTransition(label = "upload-blink").animateFloat(
        initialValue = 1f,
        targetValue = 0.25f,
        animationSpec = infiniteRepeatable(tween(750, easing = LinearEasing), RepeatMode.Reverse),
        label = "blink",
    )

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black)
            .padding(horizontal = 12.dp, vertical = 14.dp)
            .verticalScroll(rememberScrollState()),
    ) {
        // Classic Samsung Upload Mode top status banner
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .background(bannerColor)
                .padding(horizontal = 10.dp, vertical = 7.dp),
        ) {
            Column {
                Text(
                    text = "UPLOAD MODE",
                    color = bannerTextColor,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                    fontSize = spScaled(14f),
                )
                Text(
                    text = screen.cause.banner,
                    color = bannerTextColor,
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                    fontSize = spScaled(11.5f),
                )
            }
        }

        Spacer(Modifier.height(10.dp))

        Text(
            text = "RAMDUMP MODE (ARM${if (screen.is64Bit) "64" else "32"} / SEC DEBUG)",
            color = Color(0xFFFF4D4D),
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Bold,
            fontSize = spScaled(10.5f),
        )
        Spacer(Modifier.height(6.dp))

        val diagLines = buildList {
            add("RST_STAT      : ${screen.cause.rstStat}")
            add("upload_cause  : ${screen.cause.code}")
            add("MODEL         : ${screen.model.ifBlank { "SAMSUNG" }}")
            if (screen.buildId.isNotBlank()) add("BUILD         : ${screen.buildId}")
            add("BASEBAND      : ${screen.baseband}")
            add("SERIAL        : ${screen.serial}")
            add("TIMESTAMP     : $timestamp")
            add("KERNEL        : ${screen.kernel.take(56)}")
        }
        for (line in diagLines) {
            Text(
                text = line,
                color = Color(0xFF8CE6FF),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(9.5f),
                lineHeight = spScaled(13f),
            )
        }

        Spacer(Modifier.height(8.dp))
        Text(
            text = screen.cause.panicLine,
            color = Color(0xFFFFD54F),
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.SemiBold,
            fontSize = spScaled(10f),
            lineHeight = spScaled(13.5f),
        )

        Spacer(Modifier.height(8.dp))
        for (reg in registers) {
            Text(
                text = reg,
                color = Color(0xFFE0E0E0),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(9f),
                lineHeight = spScaled(12.5f),
            )
        }

        Spacer(Modifier.height(12.dp))
        Text(
            text = "Waiting for USB connection (Odin / SDB RAMDUMP)...",
            color = Color(0xFF76FF03).copy(alpha = blink),
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(10f),
        )

        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(12.dp))

        Box(
            modifier = Modifier
                .fillMaxWidth()
                .border(1.dp, Color(0xFF555555))
                .padding(8.dp),
        ) {
            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text(
                    text = "Press Volume Down + Power key to reboot.",
                    color = Color(0xFFCCCCCC),
                    fontFamily = FontFamily.Monospace,
                    fontSize = spScaled(9.5f),
                )
                TerminalActionButton(
                    label = "[ Reboot system now ]",
                    accent = Color(0xFFFF5252),
                    spScaled = spScaled,
                    onClick = onReboot,
                )
            }
        }
    }
}

// =========================================================================
// 2. Fatal Modem / CP CrashDump Screen (Non-Samsung)
// =========================================================================

@Composable
private fun ModemCrashDumpView(
    screen: ActiveFailScreen.ModemCrashDump,
    keyEvents: Flow<Int>,
    spScaled: (Float) -> TextUnit,
    onReboot: () -> Unit,
) {
    val timestamp = remember(screen.timestampMs) {
        SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(screen.timestampMs))
    }
    LaunchedEffect(keyEvents) {
        keyEvents.collect { code ->
            if (code == InputService.KEY_POWER || code == InputService.KEY_ENTER) onReboot()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black)
            .padding(14.dp)
            .verticalScroll(rememberScrollState()),
    ) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .background(Color(0xFFB71C1C))
                .padding(horizontal = 10.dp, vertical = 7.dp),
        ) {
            Text(
                text = "QUALCOMM CRASHDUMP MODE — MODEM (CP) CRASH",
                color = Color.White,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.Bold,
                fontSize = spScaled(11.5f),
            )
        }
        Spacer(Modifier.height(12.dp))
        val lines = listOf(
            "SUBSYSTEM : modem (CP / MPSS)",
            "REASON    : ${screen.reason}",
            "MODEL     : ${screen.model.ifBlank { "Android Device" }}",
            "SOC       : ${screen.soc.ifBlank { "Unknown" }}",
            "BASEBAND  : ${screen.baseband}",
            "TIME      : $timestamp",
            "",
            "[subsys-restart] Fatal error on modem!",
            "[subsys-restart] modem subsystem failure reason:",
            "  err_fatal_handler: CP watchdog / QMI IPC timeout",
            "[ramdump] Modem RAMDUMP ready over USB.",
        )
        for (l in lines) {
            Text(
                text = l,
                color = if (l.startsWith("[subsys")) Color(0xFFFFD54F) else Color(0xFFEEEEEE),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(10f),
                lineHeight = spScaled(14f),
            )
        }
        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(12.dp))
        Text(
            text = "Press Power key or tap below to restart the device.",
            color = Color(0xFFB0B0B0),
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(9.5f),
        )
        Spacer(Modifier.height(6.dp))
        TerminalActionButton(
            label = "[ Reboot device ]",
            accent = Color(0xFFFF8A80),
            spScaled = spScaled,
            onClick = onReboot,
        )
    }
}

// =========================================================================
// 3. "Can't load Android system" Recovery Mode
// =========================================================================

@Composable
private fun CantLoadAndroidSystemView(
    screen: ActiveFailScreen.CantLoadAndroidSystem,
    keyEvents: Flow<Int>,
    spScaled: (Float) -> TextUnit,
    onTryAgain: () -> Unit,
    onWipeData: () -> Unit,
) {
    // 0 = main corrupt prompt ("Try again" / "Factory data reset"), 1 = confirm wipe ("Cancel" / "Factory data reset"), 2 = wiping log
    var stage by remember { mutableIntStateOf(0) }
    var selected by remember { mutableIntStateOf(0) }
    var wipeStep by remember { mutableIntStateOf(0) }

    fun activateSelection() {
        when (stage) {
            0 -> if (selected == 0) onTryAgain() else { stage = 1; selected = 0 }
            1 -> if (selected == 0) { stage = 0; selected = 0 } else { stage = 2 }
        }
    }

    LaunchedEffect(keyEvents) {
        keyEvents.collect { code ->
            if (stage == 2) return@collect
            when (code) {
                InputService.KEY_VOLUMEUP, InputService.KEY_UP -> selected = if (selected == 0) 1 else 0
                InputService.KEY_VOLUMEDOWN, InputService.KEY_DOWN -> selected = if (selected == 1) 0 else 1
                InputService.KEY_POWER, InputService.KEY_ENTER, InputService.KEY_CENTER -> activateSelection()
            }
        }
    }

    LaunchedEffect(stage) {
        if (stage == 2) {
            wipeStep = 1
            delay(500)
            wipeStep = 2
            delay(650)
            wipeStep = 3
            delay(650)
            wipeStep = 4
            delay(700)
            onWipeData()
        }
    }

    val headerYellow = Color(0xFFD4B84A)
    val highlightBlue = Color(0xFF1967D2)
    val brandTag = screen.brand.ifBlank { "Android" }.lowercase(Locale.US)
    val modelTag = screen.model.ifBlank { "generic" }.replace(' ', '_')
    val buildTag = screen.buildId.ifBlank { "AEMU" }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black)
            .padding(horizontal = 12.dp, vertical = 14.dp),
    ) {
        // Authentic stock Android Recovery header
        Text(
            text = "Android Recovery",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(11f),
            lineHeight = spScaled(14.5f),
        )
        Text(
            text = "$brandTag/$modelTag/$modelTag",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(10.5f),
            lineHeight = spScaled(14f),
        )
        Text(
            text = "${screen.release}/$buildTag/${screen.serial.take(8)}",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(10.5f),
            lineHeight = spScaled(14f),
        )
        Text(
            text = "user/release-keys",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(10.5f),
            lineHeight = spScaled(14f),
        )
        Text(
            text = "Use volume up/down and power.",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(10.5f),
            lineHeight = spScaled(14f),
        )

        Spacer(Modifier.height(14.dp))

        when (stage) {
            0 -> {
                Text(
                    text = "Can't load Android system. Your data may be corrupt. If you continue to get this message, you may need to perform a factory data reset and erase all user data stored on this device.",
                    color = Color(0xFFE8E8E8),
                    fontFamily = FontFamily.Monospace,
                    fontSize = spScaled(10.5f),
                    lineHeight = spScaled(15f),
                )
                Spacer(Modifier.height(16.dp))
                RecoveryMenuItem(
                    label = "Try again",
                    selected = selected == 0,
                    highlightColor = highlightBlue,
                    spScaled = spScaled,
                    onClick = { selected = 0; activateSelection() },
                )
                RecoveryMenuItem(
                    label = "Factory data reset",
                    selected = selected == 1,
                    highlightColor = highlightBlue,
                    spScaled = spScaled,
                    onClick = { selected = 1; activateSelection() },
                )
            }
            1 -> {
                Text(
                    text = "Wipe all user data?\nTHIS CAN NOT BE UNDONE!",
                    color = Color(0xFFFF6E6E),
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                    fontSize = spScaled(11f),
                    lineHeight = spScaled(15.5f),
                )
                if (!screen.allowRealDataWipe) {
                    Spacer(Modifier.height(4.dp))
                    Text(
                        text = "(Simulation mode: VM user data will be preserved)",
                        color = Color(0xFF9E9E9E),
                        fontFamily = FontFamily.Monospace,
                        fontSize = spScaled(9f),
                    )
                }
                Spacer(Modifier.height(14.dp))
                RecoveryMenuItem(
                    label = "Cancel",
                    selected = selected == 0,
                    highlightColor = highlightBlue,
                    spScaled = spScaled,
                    onClick = { selected = 0; activateSelection() },
                )
                RecoveryMenuItem(
                    label = "Factory data reset",
                    selected = selected == 1,
                    highlightColor = highlightBlue,
                    spScaled = spScaled,
                    onClick = { selected = 1; activateSelection() },
                )
            }
            else -> {
                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    if (wipeStep >= 1) Text("-- Wiping data...", color = Color(0xFFE0E0E0), fontFamily = FontFamily.Monospace, fontSize = spScaled(10.5f))
                    if (wipeStep >= 2) Text("Formatting /data...", color = Color(0xFFE0E0E0), fontFamily = FontFamily.Monospace, fontSize = spScaled(10.5f))
                    if (wipeStep >= 3) Text("Formatting /cache...", color = Color(0xFFE0E0E0), fontFamily = FontFamily.Monospace, fontSize = spScaled(10.5f))
                    if (wipeStep >= 4) Text(
                        if (screen.allowRealDataWipe) "Data wipe complete. Rebooting..." else "Data wipe complete (simulated). Rebooting...",
                        color = Color(0xFF81C784),
                        fontFamily = FontFamily.Monospace,
                        fontSize = spScaled(10.5f),
                    )
                }
            }
        }

        Spacer(Modifier.weight(1f, fill = true))

        // Bottom recovery log
        Text(
            text = "Supported API: 3",
            color = headerYellow,
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(9.5f),
            lineHeight = spScaled(13f),
        )
        Text(
            text = screen.reason.logLine,
            color = Color(0xFFE57373),
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(9.5f),
            lineHeight = spScaled(13f),
        )
    }
}

@Composable
private fun RecoveryMenuItem(
    label: String,
    selected: Boolean,
    highlightColor: Color,
    spScaled: (Float) -> TextUnit,
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .fillMaxWidth()
            .background(if (selected) highlightColor else Color.Transparent)
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 6.dp),
    ) {
        Text(
            text = label,
            color = if (selected) Color.White else Color(0xFF64B5F6),
            fontFamily = FontFamily.Monospace,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Normal,
            fontSize = spScaled(11.5f),
        )
    }
}

// =========================================================================
// 4. Android Verified Boot (AVB 2.0) Non-Green Warning Screens
// =========================================================================

@Composable
private fun AvbWarningView(
    screen: ActiveFailScreen.AvbWarning,
    keyEvents: Flow<Int>,
    hasRecovery: Boolean,
    spScaled: (Float) -> TextUnit,
    onContinue: () -> Unit,
    onReboot: (recovery: Boolean) -> Unit,
    onPowerOff: () -> Unit,
) {
    val state = screen.state
    val accentColor = when (state) {
        AvbState.YELLOW -> Color(0xFFFBC02D)
        AvbState.ORANGE -> Color(0xFFFB8C00)
        AvbState.RED_CORRUPT, AvbState.RED_NO_OS -> Color(0xFFE53935)
        AvbState.GREEN -> Color(0xFF43A047)
    }

    var paused by remember(screen) { mutableStateOf(false) }
    var remaining by remember(screen) {
        mutableIntStateOf(
            when {
                state.autoContinueSeconds > 0 -> state.autoContinueSeconds
                state.powerOffTimeoutSeconds > 0 -> state.powerOffTimeoutSeconds
                else -> 0
            },
        )
    }

    LaunchedEffect(keyEvents, screen) {
        keyEvents.collect { code ->
            if (code == InputService.KEY_POWER || code == InputService.KEY_ENTER) {
                when (state) {
                    AvbState.YELLOW, AvbState.ORANGE -> paused = !paused
                    AvbState.RED_CORRUPT -> onContinue()
                    AvbState.RED_NO_OS -> onPowerOff()
                    AvbState.GREEN -> onContinue()
                }
            }
        }
    }

    LaunchedEffect(screen, paused) {
        if (paused) return@LaunchedEffect
        while (remaining > 0) {
            delay(1000)
            if (paused) return@LaunchedEffect
            remaining--
        }
        when {
            state.autoContinueSeconds > 0 -> onContinue()
            state.powerOffTimeoutSeconds > 0 -> onPowerOff()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black)
            .padding(horizontal = 24.dp, vertical = 28.dp)
            .verticalScroll(rememberScrollState()),
        horizontalAlignment = Alignment.Start,
    ) {
        Spacer(Modifier.height(12.dp))

        // Authentic AVB warning emblem
        AvbEmblem(
            state = state,
            color = accentColor,
            modifier = Modifier.size(56.dp),
        )

        Spacer(Modifier.height(24.dp))

        val bodyText = when (state) {
            AvbState.YELLOW -> "Your device has loaded a different operating system."
            AvbState.ORANGE -> "The bootloader is unlocked and software integrity cannot be guaranteed. Any data stored on the device may be available to attackers. Do not store any sensitive data on the device."
            AvbState.RED_CORRUPT -> "Your device is corrupt. It can't be trusted and may not work properly."
            AvbState.RED_NO_OS -> "Can't find valid operating system. The device will not start."
            AvbState.GREEN -> "Verified boot succeeded."
        }
        Text(
            text = bodyText,
            color = Color.White,
            fontFamily = FontFamily.SansSerif,
            fontSize = spScaled(14.5f),
            lineHeight = spScaled(20.5f),
        )

        Spacer(Modifier.height(16.dp))
        Text(
            text = "Visit this link on another device:",
            color = Color(0xFFBDBDBD),
            fontFamily = FontFamily.SansSerif,
            fontSize = spScaled(12.5f),
            lineHeight = spScaled(18f),
        )
        Text(
            text = "g.co/ABH",
            color = Color.White,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Medium,
            fontSize = spScaled(13f),
        )

        if (state == AvbState.YELLOW) {
            Spacer(Modifier.height(12.dp))
            Text(
                text = "ID: ${screen.keyFingerprint}",
                color = Color(0xFFBDBDBD),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(12f),
            )
        }

        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(24.dp))

        val promptText = when (state) {
            AvbState.YELLOW, AvbState.ORANGE ->
                if (paused) "Boot paused. Press power key to continue."
                else "Press power key to pause (continuing in ${remaining}s)"
            AvbState.RED_CORRUPT -> "Press power key to continue (powering off in ${remaining}s)"
            AvbState.RED_NO_OS -> "Your device will power off in ${remaining}s."
            AvbState.GREEN -> ""
        }
        Text(
            text = promptText,
            color = accentColor,
            fontFamily = FontFamily.SansSerif,
            fontWeight = FontWeight.Medium,
            fontSize = spScaled(12f),
            lineHeight = spScaled(17f),
        )

        Spacer(Modifier.height(12.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            if (!state.blocksBoot) {
                TerminalActionButton(
                    label = if (screen.isBootGate) "Continue booting" else "Dismiss",
                    accent = accentColor,
                    spScaled = spScaled,
                    onClick = onContinue,
                )
            } else {
                TerminalActionButton(
                    label = "Power off",
                    accent = accentColor,
                    spScaled = spScaled,
                    onClick = onPowerOff,
                )
                if (hasRecovery) {
                    TerminalActionButton(
                        label = "Recovery",
                        accent = Color(0xFFBDBDBD),
                        spScaled = spScaled,
                        onClick = { onReboot(true) },
                    )
                }
            }
        }
    }
}

@Composable
private fun AvbEmblem(state: AvbState, color: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val stroke = Stroke(width = w * 0.08f, cap = StrokeCap.Round, join = StrokeJoin.Round)
        if (state == AvbState.RED_NO_OS || state == AvbState.RED_CORRUPT) {
            // Red octagon / warning shield
            val k = 0.29f
            val path = Path().apply {
                moveTo(w * k, h * 0.08f)
                lineTo(w * (1f - k), h * 0.08f)
                lineTo(w * 0.92f, h * k)
                lineTo(w * 0.92f, h * (1f - k))
                lineTo(w * (1f - k), h * 0.92f)
                lineTo(w * k, h * 0.92f)
                lineTo(w * 0.08f, h * (1f - k))
                lineTo(w * 0.08f, h * k)
                close()
            }
            drawPath(path, color = color, style = stroke)
            drawLine(color, Offset(w * 0.5f, h * 0.28f), Offset(w * 0.5f, h * 0.58f), strokeWidth = w * 0.09f, cap = StrokeCap.Round)
            drawCircle(color, radius = w * 0.055f, center = Offset(w * 0.5f, h * 0.73f))
        } else {
            // Yellow / Orange caution triangle
            val path = Path().apply {
                moveTo(w * 0.5f, h * 0.1f)
                lineTo(w * 0.92f, h * 0.88f)
                lineTo(w * 0.08f, h * 0.88f)
                close()
            }
            drawPath(path, color = color, style = stroke)
            drawLine(color, Offset(w * 0.5f, h * 0.36f), Offset(w * 0.5f, h * 0.62f), strokeWidth = w * 0.085f, cap = StrokeCap.Round)
            drawCircle(color, radius = w * 0.05f, center = Offset(w * 0.5f, h * 0.75f))
        }
    }
}

// =========================================================================
// 5. Failed System Update Screens
// =========================================================================

@Composable
private fun FailedUpdateView(
    screen: ActiveFailScreen.FailedUpdate,
    keyEvents: Flow<Int>,
    hasRecovery: Boolean,
    spScaled: (Float) -> TextUnit,
    onReboot: (recovery: Boolean) -> Unit,
) {
    val resolvedStyle = remember(screen.style, screen.isSamsung) {
        FailScenarioPolicy.resolveUpdateStyle(screen.style, screen.isSamsung)
    }
    var installing by remember(screen) {
        mutableStateOf(screen.simulateProgressFirst && resolvedStyle != FailedUpdateStyle.SAMSUNG_SMART_SWITCH)
    }
    var progress by remember(screen) { mutableFloatStateOf(0.05f) }

    LaunchedEffect(screen, installing) {
        if (!installing) return@LaunchedEffect
        val failAt = if (resolvedStyle == FailedUpdateStyle.AB_SLOT_FAIL) 0.48f else 0.31f
        while (progress < failAt) {
            delay(120)
            progress = (progress + 0.03f).coerceAtMost(failAt)
        }
        delay(550)
        installing = false
    }

    LaunchedEffect(keyEvents, installing) {
        keyEvents.collect { code ->
            if (!installing && (code == InputService.KEY_POWER || code == InputService.KEY_ENTER)) {
                onReboot(false)
            }
        }
    }

    if (installing) {
        val bg = if (resolvedStyle == FailedUpdateStyle.SAMSUNG_UPDATE_ERROR) Color(0xFF0E7C90) else Color.Black
        val spin by rememberInfiniteTransition(label = "update-gear").animateFloat(
            initialValue = 0f,
            targetValue = 360f,
            animationSpec = infiniteRepeatable(tween(2400, easing = LinearEasing)),
            label = "spin",
        )
        Column(
            modifier = Modifier
                .fillMaxSize()
                .background(bg)
                .padding(24.dp),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            UpdateGearIcon(angle = spin, tint = Color.White, modifier = Modifier.size(84.dp))
            Spacer(Modifier.height(22.dp))
            Text(
                text = "Installing system update...",
                color = Color.White,
                fontFamily = FontFamily.SansSerif,
                fontWeight = FontWeight.Medium,
                fontSize = spScaled(15f),
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(14.dp))
            LinearProgressIndicator(
                progress = { progress },
                modifier = Modifier.fillMaxWidth(0.75f).height(6.dp),
                color = Color(0xFF80DEEA),
                trackColor = Color.White.copy(alpha = 0.25f),
            )
            Spacer(Modifier.height(8.dp))
            Text(
                text = "${(progress * 100).toInt()}%",
                color = Color.White.copy(alpha = 0.85f),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(11.5f),
            )
        }
        return
    }

    when (resolvedStyle) {
        FailedUpdateStyle.SAMSUNG_SMART_SWITCH -> SamsungSmartSwitchErrorView(
            screen = screen,
            spScaled = spScaled,
            onReboot = { onReboot(false) },
        )
        FailedUpdateStyle.AB_SLOT_FAIL -> AbSlotFailUpdateView(
            screen = screen,
            hasRecovery = hasRecovery,
            spScaled = spScaled,
            onReboot = onReboot,
        )
        else -> DeadAndroidErrorView(
            screen = screen,
            samsungBlue = resolvedStyle == FailedUpdateStyle.SAMSUNG_UPDATE_ERROR,
            hasRecovery = hasRecovery,
            spScaled = spScaled,
            onReboot = onReboot,
        )
    }
}

@Composable
private fun DeadAndroidErrorView(
    screen: ActiveFailScreen.FailedUpdate,
    samsungBlue: Boolean,
    hasRecovery: Boolean,
    spScaled: (Float) -> TextUnit,
    onReboot: (recovery: Boolean) -> Unit,
) {
    val bg = if (samsungBlue) Color(0xFF0E7C90) else Color.Black
    val robotColor = if (samsungBlue) Color.White else Color(0xFFA4C639)

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(bg)
            .padding(horizontal = 20.dp, vertical = 22.dp)
            .verticalScroll(rememberScrollState()),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Spacer(Modifier.weight(0.6f, fill = true))
        DeadAndroidRobot(robotColor = robotColor, modifier = Modifier.size(116.dp))
        Spacer(Modifier.height(16.dp))
        Text(
            text = "Error!",
            color = Color.White,
            fontFamily = FontFamily.SansSerif,
            fontWeight = FontWeight.Bold,
            fontSize = spScaled(20f),
        )
        Spacer(Modifier.height(6.dp))
        Text(
            text = screen.reason.code,
            color = Color(0xFFFFCDD2),
            fontFamily = FontFamily.Monospace,
            fontSize = spScaled(11f),
        )
        Spacer(Modifier.height(16.dp))
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .background(Color.Black.copy(alpha = if (samsungBlue) 0.35f else 0.6f), RoundedCornerShape(6.dp))
                .padding(10.dp),
        ) {
            Text(
                text = screen.reason.detail,
                color = Color(0xFFE0E0E0),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(9.5f),
                lineHeight = spScaled(13.5f),
            )
        }
        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(14.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            TerminalActionButton(
                label = "Reboot system now",
                accent = Color.White,
                spScaled = spScaled,
                onClick = { onReboot(false) },
            )
            if (hasRecovery) {
                TerminalActionButton(
                    label = "Recovery",
                    accent = Color(0xFFCFD8DC),
                    spScaled = spScaled,
                    onClick = { onReboot(true) },
                )
            }
        }
    }
}

@Composable
private fun SamsungSmartSwitchErrorView(
    screen: ActiveFailScreen.FailedUpdate,
    spScaled: (Float) -> TextUnit,
    onReboot: () -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0xFF00838F))
            .padding(horizontal = 16.dp, vertical = 16.dp)
            .verticalScroll(rememberScrollState()),
    ) {
        // Classic Samsung Odin status block in the upper left
        Text(
            text = "ODIN MODE",
            color = Color(0xFFFF5252),
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Bold,
            fontSize = spScaled(10.5f),
        )
        val odinLines = listOf(
            "PRODUCT NAME: ${screen.model.ifBlank { "SM-G930U" }}",
            "CURRENT BINARY: Samsung Official",
            "SYSTEM STATUS: Official",
            "KNOX WARRANTY VOID: 0x0",
            "SW REV. CHECK FAIL: ${screen.reason.code}",
        )
        for (l in odinLines) {
            Text(
                text = l,
                color = Color.White,
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(9f),
                lineHeight = spScaled(12.5f),
            )
        }

        Spacer(Modifier.weight(0.8f, fill = true))

        // Center warning graphic + Smart Switch message
        Column(
            modifier = Modifier.fillMaxWidth(),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            AvbEmblem(
                state = AvbState.YELLOW,
                color = Color.White,
                modifier = Modifier.size(64.dp),
            )
            Spacer(Modifier.height(18.dp))
            Text(
                text = "An error has occurred while updating the device software. Use the Emergency recovery function in the Smart Switch PC software.",
                color = Color.White,
                fontFamily = FontFamily.SansSerif,
                fontSize = spScaled(12.5f),
                lineHeight = spScaled(18f),
                textAlign = TextAlign.Center,
            )
        }

        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(14.dp))

        Column(
            modifier = Modifier.fillMaxWidth(),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(
                text = "Press Volume Down + Power key to reboot",
                color = Color.White.copy(alpha = 0.85f),
                fontFamily = FontFamily.SansSerif,
                fontSize = spScaled(10f),
            )
            TerminalActionButton(
                label = "Reboot device",
                accent = Color.White,
                spScaled = spScaled,
                onClick = onReboot,
            )
        }
    }
}

@Composable
private fun AbSlotFailUpdateView(
    screen: ActiveFailScreen.FailedUpdate,
    hasRecovery: Boolean,
    spScaled: (Float) -> TextUnit,
    onReboot: (recovery: Boolean) -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0xFF121212))
            .padding(22.dp)
            .verticalScroll(rememberScrollState()),
    ) {
        Spacer(Modifier.height(14.dp))
        AvbEmblem(state = AvbState.RED_CORRUPT, color = Color(0xFFEF5350), modifier = Modifier.size(48.dp))
        Spacer(Modifier.height(16.dp))
        Text(
            text = "Couldn't update",
            color = Color.White,
            fontFamily = FontFamily.SansSerif,
            fontWeight = FontWeight.SemiBold,
            fontSize = spScaled(19f),
        )
        Spacer(Modifier.height(6.dp))
        Text(
            text = "Installation problem. Your device could not apply the Android ${screen.release} update and will revert to the previous boot slot.",
            color = Color(0xFFBDBDBD),
            fontFamily = FontFamily.SansSerif,
            fontSize = spScaled(12f),
            lineHeight = spScaled(17.5f),
        )
        Spacer(Modifier.height(16.dp))
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .background(Color(0xFF1E1E1E), RoundedCornerShape(8.dp))
                .border(1.dp, Color(0xFF333333), RoundedCornerShape(8.dp))
                .padding(12.dp),
        ) {
            Text(
                text = "Error: ${screen.reason.code}\n\n${screen.reason.detail}",
                color = Color(0xFFCFD8DC),
                fontFamily = FontFamily.Monospace,
                fontSize = spScaled(9.5f),
                lineHeight = spScaled(14f),
            )
        }
        Spacer(Modifier.weight(1f, fill = true))
        Spacer(Modifier.height(16.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            TerminalActionButton(
                label = "Reboot to previous slot",
                accent = Color(0xFF80CBC4),
                spScaled = spScaled,
                onClick = { onReboot(false) },
            )
            if (hasRecovery) {
                TerminalActionButton(
                    label = "Recovery",
                    accent = Color(0xFFB0BEC5),
                    spScaled = spScaled,
                    onClick = { onReboot(true) },
                )
            }
        }
    }
}

@Composable
private fun DeadAndroidRobot(robotColor: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        // Lying-down Android robot silhouette
        // Head (left dome)
        drawArc(
            color = robotColor,
            startAngle = 90f,
            sweepAngle = 180f,
            useCenter = true,
            topLeft = Offset(w * 0.08f, h * 0.36f),
            size = Size(w * 0.28f, h * 0.42f),
        )
        // Antennae
        drawLine(robotColor, Offset(w * 0.14f, h * 0.44f), Offset(w * 0.06f, h * 0.36f), strokeWidth = w * 0.03f, cap = StrokeCap.Round)
        drawLine(robotColor, Offset(w * 0.14f, h * 0.70f), Offset(w * 0.06f, h * 0.78f), strokeWidth = w * 0.03f, cap = StrokeCap.Round)
        // Body (horizontal torso)
        drawRoundRect(
            color = robotColor,
            topLeft = Offset(w * 0.26f, h * 0.38f),
            size = Size(w * 0.46f, h * 0.38f),
            cornerRadius = CornerRadius(w * 0.06f, w * 0.06f),
        )
        // Open chest panel hatch (cutout)
        drawRoundRect(
            color = Color(0xFF1A1A1A),
            topLeft = Offset(w * 0.37f, h * 0.44f),
            size = Size(w * 0.24f, h * 0.24f),
            cornerRadius = CornerRadius(w * 0.03f, w * 0.03f),
        )
        // Legs on right
        drawRoundRect(robotColor, Offset(w * 0.74f, h * 0.43f), Size(w * 0.17f, h * 0.10f), CornerRadius(w * 0.04f, w * 0.04f))
        drawRoundRect(robotColor, Offset(w * 0.74f, h * 0.60f), Size(w * 0.17f, h * 0.10f), CornerRadius(w * 0.04f, w * 0.04f))
        // Red warning triangle emerging from the open chest
        val tri = Path().apply {
            moveTo(w * 0.49f, h * 0.12f)
            lineTo(w * 0.67f, h * 0.44f)
            lineTo(w * 0.31f, h * 0.44f)
            close()
        }
        drawPath(tri, color = Color(0xFFE53935))
        drawLine(Color.White, Offset(w * 0.49f, h * 0.22f), Offset(w * 0.49f, h * 0.33f), strokeWidth = w * 0.035f, cap = StrokeCap.Round)
        drawCircle(Color.White, radius = w * 0.022f, center = Offset(w * 0.49f, h * 0.39f))
    }
}

@Composable
private fun UpdateGearIcon(angle: Float, tint: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val c = Offset(size.width / 2f, size.height / 2f)
        val r = size.minDimension * 0.32f
        rotate(angle, pivot = c) {
            for (i in 0 until 8) {
                rotate(i * 45f, pivot = c) {
                    drawRoundRect(
                        color = tint,
                        topLeft = Offset(c.x - size.minDimension * 0.06f, c.y - r - size.minDimension * 0.11f),
                        size = Size(size.minDimension * 0.12f, size.minDimension * 0.16f),
                        cornerRadius = CornerRadius(4f, 4f),
                    )
                }
            }
            drawCircle(color = tint, radius = r, center = c, style = Stroke(width = size.minDimension * 0.11f))
        }
    }
}

@Composable
private fun TerminalActionButton(
    label: String,
    accent: Color,
    spScaled: (Float) -> TextUnit,
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .border(1.dp, accent.copy(alpha = 0.8f), RoundedCornerShape(4.dp))
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
    ) {
        Text(
            text = label,
            color = accent,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.SemiBold,
            fontSize = spScaled(10.5f),
        )
    }
}
