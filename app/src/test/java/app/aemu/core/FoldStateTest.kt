package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class FoldStateTest {

    @Test
    fun foldStateCyclesCorrectly() {
        var state = FoldState.UNFOLDED
        state = state.next()
        assertEquals(FoldState.HALF_OPENED, state)
        state = state.next()
        assertEquals(FoldState.FOLDED, state)
        state = state.next()
        assertEquals(FoldState.UNFOLDED, state)
    }

    @Test
    fun foldStateProperties() {
        assertEquals(180f, FoldState.UNFOLDED.hingeAngle, 0.001f)
        assertEquals(90f, FoldState.HALF_OPENED.hingeAngle, 0.001f)
        assertEquals(0f, FoldState.FOLDED.hingeAngle, 0.001f)

        assertEquals("unfolded", FoldState.UNFOLDED.id)
        assertEquals("half_opened", FoldState.HALF_OPENED.id)
        assertEquals("folded", FoldState.FOLDED.id)
    }

    @Test
    fun guestCommandsContainDeviceState() {
        assertTrue(FoldState.UNFOLDED.guestCommand().contains("UNFOLDED") || FoldState.UNFOLDED.guestCommand().contains("cancel-override"))
        assertTrue(FoldState.HALF_OPENED.guestCommand().contains("HALF_OPENED"))
        assertTrue(FoldState.FOLDED.guestCommand().contains("CLOSED"))
    }

    @Test
    fun displayCommandSwitchesAndResetsResolution() {
        assertEquals(
            "wm size 904x2316 2>/dev/null; wm density 374 2>/dev/null",
            FoldState.FOLDED.displayCommand(905, 2317, 374),
        )
        assertEquals(
            "wm size 720x1280 2>/dev/null",
            FoldState.FOLDED.displayCommand(720, 1280, 0),
        )
        assertEquals(
            "wm size reset 2>/dev/null; wm density reset 2>/dev/null",
            FoldState.UNFOLDED.displayCommand(904, 2316, 374),
        )
        assertEquals(
            "wm size reset 2>/dev/null; wm density reset 2>/dev/null",
            FoldState.HALF_OPENED.displayCommand(904, 2316, 374),
        )
        assertEquals(null, FoldState.FOLDED.displayCommand(0, 0, 240))
    }

    @Test
    fun defaultCoverSizeDerivesFromFoldableMainScreen() {
        assertEquals(906 to 2176, FoldState.defaultCoverSize(1812, 2176))
        assertEquals(
            FoldState.DEFAULT_COVER_WIDTH to FoldState.DEFAULT_COVER_HEIGHT,
            FoldState.defaultCoverSize(540, 960),
        )
    }

    @Test
    fun foldCoverSettingsRoundTripJson() {
        val defaults = VmSettings()
        assertEquals(false, defaults.foldCoverResolution)
        assertEquals(0, defaults.coverWidth)
        assertEquals(0, defaults.coverHeight)
        assertEquals(0, defaults.coverDensity)

        val custom = VmSettings(
            foldCoverResolution = true,
            coverWidth = 904,
            coverHeight = 2316,
            coverDensity = 420,
        )
        val restored = VmSettings.fromJson(custom.toJson())
        assertEquals(true, restored.foldCoverResolution)
        assertEquals(904, restored.coverWidth)
        assertEquals(2316, restored.coverHeight)
        assertEquals(420, restored.coverDensity)
    }
}
