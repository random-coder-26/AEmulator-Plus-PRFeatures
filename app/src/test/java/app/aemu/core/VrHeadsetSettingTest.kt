package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class VrHeadsetSettingTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun defaultOffAndSerializesToFrom() {
        val s = VmSettings()
        assertFalse(s.vrHeadset)

        val on = s.copy(vrHeadset = true)
        val json = on.toJson()
        assertTrue(json.optBoolean("vrHeadset"))

        val restored = VmSettings.fromJson(json)
        assertTrue(restored.vrHeadset)
    }

    @Test fun btEmuHasVrHeadsetTemplate() {
        val template = BtEmuTemplates.all.firstOrNull { it.key == "vr_headset" }
        assertTrue(template != null)

        val dev = template!!.build("vr1", "AA:BB:CC:DD:EE:FF")
        assertEquals("Emulated VR Headset", dev.name)
        assertEquals(0x000404, dev.deviceClass)
        assertTrue(dev.requirePairing)
    }

    @Test fun provideVrHeadsetStateWritesSysfsNodes() {
        val root = temp.newFolder("guest_root")
        val logs = mutableListOf<String>()

        LegacyLogoPatch.provideVrHeadsetState(root, true) { logs.add(it) }

        val vrState = File(root, "sys/class/switch/vr/state")
        val dockState = File(root, "sys/class/switch/dock/state")
        val gearVrState = File(root, "sys/class/switch/gearvr/state")

        assertTrue(vrState.isFile)
        assertTrue(dockState.isFile)
        assertTrue(gearVrState.isFile)

        assertEquals("1\n", vrState.readText())
        assertEquals("9\n", dockState.readText())
        assertEquals("1\n", gearVrState.readText())

        // Test disconnect
        LegacyLogoPatch.provideVrHeadsetState(root, false) { logs.add(it) }
        assertEquals("0\n", vrState.readText())
        assertEquals("0\n", dockState.readText())
        assertEquals("0\n", gearVrState.readText())
    }
}
