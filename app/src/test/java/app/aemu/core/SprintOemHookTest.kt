package app.aemu.core

import org.junit.Assert.*
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class SprintOemHookTest {
    private val id = SprintOemHook.Identity("5555550123", "5555550100", "80ABCDEF", "A0123456789012")

    private fun buf(size: Int) = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)

    /** what com.sprint.internal.OemRilHook.getRilHookValue sends */
    private fun get(prop: Int): ByteArray = buf(20).put("QUALCOMM".toByteArray()).putInt(SprintOemHook.REQUEST_GET).putInt(4).putInt(prop).array()

    /** what com.sprint.internal.OemRilHook.setRilHookValue sends */
    private fun set(prop: Int, text: String): ByteArray {
        val t = text.toByteArray()
        return buf(24 + t.size).put("QUALCOMM".toByteArray()).putInt(SprintOemHook.REQUEST_SET).putInt(t.size + 8)
            .putInt(prop).putInt(t.size).put(t).array()
    }

    /** what getRilHookValue does with the answer: int n, then n bytes */
    private fun text(answer: ByteArray): String {
        val b = ByteBuffer.wrap(answer).order(ByteOrder.LITTLE_ENDIAN)
        val n = b.getInt()
        return String(answer, 4, n)
    }

    @Test fun requestNumbersAreTheOnesOfTheLibrary() {
        assertEquals(0x0009100B, SprintOemHook.REQUEST_GET)
        assertEquals(0x0009100C, SprintOemHook.REQUEST_SET)
    }

    @Test fun naiIsAnActivatedPhonesNai() {
        val nai = text(SprintOemHook.answer(get(SprintOemHook.PROP_NAI), id, HashMap())!!)
        assertEquals("5555550123@sprintpcs.com", nai)
        // what Util.isProvisioningComplete tests: not empty, not the factory NAI
        assertTrue(nai.isNotEmpty())
        assertFalse(nai.lowercase().endsWith("@hcm.sprintpcs.com"))
    }

    @Test fun mdnMsidEsnMeidPrl() {
        val m = HashMap<Int, String>()
        assertEquals("5555550123", text(SprintOemHook.answer(get(SprintOemHook.PROP_MDN), id, m)!!))
        assertEquals("5555550100", text(SprintOemHook.answer(get(SprintOemHook.PROP_MSID), id, m)!!))
        assertEquals("80ABCDEF", text(SprintOemHook.answer(get(SprintOemHook.PROP_ESN), id, m)!!))
        assertEquals("A0123456789012", text(SprintOemHook.answer(get(SprintOemHook.PROP_MEID), id, m)!!))
        assertEquals("60664", text(SprintOemHook.answer(get(SprintOemHook.PROP_PRL_VERSION), id, m)!!))
    }

    @Test fun otherPropertiesAreEmptyNotAnError() {
        assertEquals("", text(SprintOemHook.answer(get(0x1a7), id, HashMap())!!))
    }

    @Test fun setIsReadBack() {
        val m = HashMap<Int, String>()
        val ans = SprintOemHook.answer(set(SprintOemHook.PROP_NAI, "abc@sprintpcs.com"), id, m)!!
        assertEquals(5, ans.size)
        assertEquals(0.toByte(), ans[4])             // the status byte setRilHookValue returns
        assertEquals("abc@sprintpcs.com", text(SprintOemHook.answer(get(SprintOemHook.PROP_NAI), id, m)!!))
    }

    @Test fun otherRequestsAreLeftAlone() {
        assertNull(SprintOemHook.answer(ByteArray(0), id, HashMap()))
        assertNull(SprintOemHook.answer("QOEMHOOK".toByteArray() + ByteArray(32), id, HashMap()))
        val wrongId = buf(20).put("QUALCOMM".toByteArray()).putInt(7).putInt(4).putInt(2).array()
        assertNull(SprintOemHook.answer(wrongId, id, HashMap()))
        assertFalse(SprintOemHook.isSprint(get(2).copyOf(10)))
    }
}
