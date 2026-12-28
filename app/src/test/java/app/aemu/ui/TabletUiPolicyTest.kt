package app.aemu.ui

import app.aemu.AppPrefs
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class TabletUiPolicyTest {
    @Test
    fun detectsTabletsAndUnfoldedFoldablesOnly() {
        // Phone portrait and landscape
        assertFalse(TabletUiPolicy.isTabletOrUnfolded(411, 915))
        assertFalse(TabletUiPolicy.isTabletOrUnfolded(915, 411))
        // Folded foldable cover screen
        assertFalse(TabletUiPolicy.isTabletOrUnfolded(374, 840))
        // Unfolded foldable (portrait and landscape)
        assertTrue(TabletUiPolicy.isTabletOrUnfolded(674, 841))
        assertTrue(TabletUiPolicy.isTabletOrUnfolded(841, 674))
        // Tablet (portrait and landscape)
        assertTrue(TabletUiPolicy.isTabletOrUnfolded(800, 1280))
        assertTrue(TabletUiPolicy.isTabletOrUnfolded(1280, 800))
        // Narrow split-screen window on a tablet
        assertFalse(TabletUiPolicy.isTabletOrUnfolded(420, 1000))
    }

    @Test
    fun popupAvailabilityRespectsSettingAndWindowBounds() {
        assertTrue(TabletUiPolicy.canUsePopup(isTablet = true, popupEnabled = true, availableWidthDp = 800, availableHeightDp = 1280))
        assertFalse(TabletUiPolicy.canUsePopup(isTablet = true, popupEnabled = false, availableWidthDp = 800, availableHeightDp = 1280))
        assertFalse(TabletUiPolicy.canUsePopup(isTablet = false, popupEnabled = true, availableWidthDp = 800, availableHeightDp = 1280))
        assertFalse(TabletUiPolicy.canUsePopup(isTablet = true, popupEnabled = true, availableWidthDp = 500, availableHeightDp = 800))
        assertFalse(TabletUiPolicy.canUsePopup(isTablet = true, popupEnabled = true, availableWidthDp = 800, availableHeightDp = 420))
    }

    @Test
    fun catalogMultiColumnAvailableWhenEnlargedOrFullScreen() {
        // Phone: never multi-column
        assertFalse(TabletUiPolicy.canSwitchCatalogMultiColumn(isTablet = false, inPopup = false, containerWidthDp = 411))
        // Small tablet popup: single column until enlarged
        assertFalse(TabletUiPolicy.canSwitchCatalogMultiColumn(isTablet = true, inPopup = true, containerWidthDp = 500))
        // Enlarged tablet popup: multi-column available
        assertTrue(TabletUiPolicy.canSwitchCatalogMultiColumn(isTablet = true, inPopup = true, containerWidthDp = 640))
        // Full-screen on tablet/unfolded foldable: multi-column available
        assertTrue(TabletUiPolicy.canSwitchCatalogMultiColumn(isTablet = true, inPopup = false, containerWidthDp = 674))
    }

    @Test
    fun vmSettingsExpandedDefaultFollowsTabletUnlessManuallyChanged() {
        assertTrue(TabletUiPolicy.resolveVmSettingsExpandedDefault(manualOverride = null, isTablet = true))
        assertFalse(TabletUiPolicy.resolveVmSettingsExpandedDefault(manualOverride = null, isTablet = false))
        assertFalse(TabletUiPolicy.resolveVmSettingsExpandedDefault(manualOverride = false, isTablet = true))
        assertTrue(TabletUiPolicy.resolveVmSettingsExpandedDefault(manualOverride = true, isTablet = false))
    }

    @Test
    fun resizeDeltaClampsAndTracksCenteredEdges() {
        assertEquals(0.80f, TabletUiPolicy.applyResizeDelta(0.70f, deltaPx = 50f, containerPx = 1000f), 0.001f)
        assertEquals(TabletUiPolicy.POPUP_MAX_FRACTION, TabletUiPolicy.applyResizeDelta(0.95f, deltaPx = 500f, containerPx = 1000f), 0.001f)
        assertEquals(TabletUiPolicy.POPUP_MIN_FRACTION, TabletUiPolicy.applyResizeDelta(0.55f, deltaPx = -500f, containerPx = 1000f), 0.001f)
    }

    @Test
    fun tabletUiOptionsJsonRoundTrip() {
        val defaults = AppPrefs.parseTabletUiOptions("{}")
        assertTrue(defaults.popupMenus)
        assertNull(defaults.vmSettingsExpandedDefault)
        assertFalse(defaults.catalogGrid)

        val custom = AppPrefs.TabletUiOptions(popupMenus = false, vmSettingsExpandedDefault = false, catalogGrid = true)
        val parsed = AppPrefs.parseTabletUiOptions(AppPrefs.formatTabletUiOptions(custom))
        assertEquals(custom, parsed)

        val autoVm = AppPrefs.TabletUiOptions(popupMenus = true, vmSettingsExpandedDefault = null, catalogGrid = true)
        val parsedAuto = AppPrefs.parseTabletUiOptions(AppPrefs.formatTabletUiOptions(autoVm))
        assertEquals(autoVm, parsedAuto)
        assertNull(parsedAuto.vmSettingsExpandedDefault)
    }
}
