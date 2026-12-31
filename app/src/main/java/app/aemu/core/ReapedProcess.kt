/* AEmulator Plus addition, 2026-12-30: exit status of guest processes on Android 5.0 - 6.0. GPL-3.0; see NOTICE.md. */
package app.aemu.core

import android.system.Os
import android.system.OsConstants
import android.util.MutableInt
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.lang.reflect.InvocationTargetException

/** A [Process] whose exit is collected here when the platform's ProcessManager cannot see it, see [reapable]. */
class ReapedProcess(private val inner: Process, val pid: Int) : Process() {
    private var status: Int? = null

    override fun getOutputStream(): OutputStream = inner.outputStream
    override fun getInputStream(): InputStream = inner.inputStream
    override fun getErrorStream(): InputStream = inner.errorStream

    override fun exitValue(): Int = poll() ?: throw IllegalThreadStateException("process $pid has not exited")

    override fun waitFor(): Int {
        while (true) {
            poll()?.let { return it }
            Thread.sleep(50)
        }
    }

    /** SIGKILL, and only while it has not been collected: afterwards the pid may belong to someone else */
    @Synchronized override fun destroy() {
        if (poll() == null) runCatching { Os.kill(pid, OsConstants.SIGKILL) }
    }

    @Synchronized private fun poll(): Int? {
        status?.let { return it }
        // still in the app's group when it ended: ProcessManager has it
        val seen = runCatching { inner.exitValue() }.getOrNull() ?: reap()
        if (seen != null) status = seen
        return status
    }

    /** waitpid(pid, WNOHANG) through libcore; /proc when that cannot be called (the zombie then stays until the app ends) */
    private fun reap(): Int? = try {
        val os = Class.forName("libcore.io.Libcore").getField("os").get(null)
        val waitpid = Class.forName("libcore.io.Os")
            .getMethod("waitpid", Int::class.javaPrimitiveType, MutableInt::class.java, Int::class.javaPrimitiveType)
        val raw = MutableInt(0)
        if (waitpid.invoke(os, pid, raw, OsConstants.WNOHANG) as Int == pid) exitCode(raw.value) else null
    } catch (_: InvocationTargetException) {
        // ECHILD: ProcessManager collected it just now and reports it on the next poll; if it never does, /proc says gone
        fromProc()
    } catch (_: ReflectiveOperationException) {
        fromProc()
    }

    private var goneSince = 0L

    private fun fromProc(): Int? {
        val stat = File("/proc/$pid/stat")
        if (!stat.exists()) {
            val now = System.nanoTime()
            if (goneSince == 0L) goneSince = now
            return if (now - goneSince > 500_000_000L) -1 else null
        }
        val f = runCatching { stat.readText().substringAfterLast(')').trim().split(' ') }.getOrNull() ?: return null
        // field 3 is the state, field 52 the wait status; the list starts at field 3
        if (f.firstOrNull() != "Z") return null
        return exitCode(f.getOrNull(49)?.toIntOrNull() ?: return -1)
    }

    private fun exitCode(raw: Int): Int = if (raw and 0x7f == 0) (raw shr 8) and 0xff else 128 + (raw and 0x7f)
}
