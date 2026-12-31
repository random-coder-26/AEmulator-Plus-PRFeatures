package app.aemu.core

import app.aemu.core.WatchdogPatch.Outcome
import app.aemu.core.WatchdogPatch.Result

/** Dell Gingerbread waits forever for an absent Qualcomm modem while scanning packages.
 * Leave NvManager itself intact. Only skip the optional getGeoTag lookup that calls readNv. */
internal object NvGeoTagPatch {
    fun patch(d: ByteArray): Result {
        if (DexTools.dexVersion(d, 0) != 35) return Result(Outcome.ABSENT)
        val x = DexTools.Dex(d)
        val cls = "Lcom/android/server/PackageManagerService;"
        val code = DexTools.methodCode(x, "getGeoTag", cls)?.singleOrNull() ?: return Result(Outcome.ABSENT)
        val method = (0 until x.methodIds).singleOrNull { x.methodClass(it) == cls && x.methodName(it) == "getGeoTag" }
            ?: return Result(Outcome.UNEXPECTED)
        val start = code + 16
        val size = DexTools.u4(d, code + 12)
        if (size < 1 || start + size * 2L > d.size || DexTools.u2(d, code) == 0) return Result(Outcome.UNEXPECTED)
        val replacement = when (x.protoReturn(x.methodProto(method))) {
            "V" -> byteArrayOf(0x0e, 0)
            "Z", "I" -> byteArrayOf(0x12, 0, 0x0f, 0) // const/4 v0, 0; return v0
            "Ljava/lang/String;" -> {
                val empty = (0 until minOf(x.stringIds, 65536)).firstOrNull { x.string(it).isEmpty() }
                    ?: return Result(Outcome.UNEXPECTED)
                byteArrayOf(0x1a, 0, empty.toByte(), (empty shr 8).toByte(), 0x11, 0)
            }
            else -> return Result(Outcome.UNEXPECTED)
        }
        if (replacement.size > size * 2) return Result(Outcome.UNEXPECTED)
        if (replacement.indices.all { d[start + it] == replacement[it] }) return Result(Outcome.ALREADY)
        var pc = 0
        var overwrite = 0
        var callsNv = false
        while (pc < size) {
            val off = start + 2 * pc
            val op = d[off].toInt() and 255
            if (op == 0 && d[off + 1].toInt() != 0) break // payload
            val len = DexTools.insnLength(op)
            if (pc + len > size) return Result(Outcome.UNEXPECTED)
            if (op in 0x6e..0x72 || op in 0x74..0x78) {
                val id = DexTools.u2(d, off + 2)
                if (x.methodClass(id) == "Lcom/android/server/nv/NvManagerService;" && x.methodName(id) == "readNv")
                    callsNv = true
            }
            pc += len
            if (overwrite < replacement.size) overwrite = 2 * pc
        }
        if (!callsNv || overwrite < replacement.size) return Result(Outcome.UNEXPECTED)
        d.fill(0, start, start + overwrite)
        replacement.copyInto(d, start)
        DexTools.fixHeader(d)
        return Result(Outcome.PATCHED)
    }
}
