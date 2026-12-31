/* AEmulator Plus addition, 2026-12-30: Android 5.0 - 7.1 host support. GPL-3.0; see NOTICE.md. */
@file:Suppress("DEPRECATION", "NewApi")

package app.aemu.core

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.Context
import android.os.Build
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import androidx.core.content.ContextCompat
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.nio.file.FileAlreadyExistsException
import java.nio.file.FileSystemException
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.Paths
import java.util.Collections
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLPeerUnverifiedException
import javax.net.ssl.SSLSocket

/** SDK_INT is 0 in JVM unit tests: they take the modern path everywhere. */
object Compat {
    val sdk: Int get() = Build.VERSION.SDK_INT

    /** a phone older than Android 8.0: no AHardwareBuffer, java.nio.file only as the desugared emulation */
    val preOreo: Boolean get() = sdk in 1 until 26

    /** Os.O_CLOEXEC exists from API 27; the value is the same on ARM and ARM64 */
    const val O_CLOEXEC = 0x80000

    /**
     * The linker of Android 5.x needs a SysV hash table, which some of the bundled bionic programs do not have:
     * [name] is replaced by its static "_compat" build there, when this build ships one.
     */
    fun hostBinary(name: String): String {
        if (sdk !in 1 until 23) return name
        val compat = name.removeSuffix(".so") + "_compat.so"
        return if (HostAbi.has(compat)) compat else name
    }

    fun <T> keySet(): MutableSet<T> = Collections.newSetFromMap(ConcurrentHashMap<T, Boolean>())
}

/**
 * Symbolic and hard links. The desugared java.nio.file cannot create them below API 26, so old phones go to the kernel
 * through android.system.Os.
 */
object FsLinks {
    private inline fun <T> os(file: Path, call: () -> T): T = try {
        call()
    } catch (e: ErrnoException) {
        if (e.errno == OsConstants.EEXIST) throw FileAlreadyExistsException(file.toString())
        throw FileSystemException(file.toString(), null, e.message)
    }

    @JvmStatic fun symlink(link: Path, target: Path): Path =
        if (!Compat.preOreo) Files.createSymbolicLink(link, target)
        else os(link) { Os.symlink(target.toString(), link.toString()); link }

    @JvmStatic fun read(link: Path): Path =
        if (!Compat.preOreo) Files.readSymbolicLink(link)
        else os(link) { Paths.get(Os.readlink(link.toString())) }

    @JvmStatic fun hardlink(link: Path, existing: Path): Path =
        if (!Compat.preOreo) Files.createLink(link, existing)
        else os(link) { Os.link(existing.toString(), link.toString()); link }
}

// java.lang.Process: isAlive, waitFor(timeout) and destroyForcibly are API 26 and are not desugared

val Process.isAliveCompat: Boolean
    get() = if (!Compat.preOreo) isAlive else try {
        exitValue(); false
    } catch (_: IllegalThreadStateException) {
        true
    }

val Thread.isAliveCompat: Boolean get() = isAlive

fun Process.destroyForciblyCompat(): Process {
    if (!Compat.preOreo) return destroyForcibly()
    if (this is ReapedProcess) { destroy(); return this }
    // Android's ProcessImpl keeps the pid in a private field; destroy() is the fallback when it cannot be read
    val pid = runCatching { javaClass.getDeclaredField("pid").apply { isAccessible = true }.getInt(this) }.getOrNull()
    if (pid != null && pid > 0 && isAliveCompat) runCatching { Os.kill(pid, OsConstants.SIGKILL) } else destroy()
    return this
}

fun Process.waitForCompat(timeout: Long, unit: TimeUnit): Boolean {
    if (!Compat.preOreo) return waitFor(timeout, unit)
    val end = System.nanoTime() + unit.toNanos(timeout)
    while (isAliveCompat) {
        if (System.nanoTime() >= end) return false
        Thread.sleep(10)
    }
    return true
}

/**
 * ProcessBuilder.redirectInput / Output / Error are API 26. Older phones get the same through a shell that execs the
 * program, so the pid stays that of the program. [stderr] null with [mergeStderr] false leaves that stream as a pipe.
 */
fun ProcessBuilder.startRedirected(
    stdout: File? = null,
    stderr: File? = null,
    mergeStderr: Boolean = false,
    append: Boolean = false,
    nullStdin: Boolean = false,
): Process {
    if (!Compat.preOreo) {
        if (nullStdin) redirectInput(File("/dev/null"))
        if (mergeStderr) redirectErrorStream(true)
        if (stdout != null) redirectOutput(if (append) ProcessBuilder.Redirect.appendTo(stdout) else ProcessBuilder.Redirect.to(stdout))
        if (stderr != null) redirectError(stderr)
        return start()
    }
    val op = if (append) ">>" else ">"
    val files = ArrayList<String>()
    var script = "exec \"\$@\""
    fun arg(f: File): String { files += f.absolutePath; return "\"\$F${files.size}\"" }
    if (nullStdin) script += " </dev/null"
    if (stdout != null) script += " $op${arg(stdout)}"
    if (mergeStderr) script += " 2>&1" else if (stderr != null) script += " 2>${arg(stderr)}"
    // the file names travel as arguments, never as shell text
    val assign = files.indices.joinToString("") { "F${it + 1}=\"\$1\"; shift; " }
    redirectErrorStream(false)
    command(listOf("/system/bin/sh", "-c", assign + script, "aemu-redirect") + files + command())
    return start().reapable()
}

/**
 * Before Android 7.0 java.lang.ProcessManager collects children with waitpid(0, ...): only those in the app's own process
 * group. dhdrun moves every guest program into a group of its own (setpgid), so its exit was never seen: waitFor() blocked
 * for ever (the boot hung after "netd did not answer ... starting it again") and dead services still looked alive.
 * Every process that runs guest code goes through this.
 */
fun Process.reapable(): Process {
    if (Compat.sdk !in 1 until 24) return this
    val pid = runCatching { javaClass.getDeclaredField("pid").apply { isAccessible = true }.getInt(this) }.getOrNull()
    return if (pid != null && pid > 0) ReapedProcess(this, pid) else this
}

/** InputStream.readAllBytes and readNBytes are missing on older Android. */
object Streams {
    @JvmStatic fun readAll(input: java.io.InputStream): ByteArray = input.readBytes()

    /** up to [max] bytes, fewer only at the end of the stream */
    @JvmStatic fun readUpTo(input: java.io.InputStream, max: Int): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val buf = ByteArray(8192)
        while (out.size() < max) {
            val n = input.read(buf, 0, minOf(buf.size, max - out.size()))
            if (n < 0) break
            out.write(buf, 0, n)
        }
        return out.toByteArray()
    }
}

/** [java.util.concurrent.CompletableFuture] is API 24. */
class Promise<T> {
    private val done = CountDownLatch(1)
    private var value: T? = null
    private var error: Throwable? = null

    val isDone: Boolean get() = done.count == 0L

    @Synchronized fun complete(v: T): Boolean {
        if (isDone) return false
        value = v; done.countDown(); return true
    }

    @Synchronized fun completeExceptionally(e: Throwable): Boolean {
        if (isDone) return false
        error = e; done.countDown(); return true
    }

    @Suppress("UNCHECKED_CAST")
    fun get(timeout: Long, unit: TimeUnit): T {
        if (!done.await(timeout, unit)) throw TimeoutException()
        synchronized(this) {
            error?.let { throw ExecutionException(it) }
            return value as T
        }
    }
}

@Suppress("UNCHECKED_CAST")
fun <T : Any> Context.service(type: Class<T>): T = ContextCompat.getSystemService(this, type) as T

val HttpURLConnection.contentLengthCompat: Long get() = headerLong("Content-Length", -1L)

fun HttpURLConnection.headerLong(name: String, fallback: Long): Long = getHeaderField(name)?.toLongOrNull() ?: fallback

/**
 * Handshake that also checks the server's name. SSLParameters can ask for that from API 24; before, the platform's
 * verifier is applied to the finished session.
 */
fun SSLSocket.handshakeVerified(host: String, verify: Boolean = true) {
    if (verify && (Compat.sdk == 0 || Compat.sdk >= 24)) sslParameters = sslParameters.also { it.endpointIdentificationAlgorithm = "HTTPS" }
    startHandshake()
    if (verify && Compat.sdk in 1 until 24 && !HttpsURLConnection.getDefaultHostnameVerifier().verify(host, session)) {
        runCatching { close() }
        throw SSLPeerUnverifiedException("certificate does not match $host")
    }
}

fun Context.ensureChannel(id: String, name: String, importance: Int) {
    if (Compat.sdk >= 26) service(NotificationManager::class.java).createNotificationChannel(NotificationChannel(id, name, importance))
}

fun Context.notificationBuilder(channel: String): Notification.Builder =
    if (Compat.sdk >= 26) Notification.Builder(this, channel) else Notification.Builder(this)

/** VibrationEffect is API 26. */
fun android.os.Vibrator.oneShot(ms: Long, attributes: android.media.AudioAttributes? = null) {
    if (Compat.sdk >= 26) {
        val e = android.os.VibrationEffect.createOneShot(ms, android.os.VibrationEffect.DEFAULT_AMPLITUDE)
        if (attributes != null) vibrate(e, attributes) else vibrate(e)
    } else if (attributes != null) vibrate(ms, attributes) else vibrate(ms)
}
