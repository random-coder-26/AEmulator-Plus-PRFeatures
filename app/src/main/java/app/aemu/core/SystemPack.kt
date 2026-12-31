/* AEmulator Plus, 2026-12-26: test feature, compressed system files. GPL-3.0; see LICENSE. */
package app.aemu.core

import android.content.Context
import android.system.Os
import com.github.luben.zstd.ZstdInputStream
import com.github.luben.zstd.ZstdOutputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream

internal object SystemPack {
    private object Zstd : SystemPackFiles.Codec {
        override fun compress(out: OutputStream): OutputStream = ZstdOutputStream(out, 9).apply { setChecksum(true) }
        override fun decompress(input: InputStream): InputStream = ZstdInputStream(input)
    }
    private object Device : SystemPackFiles.Host {
        override fun inode(f: File): Long = Os.lstat(f.path).st_ino
        override fun mode(f: File): Int = Os.lstat(f.path).st_mode and 0xfff
        override fun chmod(f: File, mode: Int) = Os.chmod(f.path, mode)
        override fun freeBytes(f: File): Long = f.usableSpace
    }

    private fun files(ctx: Context, id: String): SystemPackFiles {
        val dir = VmPaths(ctx, id).dir
        check(!File(dir, "systempack.list").exists()) { "Packed by the first test patch: decompress it with that build first" }
        return SystemPackFiles(dir, Zstd, Device)
    }

    /** every translator fills files (the 64-bit runners and libqemu_aemuplus_*), so any Android and ABI will do */
    private fun supported(ctx: Context, id: String) {
        val img = checkNotNull(ImageStore.get(ctx, id))
        check(img.bootCount > 0) { "Start the machine once before compressing" }
    }

    fun isPacked(ctx: Context, id: String) = File(VmPaths(ctx, id).dir, "pack").isDirectory

    private fun <T> exclusive(ctx: Context, block: () -> T): T = VmStorageLease(ctx.filesDir).use {
        it.acquire()
        GuestStorageWriters.requireIdle(ctx)
        block()
    }

    fun pack(ctx: Context, id: String, progress: (String) -> Unit) = exclusive(ctx) {
        supported(ctx, id)
        files(ctx, id).pack(progress)
    }

    /**
     * Empties what running VMs filled. Does nothing for one that cannot be locked (still running).
     * Returns false when something had to be left for later (a machine still running, or a start paused it), so the caller can retry.
     */
    fun reclaimAll(ctx: Context): Boolean {
        var complete = true
        for (img in ImageStore.list(ctx)) {
            if (reclaimPaused()) return false
            if (!isPacked(ctx, img.id)) continue
            if (runCatching { exclusive(ctx) { files(ctx, img.id).reclaim { reclaimPaused() } } }.isFailure) complete = false
        }
        return complete
    }

    /**
     * 2026-12-28: the library re-measures its machines every time it is shown, and for packed machines that empties their files
     * under the storage lease of every slot. A machine started meanwhile could not take its own slot's lease and was refused
     * with "VM storage is busy" (while its process went on starting in the background). Starting a machine calls this: the
     * emptying in progress stops after the file it is on, and none begins for [ms].
     */
    fun pauseReclaim(ms: Long = 20_000) { reclaimPausedUntil = System.nanoTime() + ms * 1_000_000 }

    @Volatile private var reclaimPausedUntil = 0L
    private fun reclaimPaused() = System.nanoTime() < reclaimPausedUntil

    fun unpack(ctx: Context, id: String, progress: (String) -> Unit) = exclusive(ctx) { files(ctx, id).unpack(progress) }

    /** For callers that already hold the lease (boot). */
    fun prepareBootHeld(ctx: Context, id: String) = files(ctx, id).prepareBoot()

    /** For callers that already hold the lease (recovery, charging): fills everything but stays packed, so it is emptied again afterwards. */
    fun prepareBootFullHeld(ctx: Context, id: String) = files(ctx, id).prepareBootFull()

    /** For callers that already hold the lease (export). */
    fun unpackHeld(ctx: Context, id: String) = files(ctx, id).unpack()
}
