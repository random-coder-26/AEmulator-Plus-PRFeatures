/* Added for AEmulator Plus, 2026-12-27: whether a tar kept as a temp copy still leaves room to import it. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.importer

import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import java.io.InputStream
import java.nio.ByteBuffer

/**
 * Space the import of an unpacked tar can take on top of the tar itself. Unlike [SpaceEstimator] (a lower bound, to
 * refuse an import) this errs high: it only chooses between keeping the tar on disk (fast) and streaming it (small).
 *
 * Every partition image may end up as files of about its own size, and the largest one that needs a temp copy (an lz4
 * member, or a partition that is not read in place) exists next to them while it is read.
 */
internal object TarSpace {
    enum class Kind { IN_PLACE, COPIED, IGNORED }

    fun importNeed(
        stream: InputStream,
        /** the first bytes of the member at this offset of the tar */
        head: (offset: Long, size: Long) -> ByteArray,
        /** what the import does with a member, by its path without ".md5" / ".lz4" */
        kind: (name: String, size: Long) -> Kind,
        checkCancelled: () -> Unit = {},
    ): Long {
        val tar = TarArchiveInputStream(stream, "UTF-8")
        var files = 0L
        var largestCopy = 0L
        while (true) {
            checkCancelled()
            val e = tar.nextEntry ?: break
            if (!e.isFile || e.isSymbolicLink || e.isLink) continue
            var n = e.name.removePrefix("./").trimStart('/')
            if (n.startsWith("system/")) { files += e.size; continue }
            n = PartitionNames.stripOdinMd5(n)
            val lz4 = n.endsWith(".lz4", true)
            if (lz4) n = n.dropLast(4)
            val k = kind(n, e.size)
            if (k == Kind.IGNORED) continue
            // an lz4 frame says how big its content is; without that, assume it halved the image
            val size = if (lz4) SpaceEstimator.lz4Size(head(tar.bytesRead, minOf(e.size, 32L))) ?: (e.size * 2) else e.size
            files += size
            if (lz4 || k == Kind.COPIED) largestCopy = maxOf(largestCopy, size)
        }
        return files + largestCopy
    }
}
