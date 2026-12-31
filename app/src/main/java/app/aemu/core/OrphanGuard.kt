/* Added for AEmulator Plus: guest processes must not outlive the process of their machine. GPL-3.0; see LICENSE. */
package app.aemu.core

import android.app.ActivityManager
import android.content.Context
import java.io.File
import java.io.RandomAccessFile
import java.nio.channels.FileLock
import kotlin.concurrent.thread

object OrphanGuard {
    /** GUEST_ prefix: the translator hides it from the guest's first program and hands it on across a guest execve */
    private const val KEY = "GUEST_VM_OWNER"
    private const val LOG_LIMIT = 64L shl 20
    private val ENGINES = listOf("libwp8nt.so", "libqemu", "libaemu64", "libaemu32", "libbinderd", "libdhdrun", "libglserverd")

    /**
     * "pid-starttime;": unique to this run of this process, so a late watchdog can never kill the next boot. The
     * translator reads it too and exits when that process is gone (native/qemu_kk_new_aemuplus/src/guest_lifeline.c).
     */
    private val owner by lazy {
        // field 22 of stat; the fields are counted from the last ')', the first one after it is field 3
        val start = File("/proc/self/stat").readText().substringAfterLast(')').trim().split(' ')[19]
        "${android.os.Process.myPid()}-$start;"
    }
    private var watchdog: Process? = null
    private var logGuard: Thread? = null

    @Volatile private var lockDir: File? = null
    private var lockFile: RandomAccessFile? = null
    private var lockHeld: FileLock? = null
    private var lockPath = ""

    /** every process, at start: where this process may keep its lifeline lock file */
    fun init(ctx: Context) { lockDir = ctx.noBackupFilesDir }

    /**
     * The lifeline: this process holds an exclusive (fcntl) lock on a private file for as long as it lives. The kernel drops it
     * however the process ends (crash, SIGKILL, low memory killer, uninstall), and every guest process of this machine
     * (native/qemu_kk_new_aemuplus/src/guest_lifeline.c, native/guest64/lifeline.h) is woken by that and ends itself.
     * The descriptor is close-on-exec, so no guest program ever inherits it. Without a lock (no directory, cannot lock)
     * the value carries no path and the guests do not check: only the watchdog and the launch sweep remain.
     */
    @Synchronized private fun ensureLock(): String {
        if (lockHeld != null) return lockPath
        val dir = lockDir ?: return ""
        runCatching {
            dir.mkdirs()
            val f = File(dir, "aemu-owner-${android.os.Process.myPid()}.lock")
            // FileChannel.lock is a POSIX record lock: the kernel drops it when this process ends, however it ends.
            // Nothing else in this process may ever open or close this file (a close of any descriptor of it drops the lock).
            val raf = RandomAccessFile(f, "rw")
            val held = try { raf.channel.tryLock() } catch (t: Throwable) { runCatching { raf.close() }; throw t }
            if (held == null) { runCatching { raf.close() }; error("lifeline lock is held by another process") }
            lockFile = raf
            lockHeld = held
            lockPath = f.path
        }
        return lockPath
    }

    /** call on every ProcessBuilder that starts guest code, after its environment is filled */
    fun tag(pb: ProcessBuilder) {
        val value = owner + ensureLock()
        pb.environment()[KEY] = value
        pb.environment()["AEMU64_VM_OWNER"] = value   // the 64-bit runners (native/guest64/lifeline.h)
    }

    /**
     * Blocks on a pipe from this process. The kernel closes the pipe however this process ends (crash, SIGKILL, low
     * memory killer), and the shell then kills everything that carries our tag, including reparented forks.
     */
    private val SCRIPT = """
        cat >/dev/null
        for pass in 1 2 3 4 5 6 7 8 9 10; do
          n=0
          for d in /proc/[0-9]*; do
            if grep -qsF "${'$'}1" "${'$'}d/environ"; then kill -9 "${'$'}{d#/proc/}" 2>/dev/null && n=1; fi
          done
          [ ${'$'}n = 0 ] && break
          sleep 1
        done
    """.trimIndent()

    @Synchronized fun watch(log: (String) -> Unit) {
        if (watchdog != null) return
        runCatching {
            watchdog = ProcessBuilder("/system/bin/sh", "-c", SCRIPT, "aemu-watchdog", "$KEY=$owner")
                .startRedirected(stdout = File("/dev/null"), stderr = File("/dev/null"))
        }.onFailure { log("orphan watchdog did not start: ${it.message}") }
    }

    /**
     * The guest's logs are plain files (no kernel ring buffer), so a program that loops on an error fills the phone.
     * Every file of [dirs] that passes the limit is emptied, and named in the host log: that names the loop.
     */
    @Synchronized fun capLogs(dirs: List<File>, log: (String) -> Unit) {
        logGuard?.interrupt()
        logGuard = thread(isDaemon = true, name = "log-cap") {
            try {
                while (true) {
                    for (f in dirs.flatMap { it.listFiles()?.toList() ?: emptyList() }) {
                        val len = f.length()
                        val isLog = f.parentFile?.name == "log" || f.name.endsWith(".log") || f.name.endsWith(".out")
                        if (!isLog || !f.isFile || len <= LOG_LIMIT) continue
                        runCatching { RandomAccessFile(f, "rw").use { it.setLength(0) } }
                            .onSuccess { log("log limit: ${f.path} reached ${len shr 20} MB and was emptied") }
                    }
                    Thread.sleep(5_000)
                }
            } catch (_: InterruptedException) { }
        }
    }

    /** Main process, at app start: kills what an earlier version, or a killed watchdog, left behind. */
    fun sweep(ctx: Context) {
        val am = ctx.service(ActivityManager::class.java)
        fun vmAlive() = am.runningAppProcesses.orEmpty().any { it.processName.startsWith(ctx.packageName + ":vm") }
        thread(isDaemon = true, name = "orphan-sweep") {
            // several passes: killing a parent turns its children into orphans
            for (pass in 1..10) {
                if (vmAlive()) return@thread
                var n = 0
                File("/proc").listFiles()?.forEach { d ->
                    val pid = d.name.toIntOrNull() ?: return@forEach
                    fun read(name: String) = runCatching { String(File(d, name).readBytes(), Charsets.ISO_8859_1) }.getOrDefault("")
                    if (read("status").lineSequence().none { it.startsWith("PPid:") && it.substringAfter(':').trim() == "1" }) return@forEach
                    val cmd = read("cmdline")
                    val guest = ENGINES.any { it in cmd } ||
                        read("environ").split('\u0000').any { it.startsWith("$KEY=") || it.startsWith("AEMU64_ROOT=") }
                    if (guest) { android.os.Process.killProcess(pid); n++ }
                }
                if (n == 0) return@thread
                Thread.sleep(500)
            }
        }
    }
}
