package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Test

class RadioSlot2Test {
    private val stock = """<hal format="hidl"><name>android.hardware.radio</name><fqname>@1.4::IRadio/slot1</fqname>
<interface><name>IRadio</name><instance>slot1</instance></interface><interface><name>ISap</name><instance>slot1</instance></interface></hal>"""

    @Test fun addsAndRemovesSlot2() {
        val on = TreeFixer.withRadioSlot2(stock, true)
        assertEquals(2, Regex("<instance>slot2|IRadio/slot2").findAll(on).count())
        assertEquals(on, TreeFixer.withRadioSlot2(on, true))
        assertEquals(stock, TreeFixer.withRadioSlot2(on, false))
    }
}
