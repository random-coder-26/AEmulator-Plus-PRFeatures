/* Added for AEmulator Plus, 2026-12-26: a lower bound of the disk space an import needs, checked before anything is written.
 * GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.importer

import app.aemu.archive.SevenZReaders
import app.aemu.archive.ZipEntryStreams
import app.aemu.archive.RarReaders
import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import org.apache.commons.compress.archivers.zip.ZipArchiveEntry
import org.apache.commons.compress.archivers.zip.ZipFile
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.SeekableByteChannel

/**
 * The least disk space an import can get by with, along its cheapest route (read in place where the importer can, entry by
 * entry for a 7z / rar). Only metadata is read: listings, partition tables, file system inodes.
 *
 * It is a LOWER bound on purpose: whatever cannot be known cheaply counts as 0, so an import that would fit is never refused.
 * Passing the check is therefore no promise that the import fits; the importer's own checks while writing stay.
 */
internal class SpaceEstimator(private val checkCancelled: () -> Unit = {}) {
    /** Of one partition: [kept] stays in the machine, [peak] is needed while it is read (temp copy + its files). */
    private class Need(val kept: Long, val peak: Long)

    /** Several candidates for one partition (slots, image or folder, super or standalone): the cheapest counts. */
    private val partitions = HashMap<String, Need>()
    /** temp copies that must exist whatever the partitions turn out to be */
    private var floor = 0L

    /** Bytes needed at the peak of the import. */
    fun total(): Long = maxOf(floor, partitions.values.sumOf { it.kept }, partitions.values.maxOfOrNull { it.peak } ?: 0L)

    /** A temp copy of [bytes] that the import cannot do without. */
    fun temp(bytes: Long) { floor = maxOf(floor, bytes) }

    private fun add(key: String, temp: Long, tree: Long) {
        val old = partitions[key]
        val peak = temp + tree
        partitions[key] = if (old == null) Need(tree, peak) else Need(minOf(old.kept, tree), minOf(old.peak, peak))
    }

    /** One picked file (or a member that can be read in place). An unreadable one adds nothing: the importer reports it. */
    fun file(src: RandomSource, ch: SeekableByteChannel?, name: String, depth: Int = 0) {
        checkCancelled()
        if (depth > 3 || src.size < 2) return
        runCatching {
            val base = name.replace('\\', '/').substringAfterLast('/')
            val h = head(src, 1100)
            val codec = ImageCodecs.detect(h, name)
            val channel = ch ?: SourceChannel(src)
            when {
                starts(h, 'P'.code, 'K'.code, 3, 4) -> zip(channel, depth)
                starts(h, '7'.code, 'z'.code, 0xBC, 0xAF) -> sevenZ(channel)
                starts(h, 'R'.code, 'a'.code, 'r'.code, '!'.code) -> {
                    temp(src.size) // the importer always copies a rar next to itself first
                    rar(channel, src.size)
                }
                GptDisk.probe(h) && src.size > (1L shl 20) -> gpt(src)
                HuaweiApp.probe(h) -> HuaweiApp.packets(src).forEach { slice(src, it.name, it.dataOffset, it.size) }
                AcerBin.probe(h) -> AcerBin.entries(src).forEach { slice(src, it.base, it.offset, it.size) }
                SkwPackage.probe(h) -> SkwPackage.entries(src).forEach { slice(src, it.name, it.offset, it.size) }
                // a compressed file is unpacked to a temp file, which is never smaller than what it came from
                codec != null -> temp(lz4Size(h) ?: src.size)
                h.size > 262 && String(h, 257, 5, Charsets.ISO_8859_1) == "ustar" -> tar(src)
                else -> {
                    val part = PartKinds.classify(base, h, PartitionNames.bareOk(name, src.size), null)
                    when {
                        part.kind == PartKind.SUPER -> superImage(src)
                        part.mount != null -> image(src, part.mount, 0)
                        SparseSource.probe(src) || Ext4Reader.probe(src) || ErofsReader.probe(src) -> image(src, "system", 0)
                    }
                }
            }
        }.onFailure { checkCancelled() }
    }

    private fun slice(src: RandomSource, partition: String, offset: Long, size: Long) {
        if (size <= 4096) return
        val part = PartKinds.classify("${partition.substringBeforeLast('.').lowercase()}.img", ByteArray(0), true, null)
        val s = SliceSource(src, offset, minOf(size, src.size - offset))
        if (part.kind == PartKind.SUPER) superImage(s) else part.mount?.let { image(s, it, 0) }
    }

    /** A partition image that can be read at random: the files it holds, plus [temp] for a copy of the image. */
    private fun image(src: RandomSource, mount: String, temp: Long) {
        val tree = runCatching { treeSize(if (SparseSource.probe(src)) SparseSource(listOf(src)) else src, mount) }.getOrDefault(0L)
        checkCancelled()
        add(mount, temp, tree)
    }

    private fun treeSize(raw: RandomSource, mount: String): Long {
        val src = MotoImage.unwrap(raw)
        var sum = 0L
        if (ErofsReader.probe(src)) {
            ErofsReader(src, checkCancelled).use { fs -> fs.walk { _, node -> if (node.type == ErofsFile) sum += node.size } }
        } else if (Ext4Reader.probe(src)) {
            val fs = Ext4Reader(src, checkCancelled)
            val asRoot = mount == "system" && AbLayout.isSystemAsRoot(fs)
            fs.walk { path, node ->
                checkCancelled()
                if (node.isFile && !(asRoot && AbLayout.skipRootEntry(path, true, false))) sum += node.size
            }
        }
        return sum
    }

    private fun superImage(raw: RandomSource) {
        val src = if (SparseSource.probe(raw)) SparseSource(listOf(raw)) else raw
        val first = head(src, 4096 + 52)
        val need = LpMetadata.headSize(first) ?: return
        val parts = LpMetadata.parse(if (need <= first.size) first else head(src, need)) ?: return
        for (p in LpMetadata.pick(parts)) {
            val part = PartKinds.logical(LpMetadata.baseName(p.name))
            val mount = part.mount ?: continue
            val piece = ExtentSource(src, p.extents.map { it.superOffset to it.length })
            // an empty partition of a delta super is left out by the importer too
            if (Ext4Reader.probe(piece) || ErofsReader.probe(piece)) image(piece, mount, 0)
        }
    }

    private fun gpt(src: RandomSource) {
        val first = head(src, 64 * 1024)
        val need = GptDisk.headSize(first, first.size) ?: return
        val parts = GptDisk.parse(if (need <= first.size) first else head(src, need)) ?: return
        for ((_, p) in GptDisk.pick(parts)) slice(src, "${p.name.removeSuffix("_a").removeSuffix("_b")}.img", p.start, p.size)
    }

    private fun zip(ch: SeekableByteChannel, depth: Int) {
        ch.position(0)
        ZipFile.builder().setSeekableByteChannel(ch).get().use { zipEntries(it, ch, depth) }
    }

    private fun zipEntries(zip: ZipFile, ch: SeekableByteChannel, depth: Int) {
        val entries = zip.entries.toList()
        if (FirmwareContainers.isEncryptedZip(entries)) return
        val usable = entries.filter { !it.isDirectory && zip.canReadEntryData(it) && "__MACOSX/" !in it.name }
        val wrap = usable.firstOrNull { it.name.endsWith("META-INF/com/google/android/updater-script") }
            ?.name?.substringBefore("META-INF/")?.takeIf { it.isNotEmpty() && it.count { c -> c == '/' } == 1 } ?: ""
        val names = usable.map { it.name.replace('\\', '/').removePrefix(wrap) }
        val sysRoot = PartitionNames.findSystemRoot(names)
        val rawDump = sysRoot == null && PartitionNames.isRawSystemDump(names)
        var folder = 0L
        for ((e, n) in usable.zip(names)) {
            checkCancelled()
            val base = n.substringAfterLast('/')
            val size = maxOf(0L, e.size)
            if (rawDump || PartitionNames.systemRel(sysRoot, n) != null) {
                if (!e.isUnixSymlink && !base.equals("care_map.pb", true)) folder += size
                continue
            }
            var at = -1L
            if (e.method == ZipArchiveEntry.STORED) {
                runCatching { zip.getRawInputStream(e).close() } // works out dataOffset
                if (e.dataOffset > 0) at = e.dataOffset
            }
            fun inPlace() = SourceAt(ch, at, size)
            val part = PartKinds.classify(base, ByteArray(0), PartitionNames.bareOk(n, size), null)
            val mount = part.mount
            val lower = base.lowercase()
            when {
                mount != null && size > 4096 ->
                    if (at > 0) image(inPlace(), mount, 0)
                    else add(mount, size, treeAtLeast(ZipEntryStreams.open(zip, e).use { readHead(it, 8192) }))
                part.kind == PartKind.SUPER && size > 4096 -> if (at > 0) superImage(inPlace()) else temp(size)
                lower.endsWith(".lz4") && PartitionNames.isSuper(base.dropLast(4), false) ->
                    temp(lz4Size(ZipEntryStreams.open(zip, e).use { readHead(it, 32) }) ?: size)
                // a tar stored as it is can be listed; a deflated one would have to be inflated to see inside: not counted
                (lower.endsWith(".tar") || lower.endsWith(".tar.md5")) && at > 0 && !base.startsWith("MODEM") &&
                    !base.startsWith("CP_") && "CSC" !in base -> tar(inPlace())
                lower.endsWith(".zip") && (base.startsWith("image-") || depth == 0 && size > 50_000_000) -> {
                    temp(size) // unpacked before it is opened
                    if (at > 0 && depth < 3) zip(SourceChannel(inPlace()), depth + 1)
                }
                lower.endsWith(".rar") || lower.endsWith(".7z") -> temp(size)
                lower == "payload.bin" && at < 0 -> temp(size)
                Regex(".*\\.(kdz|dz|pac|ftf|nbh|ofp|ops)").matches(lower) -> temp(size)
                TransferList.isDataName(base) -> {
                    // block OTA: the raw image that is rebuilt holds every "new" block of the transfer list
                    val partition = lower.substringBefore(".new.dat")
                    val dir = e.name.substringBeforeLast('/', "")
                    val list = usable.firstOrNull { it.name.substringBeforeLast('/', "") == dir && it.name.substringAfterLast('/').equals("$partition.transfer.list", true) }
                    val key = if (partition == "system" || partition == "vendor") partition else PartitionNames.extraMount("$partition.img")
                    if (list != null && key != null && list.size in 1..(16L shl 20))
                        add(key, newBlockBytes(ZipEntryStreams.open(zip, list).use { String(it.readBytes(), Charsets.UTF_8) }), 0)
                }
            }
        }
        if (folder > 0) add("system", 0, folder)
    }

    private fun tar(src: RandomSource) {
        val tar = TarArchiveInputStream(SourceStream(src), "UTF-8")
        var folder = 0L
        while (true) {
            checkCancelled()
            val e = tar.nextEntry ?: break
            if (!e.isFile || e.isSymbolicLink || e.isLink) continue
            val n = e.name.removePrefix("./").trimStart('/')
            if (n.startsWith("system/")) { folder += e.size; continue }
            val full = PartitionNames.stripOdinMd5(n.substringAfterLast('/'))
            val lz4 = full.endsWith(".lz4", true)
            val base = if (lz4) full.dropLast(4) else full
            val part = PartKinds.classify(base, ByteArray(0), PartitionNames.bareOk(n, e.size), null)
            if (part.kind != PartKind.SUPER && part.mount == null || e.size <= 4096) continue
            val at = tar.bytesRead
            // system and super images are read where they are; every other partition gets a temp copy
            val inPlace = !lz4 && (part.kind == PartKind.SUPER || part.kind == PartKind.SYSTEM)
            val copy = if (inPlace) 0L else if (lz4) lz4Size(head(ExtentSource(src, at, e.size), 32)) ?: e.size else e.size
            val mount = part.mount
            when {
                mount == null -> if (lz4) temp(copy) else superImage(ExtentSource(src, at, e.size))
                lz4 -> add(mount, copy, 0)
                else -> image(ExtentSource(src, at, e.size), mount, copy)
            }
        }
        if (folder > 0) add("system", 0, folder)
    }

    private fun sevenZ(ch: SeekableByteChannel) {
        ch.position(0)
        val channel = ch as? java.nio.channels.FileChannel ?: return
        SevenZReaders.open(channel).use { z -> listing(z.entries().filter { !it.isDirectory }.map { it.name to it.size }) }
    }

    private fun rar(ch: SeekableByteChannel, size: Long) {
        ch.position(0)
        val channel = ch as? java.nio.channels.FileChannel ?: return
        // the rar's own copy stays while its entries are read
        RarReaders.open(channel).use { z -> listing(z.entries().filter { !it.isDirectory }.map { it.name to it.size }, size) }
    }

    /** A 7z / rar read entry by entry: a system folder is written straight out, an image needs its temp copy. */
    fun listing(files: List<Pair<String, Long>>, beside: Long = 0) {
        val names = files.map { it.first.replace('\\', '/').trimStart('/') }
        val sysRoot = PartitionNames.findSystemRoot(names)
        var folder = 0L
        for ((i, n) in names.withIndex()) {
            val size = maxOf(0L, files[i].second)
            if (PartitionNames.systemRel(sysRoot, n) != null) { folder += size; continue }
            val base = n.substringAfterLast('/')
            val part = PartKinds.classify(base, ByteArray(0), PartitionNames.bareOk(n, size), null)
            val mount = part.mount
            if (size <= 4096) continue
            if (mount != null) add(mount, beside + size, 0) else if (part.kind == PartKind.SUPER) temp(beside + size)
        }
        if (folder > 0) add("system", beside, folder)
    }

    private fun head(src: RandomSource, n: Int): ByteArray =
        ByteBuffer.allocate(minOf(src.size, n.toLong()).toInt()).also { src.read(0, it) }.array()

    private fun readHead(s: InputStream, n: Int): ByteArray {
        val b = ByteArray(n)
        var o = 0
        while (o < n) { val r = s.read(b, o, n - o); if (r <= 0) break; o += r }
        return b.copyOf(o)
    }

    private fun starts(h: ByteArray, vararg v: Int) = h.size >= v.size && v.indices.all { (h[it].toInt() and 255) == v[it] }

    private class SourceAt(ch: SeekableByteChannel, base: Long, override val size: Long) : RandomSource {
        private val whole = ChannelSource(ch, base, size)
        override fun read(pos: Long, dst: ByteBuffer) = whole.read(pos, dst)
    }

    private class SourceStream(private val src: RandomSource) : InputStream() {
        private var pos = 0L
        override fun read(): Int = ByteArray(1).let { if (read(it, 0, 1) < 0) -1 else it[0].toInt() and 255 }
        override fun read(b: ByteArray, off: Int, len: Int): Int {
            if (pos >= src.size) return -1
            val n = minOf(len.toLong(), src.size - pos).toInt()
            src.read(pos, ByteBuffer.wrap(b, off, n))
            pos += n
            return n
        }
        override fun skip(n: Long): Long = n.coerceIn(0, maxOf(0, src.size - pos)).also { pos += it }
    }

    private class SourceChannel(private val src: RandomSource) : SeekableByteChannel {
        private var pos = 0L
        override fun read(dst: ByteBuffer): Int {
            if (pos >= src.size) return -1
            val n = minOf(dst.remaining().toLong(), src.size - pos).toInt()
            val lim = dst.limit()
            dst.limit(dst.position() + n)
            src.read(pos, dst)
            dst.limit(lim)
            pos += n
            return n
        }
        override fun position() = pos
        override fun position(p: Long): SeekableByteChannel { pos = p; return this }
        override fun size() = src.size
        override fun isOpen() = true
        override fun close() {}
        override fun write(s: ByteBuffer): Int = throw UnsupportedOperationException()
        override fun truncate(s: Long): SeekableByteChannel = throw UnsupportedOperationException()
    }

    companion object {
        private const val ErofsFile = 1

        /** The unpacked size an lz4 frame declares in its header, if it does. */
        fun lz4Size(h: ByteArray): Long? {
            if (h.size < 14) return null
            val b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN)
            if (b.getInt(0) != 0x184D2204 || h[4].toInt() and 0x08 == 0) return null
            return b.getLong(6).takeIf { it in 0..(64L shl 30) }
        }

        /** Bytes of the blocks a block-OTA transfer list writes from new.dat ("new 4,0,32,64,96"). */
        fun newBlockBytes(list: String): Long = list.lineSequence().filter { it.startsWith("new ") }.sumOf { line ->
            val v = line.substring(4).split(',').mapNotNull { it.trim().toLongOrNull() }
            (1 until v.size - 1 step 2).sumOf { maxOf(0L, v[it + 1] - v[it]) }
        } * 4096

        /**
         * The least the files of an ext4 image can amount to, from the start of the image alone (raw, or a sparse image whose
         * first chunk is raw): the used blocks, less generous room for inode tables, journal and other bookkeeping.
         */
        fun treeAtLeast(head: ByteArray): Long {
            if (head.size < 2048) return 0
            val b = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN)
            var at = 1024
            if (b.getInt(0) == Simg2Img.MAGIC.toInt()) {
                val fileHeader = b.getShort(8).toInt()
                val chunkHeader = b.getShort(10).toInt()
                if (fileHeader !in 28..64 || chunkHeader !in 12..64 || b.getShort(fileHeader).toInt() and 0xffff != 0xCAC1) return 0
                at += fileHeader + chunkHeader
            }
            if (at + 0x154 > head.size || b.getShort(at + 0x38).toInt() and 0xffff != 0xEF53) return 0
            fun u32(o: Int) = b.getInt(at + o).toLong() and 0xffffffffL
            val logBlock = b.getInt(at + 0x18)
            if (logBlock !in 0..6) return 0
            val blockSize = 1024L shl logBlock
            val wide = b.getInt(at + 0x60) and 0x80 != 0
            val blocks = u32(0x4) or (if (wide) u32(0x150) shl 32 else 0)
            val free = u32(0xC) or (if (wide) u32(0x158) shl 32 else 0)
            val inodeSize = b.getShort(at + 0x58).toInt() and 0xffff
            val overhead = u32(0x0) * inodeSize + blocks * blockSize / 50 + (128L shl 20)
            return maxOf(0L, (blocks - free) * blockSize - overhead)
        }
    }
}
