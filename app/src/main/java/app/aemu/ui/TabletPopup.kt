/* Added for AEmulator Plus: tablet and unfolded-foldable layout helpers and resizable popup containers. GPL-3.0. */
package app.aemu.ui

import android.content.res.Configuration
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CloseFullscreen
import androidx.compose.material.icons.rounded.DragHandle
import androidx.compose.material.icons.rounded.OpenInFull
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import app.aemu.AppPrefs
import app.aemu.R
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Pure sizing and form-factor rules for tablets and unfolded foldables (tested on JVM without Android).
 */
internal object TabletUiPolicy {
    const val TABLET_MIN_DP = 600
    const val POPUP_MIN_WIDTH_DP = 600
    const val POPUP_MIN_HEIGHT_DP = 500
    const val CATALOG_GRID_MIN_WIDTH_DP = 600
    const val POPUP_MIN_FRACTION = 0.50f
    const val POPUP_MAX_FRACTION = 0.98f

    /** True on tablets and unfolded foldables; false on phones (including landscape) and folded foldables. */
    fun isTabletOrUnfolded(screenWidthDp: Int, screenHeightDp: Int): Boolean =
        minOf(screenWidthDp, screenHeightDp) >= TABLET_MIN_DP

    /** True when the current window is a tablet/unfolded screen with enough room to float a resizable popup. */
    fun canUsePopup(isTablet: Boolean, popupEnabled: Boolean, availableWidthDp: Int, availableHeightDp: Int): Boolean =
        isTablet && popupEnabled && availableWidthDp >= POPUP_MIN_WIDTH_DP && availableHeightDp >= POPUP_MIN_HEIGHT_DP

    /** True when the ROM catalog has enough width (enlarged popup or full screen) to switch to a multi-row grid. */
    fun canSwitchCatalogMultiColumn(isTablet: Boolean, inPopup: Boolean, containerWidthDp: Int): Boolean =
        isTablet && (!inPopup || containerWidthDp >= CATALOG_GRID_MIN_WIDTH_DP)

    /** Expanded VM settings are the default on tablets/unfolded foldables unless the user explicitly changed the default. */
    fun resolveVmSettingsExpandedDefault(manualOverride: Boolean?, isTablet: Boolean): Boolean =
        manualOverride ?: isTablet

    /** Centered symmetric drag resize: moving the handle by [deltaPx] shifts both edges so the edge tracks the pointer. */
    fun applyResizeDelta(currentFraction: Float, deltaPx: Float, containerPx: Float): Float {
        if (containerPx <= 0f) return currentFraction.coerceIn(POPUP_MIN_FRACTION, POPUP_MAX_FRACTION)
        return (currentFraction + (deltaPx * 2f) / containerPx).coerceIn(POPUP_MIN_FRACTION, POPUP_MAX_FRACTION)
    }
}

internal fun isTabletOrUnfolded(config: Configuration): Boolean =
    TabletUiPolicy.isTabletOrUnfolded(config.screenWidthDp, config.screenHeightDp)

@Composable
internal fun isTabletOrUnfolded(): Boolean = isTabletOrUnfolded(LocalConfiguration.current)

/**
 * Current presentation state of a screen hosted in [TabletActivityPopupContainer] or [TabletDialogPopupContainer].
 * [inPopup]: currently floating in a resizable window (false on phones, when popups are disabled, or while full-screened).
 * [canToggleFullscreen]: true whenever this popup can switch between floating popup and full screen for this session only.
 */
internal class TabletPopupState(
    val inPopup: Boolean,
    val canToggleFullscreen: Boolean,
    val isFullscreen: Boolean,
    val containerWidth: Dp,
    val onToggleFullscreen: () -> Unit,
)

/** Top-bar action button that switches a single tablet popup to full screen (and back) without changing the default. */
@Composable
internal fun PopupFullscreenButton(popup: TabletPopupState) {
    if (!popup.canToggleFullscreen) return
    IconButton(onClick = popup.onToggleFullscreen) {
        if (popup.isFullscreen) {
            Icon(Icons.Rounded.CloseFullscreen, stringResource(R.string.popup_exit_fullscreen))
        } else {
            Icon(Icons.Rounded.OpenInFull, stringResource(R.string.popup_fullscreen))
        }
    }
}

/**
 * Resizable popup container for Activities styled with `Theme.AEmulator.Popup` (App Settings, ROM catalog).
 * Shows a dimmed scrim behind the popup so the home screen stays visible; fills the screen opaquely when full-screen.
 */
@Composable
internal fun TabletActivityPopupContainer(
    popupEnabled: Boolean,
    onDismiss: () -> Unit,
    defaultWidthFraction: Float = 0.78f,
    defaultHeightFraction: Float = 0.84f,
    content: @Composable (TabletPopupState) -> Unit,
) {
    ResizablePopupHost(
        popupEnabled = popupEnabled,
        drawScrim = true,
        onOutsideDismiss = onDismiss,
        defaultWidthFraction = defaultWidthFraction,
        defaultHeightFraction = defaultHeightFraction,
        content = content,
    )
}

/**
 * Resizable popup container for full-screen Dialogs (file picker, VM file browser, folder chooser, activity picker).
 * Relies on the Dialog window's own dim behind it to avoid double-dimming, while tapping outside dismisses cleanly.
 */
@Composable
internal fun TabletDialogPopupContainer(
    onBackPress: () -> Unit,
    onOutsideDismiss: () -> Unit = onBackPress,
    useVmWindowConfig: Boolean = false,
    popupEnabled: Boolean? = null,
    defaultWidthFraction: Float = 0.78f,
    defaultHeightFraction: Float = 0.84f,
    content: @Composable (TabletPopupState) -> Unit,
) {
    val ctx = LocalContext.current
    val enabled = popupEnabled ?: remember { AppPrefs.tabletPopupMenus(ctx) }
    val inSplitPane = LocalPanePos.current != null
    Dialog(
        onDismissRequest = onBackPress,
        properties = DialogProperties(usePlatformDefaultWidth = false, decorFitsSystemWindows = false),
    ) {
        if (useVmWindowConfig || inSplitPane) VmDialogWindowConfig()
        ResizablePopupHost(
            popupEnabled = enabled,
            drawScrim = false,
            onOutsideDismiss = onOutsideDismiss,
            defaultWidthFraction = defaultWidthFraction,
            defaultHeightFraction = defaultHeightFraction,
            content = content,
        )
    }
}

@Composable
private fun ResizablePopupHost(
    popupEnabled: Boolean,
    drawScrim: Boolean,
    onOutsideDismiss: () -> Unit,
    defaultWidthFraction: Float,
    defaultHeightFraction: Float,
    content: @Composable (TabletPopupState) -> Unit,
) {
    val isTablet = isTabletOrUnfolded()
    var forceFullscreen by rememberSaveable { mutableStateOf(false) }
    var widthFraction by rememberSaveable { mutableFloatStateOf(defaultWidthFraction) }
    var heightFraction by rememberSaveable { mutableFloatStateOf(defaultHeightFraction) }

    BoxWithConstraints(Modifier.fillMaxSize()) {
        val availW = maxWidth
        val availH = maxHeight
        val canPopup = TabletUiPolicy.canUsePopup(
            isTablet = isTablet,
            popupEnabled = popupEnabled,
            availableWidthDp = availW.value.roundToInt(),
            availableHeightDp = availH.value.roundToInt(),
        )
        val inPopup = canPopup && !forceFullscreen
        val popupWidth = if (inPopup) (availW * widthFraction).coerceIn(420.dp.coerceAtMost(availW), availW) else availW
        val state = TabletPopupState(
            inPopup = inPopup,
            canToggleFullscreen = canPopup,
            isFullscreen = canPopup && forceFullscreen,
            containerWidth = popupWidth,
            onToggleFullscreen = { forceFullscreen = !forceFullscreen },
        )

        if (inPopup) {
            val density = LocalDensity.current
            val availWPx = with(density) { availW.toPx() }
            val availHPx = with(density) { availH.toPx() }
            val scrimInteraction = remember { MutableInteractionSource() }
            val surfaceInteraction = remember { MutableInteractionSource() }
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .then(if (drawScrim) Modifier.background(Color.Black.copy(alpha = 0.45f)) else Modifier)
                    .clickable(interactionSource = scrimInteraction, indication = null, onClick = onOutsideDismiss)
                    .safeDrawingPadding()
                    .padding(12.dp),
                contentAlignment = Alignment.Center,
            ) {
                Surface(
                    shape = MaterialTheme.shapes.extraLarge,
                    tonalElevation = 6.dp,
                    shadowElevation = 12.dp,
                    border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f)),
                    color = MaterialTheme.colorScheme.surface,
                    modifier = Modifier
                        .fillMaxWidth(widthFraction)
                        .fillMaxHeight(heightFraction)
                        .widthIn(min = 420.dp.coerceAtMost(availW))
                        .heightIn(min = 380.dp.coerceAtMost(availH))
                        .clickable(interactionSource = surfaceInteraction, indication = null, onClick = {}),
                ) {
                    Column(Modifier.fillMaxSize()) {
                        Box(Modifier.weight(1f).fillMaxWidth()) {
                            content(state)
                        }
                        HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
                        PopupResizeBar(
                            widthFraction = widthFraction,
                            heightFraction = heightFraction,
                            onDrag = { dx, dy ->
                                widthFraction = TabletUiPolicy.applyResizeDelta(widthFraction, dx, availWPx)
                                heightFraction = TabletUiPolicy.applyResizeDelta(heightFraction, dy, availHPx)
                            },
                            onPreset = { scale ->
                                widthFraction = scale
                                heightFraction = scale
                            },
                        )
                    }
                }
            }
        } else {
            Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.surface) {
                content(state)
            }
        }
    }
}

@Composable
internal fun PopupResizeBar(
    widthFraction: Float,
    heightFraction: Float,
    onDrag: (dx: Float, dy: Float) -> Unit,
    onPreset: (Float) -> Unit,
    presets: List<Float> = listOf(0.65f, 0.80f, 0.92f),
) {
    val latestOnDrag by androidx.compose.runtime.rememberUpdatedState(onDrag)
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .background(MaterialTheme.colorScheme.surfaceContainerHigh)
            .pointerInput(Unit) {
                detectDragGestures { change, dragAmount ->
                    change.consume()
                    latestOnDrag(dragAmount.x, dragAmount.y)
                }
            }
            .padding(horizontal = 14.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.weight(1f, fill = false)) {
            Icon(Icons.Rounded.DragHandle, contentDescription = null, tint = MaterialTheme.colorScheme.primary)
            Spacer(Modifier.width(6.dp))
            Text(
                "${stringResource(R.string.popup_resize)} (${(widthFraction * 100).roundToInt()}% × ${(heightFraction * 100).roundToInt()}%)",
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = androidx.compose.ui.text.style.TextOverflow.Ellipsis,
            )
        }
        Spacer(Modifier.width(8.dp))
        Row(
            modifier = Modifier.horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(4.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            presets.forEach { scale ->
                FilterChip(
                    selected = abs(widthFraction - scale) < 0.03f && abs(heightFraction - scale) < 0.03f,
                    onClick = { onPreset(scale) },
                    label = { Text("${(scale * 100).toInt()}%", style = MaterialTheme.typography.labelSmall) },
                )
            }
        }
    }
}
