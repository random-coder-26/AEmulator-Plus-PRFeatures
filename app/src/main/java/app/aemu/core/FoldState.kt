package app.aemu.core

/**
 * Posture states for simulating folding a foldable screen for VM displays.
 *  - UNFOLDED: Device is fully open (flat, 180°).
 *  - HALF_OPENED: Device is in flex mode (partially folded, 90°).
 *  - FOLDED: Device is folded closed (0°).
 */
enum class FoldState(
    val id: String,
    val postureName: String,
    val hingeAngle: Float,
    val deviceStateCmd: String,
) {
    UNFOLDED("unfolded", "Unfolded (Flat)", 180f, "state 3"),
    HALF_OPENED("half_opened", "Half-opened (Flex)", 90f, "state 2"),
    FOLDED("folded", "Folded (Closed)", 0f, "state 0");

    fun next(): FoldState = when (this) {
        UNFOLDED -> HALF_OPENED
        HALF_OPENED -> FOLDED
        FOLDED -> UNFOLDED
    }

    /** Guest shell command string to update device posture on API 29+ (Android 10/11+). */
    fun guestCommand(): String = when (this) {
        FOLDED -> "cmd device_state state CLOSED 2>/dev/null || cmd device_state $deviceStateCmd 2>/dev/null"
        HALF_OPENED -> "cmd device_state state HALF_OPENED 2>/dev/null || cmd device_state $deviceStateCmd 2>/dev/null"
        UNFOLDED -> "cmd device_state state UNFOLDED 2>/dev/null || cmd device_state $deviceStateCmd 2>/dev/null || cmd device_state cancel-override 2>/dev/null"
    }

    /**
     * Guest shell command to switch display size and density when folding or unfolding.
     * Returns null when the configured cover size is invalid.
     */
    fun displayCommand(coverWidth: Int, coverHeight: Int, coverDensity: Int): String? {
        if (!DisplayResolutionPolicy.isValidSize(coverWidth, coverHeight)) return null
        val w = coverWidth and 0x7ffffffe
        val h = coverHeight and 0x7ffffffe
        val dpi = coverDensity.takeIf { it > 0 }?.coerceIn(96, DisplayResolutionPolicy.MAX_DENSITY)
        return when (this) {
            FOLDED -> buildString {
                append("wm size ${w}x${h} 2>/dev/null")
                if (dpi != null) append("; wm density $dpi 2>/dev/null")
            }
            UNFOLDED, HALF_OPENED -> "wm size reset 2>/dev/null; wm density reset 2>/dev/null"
        }
    }

    companion object {
        const val DEFAULT_COVER_WIDTH = 480
        const val DEFAULT_COVER_HEIGHT = 960

        /** Suggests an initial cover display resolution derived from the main (unfolded) screen size. */
        fun defaultCoverSize(mainW: Int, mainH: Int): Pair<Int, Int> {
            val halfW = (mainW / 2) and 0x7ffffffe
            val h = mainH.coerceIn(DisplayResolutionPolicy.MIN_DIMENSION, DisplayResolutionPolicy.MAX_DIMENSION) and 0x7ffffffe
            return if (halfW >= 320 && mainW >= mainH * 0.7) halfW to h
            else DEFAULT_COVER_WIDTH to DEFAULT_COVER_HEIGHT
        }
    }
}
