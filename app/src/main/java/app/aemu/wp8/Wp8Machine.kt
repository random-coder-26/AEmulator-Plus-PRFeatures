package app.aemu.wp8

import app.aemu.core.*
import java.io.File
import java.io.RandomAccessFile
import java.util.ArrayDeque
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class Wp8Machine(private val dir: File, private val executable: File, private val log: File) {
    @Volatile private var stopping = false
    @Volatile private var child: Process? = null
    private val pending = ArrayDeque<String>()

    fun touch(x: Int, y: Int, down: Boolean?) {
        fun axis(v: Int, limit: Int) =
            ((v.coerceIn(0, 32767) * limit + 16383) / 32767).toString().padStart(4, '0')
        val phase = when (down) { true -> "D"; false -> "U"; null -> "M" }
        synchronized(pending) {
            if (down == null && pending.peekLast()?.startsWith("M") == true) pending.removeLast()
            if (pending.size >= 256) {
                if (down == null) return
                pending.clear()
                pending.addLast("U00000000\n")
            }
            pending.addLast(phase + axis(x, 767) + axis(y, 1279) + "\n")
        }
    }

    fun stop() {
        stopping = true
        child?.destroy()
    }

    fun run(onNtReady: (Int) -> Unit, display: (ByteArray) -> Unit) {
        if (stopping) return
        val fb = File(dir, "screen.wpfb")
        check(!fb.exists() || fb.delete()) { "Cannot reset WPFB" }
        val touch = File(dir, "screen.touch").apply { writeText("") }
        val builder = ProcessBuilder(executable.absolutePath, "--disk", File(dir, "phone.raw").absolutePath,
            "--boot-ui").directory(dir)
        OrphanGuard.tag(builder)
        builder.environment().apply {
            put("WP8_HEADLESS", "1")
            put("WP8_TIME", "0")
            put("WP8_TOUCH", touch.absolutePath)
            put("WP8_FB", fb.absolutePath)
        }
        val proc = builder.start().reapable()
        child = proc
        try {
            // Bound the native trace and keep draining even if storage fills up.
            thread(isDaemon = true, name = "wp8-trace") {
                runCatching {
                    proc.errorStream.use { stream ->
                        var sink = runCatching { log.outputStream() }.getOrNull()
                        val buf = ByteArray(32768)
                        var total = 0
                        try {
                            while (true) {
                                val n = stream.read(buf)
                                if (n < 0) break
                                try {
                                    if (total >= 8 * 1024 * 1024) {
                                        sink?.close()
                                        sink = log.outputStream()
                                        total = 0
                                    }
                                    sink?.write(buf, 0, n)
                                    total += n
                                } catch (_: java.io.IOException) {
                                    runCatching { sink?.close() }
                                    sink = null
                                    total = 0
                                }
                            }
                        } finally { sink?.close() }
                    }
                }
            }
            thread(isDaemon = true, name = "wp8-ready") {
                runCatching {
                    proc.inputStream.bufferedReader().useLines { lines ->
                        lines.forEach { line ->
                            if (!stopping && line.startsWith("WP8_CORE_READY "))
                                line.substringAfter(' ').toIntOrNull()?.let(onNtReady)
                        }
                    }
                }
            }
            val pixels = ByteArray(768 * 1280 * 4)
            var lastFrame = 0
            while (!stopping && proc.isAliveCompat) {
                val batch = synchronized(pending) {
                    buildString { while (pending.isNotEmpty()) append(pending.removeFirst()) }
                }
                if (batch.isNotEmpty()) touch.appendText(batch, Charsets.US_ASCII)
                if (fb.length() == pixels.size + 16L) RandomAccessFile(fb, "r").use { input ->
                    fun word() = Integer.reverseBytes(input.readInt())
                    if (word() != 0x42465057 || word() != 768 || word() != 1280) return@use
                    val seq = word()
                    if (seq == 0 || seq == lastFrame) return@use
                    input.readFully(pixels)
                    input.seek(12)
                    if (word() != seq) return@use
                    // WPFB publishes BGRA, fb0 consumes RGBA synchronously.
                    for (i in pixels.indices step 4) {
                        val blue = pixels[i]
                        pixels[i] = pixels[i + 2]
                        pixels[i + 2] = blue
                        pixels[i + 3] = -1
                    }
                    display(pixels)
                    lastFrame = seq
                }
                Thread.sleep(30)
            }
            if (!stopping) error("WP8 NT stopped (exit " + proc.waitFor() + "). See wp8nt.log")
        } finally {
            stopping = true
            proc.destroy()
            if (!proc.waitForCompat(2, TimeUnit.SECONDS)) proc.destroyForciblyCompat()
            child = null
        }
    }
}
