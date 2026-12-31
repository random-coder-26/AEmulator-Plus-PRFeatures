/* Added for AEmulator Plus, 2026-12-27. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Sprint's "system properties" (com.sprint.internal.SystemProperties, the library every Sprint-branded 2.x phone ships in
 * /system/framework/com.sprint.internal.jar) are not stored anywhere in the framework: each read is an OEM_HOOK_RAW request
 * to the modem, made through ITelephony.sendOemRilRequestRaw by com.sprint.internal.OemRilHook.
 *
 *   get   "QUALCOMM" | int 593931 | int 4          | int property
 *   set   "QUALCOMM" | int 593932 | int len + 8    | int property | int n | n bytes of text
 *   (ints are native, i.e. little endian)
 *
 * The answer of a get is the raw payload  int n | n bytes of text;  the answer of a set is  int | one status byte (0 = done).
 * The modem stub used to answer every one of these with the filler of an unknown request (n = 0), so every property read as "".
 * The Sprint installer (com.sprint.w.installer, "Setting up device services") reads the NAI (property 2) and calls the device
 * activated only when it is not empty and does not end in "@hcm.sprintpcs.com" (the NAI of a phone that was never activated),
 * so with an empty NAI it sat on its wait screen for ever ("Device is not activated", "Carrier not found by using Realm: ").
 *
 * No CDMA mode is needed: the answers are made from the SIM card's number and IMSI and the MEID the stub already derives.
 */
internal object SprintOemHook {
    const val REQUEST_GET = 593931          // 0x0009100B
    const val REQUEST_SET = 593932          // 0x0009100C

    const val PROP_MDN = 1
    const val PROP_NAI = 2
    const val PROP_ESN = 3
    const val PROP_MEID = 30
    const val PROP_MSID = 35
    const val PROP_PRL_VERSION = 411

    private val MAGIC = "QUALCOMM".toByteArray()
    private const val HEADER = 16           // magic, request, length

    /** the subscription the phone answers with: ten digit MDN and MSID (MIN), ESN and MEID in hex */
    class Identity(val mdn: String, val msid: String, val esn: String, val meid: String)

    /** value of a property when nobody has written it; "" for the many (home agent, proxies...) that make no sense on this phone */
    fun defaultValue(prop: Int, id: Identity): String = when (prop) {
        PROP_MDN -> id.mdn
        // MDN@sprintpcs.com is the NAI of an activated phone; the factory one is MEID@hcm.sprintpcs.com
        PROP_NAI -> id.mdn + "@sprintpcs.com"
        PROP_ESN -> id.esn
        PROP_MEID -> id.meid
        PROP_MSID -> id.msid
        PROP_PRL_VERSION -> "60664"
        else -> ""
    }

    /** true when [raw] is one of Sprint's requests (and so answered by [answer]) */
    fun isSprint(raw: ByteArray): Boolean =
        raw.size >= HEADER && MAGIC.indices.all { raw[it] == MAGIC[it] } &&
            ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN).getInt(8).let { it == REQUEST_GET || it == REQUEST_SET }

    /**
     * The payload of the answer to the OEM_HOOK_RAW request [raw] (the caller wraps it in the response's byte array), or null
     * when it is not a Sprint request. [written] keeps what a set stored, so that a later get reads it back.
     */
    fun answer(raw: ByteArray, id: Identity, written: MutableMap<Int, String>): ByteArray? {
        if (!isSprint(raw)) return null
        val b = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
        val request = b.getInt(8)
        if (raw.size < HEADER + 4) return null
        val prop = b.getInt(HEADER)
        return when (request) {
            REQUEST_GET -> {
                val text = (written[prop] ?: defaultValue(prop, id)).toByteArray()
                le(text.size) + text
            }
            else -> {
                if (raw.size >= HEADER + 8) {
                    val n = b.getInt(HEADER + 4)
                    if (n in 0..(raw.size - HEADER - 8)) written[prop] = String(raw, HEADER + 8, n)
                }
                le(1) + byteArrayOf(0)
            }
        }
    }

    private fun le(v: Int): ByteArray = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
}
