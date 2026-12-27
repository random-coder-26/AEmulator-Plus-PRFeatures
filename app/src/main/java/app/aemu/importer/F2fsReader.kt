package app.aemu.importer

import app.aemu.archive.ArcStreams
import com.github.luben.zstd.Zstd
import org.anarres.lzo.LzoAlgorithm
import org.anarres.lzo.LzoLibrary
import org.anarres.lzo.lzo_uintp
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ConcurrentHashMap

/**
 * Read-only F2FS reader (Samsung Galaxy S22-era `F2FS_FEATURE_RO` system/vendor/product images and standard F2FS
 * images), read without mounting.
 *
 * On-disk layout:
 *   - Superblock at byte offset 1024 (block 0) with a backup copy in block 1.
 *   - Two checkpoint packs at `cp_blkaddr` and `cp_blkaddr + blocksPerSeg`; the valid pack with the higher
 *     `checkpoint_ver` provides the NAT version bitmap (`CP_LARGE_NAT_BITMAP_FLAG`, `cp_payload > 0`, or default)
 *     and the `NAT_JOURNAL` stored in the summary area (compacted or standard).
 *   - Dual-segment NAT maps `nid -> block_addr` using MSB-first bit tests on the NAT bitmap (`f2fs_test_bit`).
 *   - Inodes support `F2FS_EXTRA_ATTR`, `F2FS_INLINE_XATTR` (default and flexible), `F2FS_INLINE_DATA`,
 *     `F2FS_INLINE_DENTRY` (LSB-first `dentry_bitmap`), direct/indirect/double-indirect node chains, and cluster
 *     compression (`F2FS_COMPR_FL` + `COMPRESS_ADDR`: LZ4, ZSTD, LZO).
 *   - Read-only (`F2FS_FEATURE_RO`) images omit the SSA area and work without it.
 */
class F2fsReader(private val src: RandomSource, private val checkCancelled: () -> Unit = {}) {
    val blockSize: Int
    val feature: Int
    private val blocksPerSeg: Int
    private val natBlkaddr: Long
    private val rootIno: Int
    private val addrsPerBlock: Int
    private val nidsPerBlock: Int
    private val natEntriesPerBlock: Int
    private val natBitmap: ByteArray
    private val natJournal: Map<Int, Long>
    private val natBlockCache = ConcurrentHashMap<Long, ByteArray>()

    /** [type] matches the other readers: 1 regular file, 2 symlink, 3 directory. */
    class Node internal constructor(
        val ino: Int,
        val type: Int,
        val mode: Int,
        val size: Long,
        val target: String = "",
        internal val inode: Inode,
    )

    internal class Inode(
        val ino: Int,
        val mode: Int,
        val advise: Int,
        val inlineFlags: Int,
        val size: Long,
        val flags: Int,
        val comprAlgo: Int,
        val logClusterSize: Int,
        val addrsStart: Int,
        val addrsCount: Int,
        val nids: IntArray,
        val raw: ByteArray,
    ) {
        val isDir get() = (mode and S_IFMT) == S_IFDIR
        val isFile get() = (mode and S_IFMT) == S_IFREG
        val isLink get() = (mode and S_IFMT) == S_IFLNK
        val hasInlineData get() = (inlineFlags and F2FS_INLINE_DATA) != 0
        val hasInlineDentry get() = (inlineFlags and F2FS_INLINE_DENTRY) != 0
        val isCompressed get() = isFile && (flags and F2FS_COMPR_FL) != 0 && logClusterSize in 2..8
        val isEncrypted get() = (advise and FADVISE_ENCRYPT_BIT) != 0 || (flags and F2FS_ENCRYPT_FL) != 0
        val inlineDataOffset get() = addrsStart + 4
        val maxInlineData get() = maxOf(0, (addrsCount - 1) * 4)
    }

    init {
        val sb = readSuperblock()
        val logBlockSize = sb.getInt(16)
        if (logBlockSize !in 12..16) throw IOException("F2FS: unsupported block size 2^$logBlockSize")
        blockSize = 1 shl logBlockSize
        val logBlocksPerSeg = sb.getInt(20)
        if (logBlocksPerSeg !in 1..16) throw IOException("F2FS: unsupported segment size 2^$logBlocksPerSeg blocks")
        blocksPerSeg = 1 shl logBlocksPerSeg
        val segCountSsa = sb.getInt(64).toLong() and 0xffffffffL
        val cpBlkaddr = sb.getInt(76).toLong() and 0xffffffffL
        natBlkaddr = sb.getInt(84).toLong() and 0xffffffffL
        val ssaBlkaddr = sb.getInt(88).toLong() and 0xffffffffL
        rootIno = sb.getInt(96)
        val cpPayload = sb.getInt(1664)
        feature = sb.getInt(2180)
        if (cpPayload < 0 || cpPayload > blocksPerSeg) throw IOException("F2FS: invalid cp_payload $cpPayload")

        addrsPerBlock = (blockSize - NODE_FOOTER_SIZE) / 4
        nidsPerBlock = addrsPerBlock
        natEntriesPerBlock = blockSize / NAT_ENTRY_SIZE

        val cp = loadCheckpoint(cpBlkaddr, cpPayload, ssaBlkaddr, segCountSsa)
        natBitmap = cp.natBitmap
        natJournal = cp.natJournal
    }

    private fun readSuperblock(): ByteBuffer {
        for (off in SUPER_OFFSETS) {
            if (src.size < off + SUPER_SIZE) continue
            val b = ByteBuffer.wrap(readBytes(off, SUPER_SIZE)).order(ByteOrder.LITTLE_ENDIAN)
            if (isValidSuperHeader(b, off)) return b
        }
        throw IOException("not an F2FS image")
    }

    private class Checkpoint(val natBitmap: ByteArray, val natJournal: Map<Int, Long>)
    private class CpCandidate(
        val startBlk: Long,
        val version: Long,
        val crcOk: Boolean,
        val flags: Int,
        val totalBlks: Int,
        val startSum: Int,
        val sitBitmapSize: Int,
        val natBitmapSize: Int,
        val chksumOff: Int,
        val curHotDataSegno: Long,
    )

    private fun loadCheckpoint(cpBlkaddr: Long, cpPayload: Int, ssaBlkaddr: Long, segCountSsa: Long): Checkpoint {
        val c1 = probeCheckpoint(cpBlkaddr)
        val c2 = probeCheckpoint(cpBlkaddr + blocksPerSeg)
        val picked = listOfNotNull(c1, c2)
            .sortedWith(compareByDescending<CpCandidate> { it.crcOk }.thenComparator { a, b ->
                java.lang.Long.compareUnsigned(b.version, a.version)
            })
            .firstOrNull() ?: throw IOException("F2FS: no valid checkpoint found")

        val cpBlocks = 1 + cpPayload
        val cpData = readBytes(picked.startBlk * blockSize, cpBlocks * blockSize)
        val natOff = when {
            (picked.flags and CP_LARGE_NAT_BITMAP_FLAG) != 0 ->
                if (picked.chksumOff == CP_MIN_CHKSUM_OFFSET) CP_MIN_CHKSUM_OFFSET + 4 else CP_MIN_CHKSUM_OFFSET
            cpPayload > 0 -> CP_MIN_CHKSUM_OFFSET
            else -> CP_MIN_CHKSUM_OFFSET + picked.sitBitmapSize
        }
        if (natOff < CP_MIN_CHKSUM_OFFSET || picked.natBitmapSize < 0 || natOff.toLong() + picked.natBitmapSize > cpData.size) {
            throw IOException("F2FS: invalid NAT bitmap bounds ($natOff + ${picked.natBitmapSize} > ${cpData.size})")
        }
        val bitmap = cpData.copyOfRange(natOff, natOff + picked.natBitmapSize)

        val journal = HashMap<Int, Long>()
        val sumEntriesSize = SUMMARY_SIZE * ENTRIES_IN_SUM
        val sumJournalSize = blockSize - SUM_FOOTER_SIZE - sumEntriesSize
        if (sumJournalSize >= 2) {
            val compact = (picked.flags and CP_COMPACT_SUM_FLAG) != 0
            val umount = (picked.flags and CP_UMOUNT_FLAG) != 0
            if (compact && picked.startSum in 1 until picked.totalBlks - 1) {
                val sumBlk = readBlock(picked.startBlk + picked.startSum)
                parseNatJournal(sumBlk, 0, sumJournalSize, journal)
            } else if (umount && picked.startSum in 1 until picked.totalBlks - 1) {
                val sumBlk = readBlock(picked.startBlk + picked.startSum)
                if ((sumBlk[blockSize - SUM_FOOTER_SIZE].toInt() and 0xff) == SUM_TYPE_DATA) {
                    parseNatJournal(sumBlk, sumEntriesSize, sumJournalSize, journal)
                }
            } else if (!umount && segCountSsa > 0 && picked.curHotDataSegno < segCountSsa * blocksPerSeg) {
                val sumBlk = readBlock(ssaBlkaddr + picked.curHotDataSegno)
                if ((sumBlk[blockSize - SUM_FOOTER_SIZE].toInt() and 0xff) == SUM_TYPE_DATA) {
                    parseNatJournal(sumBlk, sumEntriesSize, sumJournalSize, journal)
                }
            }
        }
        return Checkpoint(bitmap, journal)
    }

    private fun probeCheckpoint(startBlk: Long): CpCandidate? {
        if ((startBlk + 2) * blockSize > src.size) return null
        val hdr = readBlock(startBlk)
        val hb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
        val ver = hb.getLong(0)
        val curHotDataSegno = hb.getInt(84).toLong() and 0xffffffffL
        val flags = hb.getInt(132)
        val totalBlks = hb.getInt(136)
        val startSum = hb.getInt(140)
        val sitSize = hb.getInt(156)
        val natSize = hb.getInt(160)
        val chksumOff = hb.getInt(164)
        if (totalBlks < 2 || totalBlks > blocksPerSeg) return null
        if (sitSize < 0 || natSize < 0) return null
        if ((startBlk + totalBlks) * blockSize > src.size) return null

        val ftr = readBlock(startBlk + totalBlks - 1)
        val fb = ByteBuffer.wrap(ftr).order(ByteOrder.LITTLE_ENDIAN)
        if (fb.getLong(0) != ver) return null

        val crcOk = if (chksumOff in CP_MIN_CHKSUM_OFFSET..(blockSize - 4)) {
            checkpointCrc(hdr, chksumOff) == hb.getInt(chksumOff) &&
                checkpointCrc(ftr, chksumOff) == fb.getInt(chksumOff)
        } else {
            false
        }
        return CpCandidate(startBlk, ver, crcOk, flags, totalBlks, startSum, sitSize, natSize, chksumOff, curHotDataSegno)
    }

    private fun parseNatJournal(blk: ByteArray, off: Int, maxLen: Int, out: MutableMap<Int, Long>) {
        if (off < 0 || off + maxLen > blk.size || maxLen < 2) return
        val bb = ByteBuffer.wrap(blk).order(ByteOrder.LITTLE_ENDIAN)
        val count = bb.getShort(off).toInt() and 0xffff
        val maxEntries = (maxLen - 2) / NAT_JOURNAL_ENTRY_SIZE
        if (count == 0 || count > maxEntries) return
        for (i in 0 until count) {
            val e = off + 2 + i * NAT_JOURNAL_ENTRY_SIZE
            val nid = bb.getInt(e)
            val blkAddr = bb.getInt(e + 9).toLong() and 0xffffffffL
            if (nid > 0) out[nid] = blkAddr
        }
    }

    private fun readBytes(pos: Long, n: Int): ByteArray {
        val buf = ByteArray(n)
        src.read(pos, ByteBuffer.wrap(buf))
        return buf
    }

    private fun readBlock(blkAddr: Long): ByteArray = readBytes(blkAddr * blockSize, blockSize)

    /** Resolves a node ID to its on-disk block address via the NAT journal and dual-segment NAT. */
    private fun nidToBlkAddr(nid: Int): Long {
        if (nid <= 0) return 0L
        natJournal[nid]?.let { return it }
        val blockOff = nid / natEntriesPerBlock
        val entryIdx = nid % natEntriesPerBlock
        var natBlk = natBlkaddr + (blockOff.toLong() shl 1) - (blockOff and (blocksPerSeg - 1))
        val byteIdx = blockOff ushr 3
        if (byteIdx < natBitmap.size && (natBitmap[byteIdx].toInt() and (0x80 ushr (blockOff and 7))) != 0) {
            natBlk += blocksPerSeg
        }
        val natBlock = natBlockCache.computeIfAbsent(natBlk) { readBlock(it) }
        val off = entryIdx * NAT_ENTRY_SIZE + 5
        return ((natBlock[off].toInt() and 0xff) or
            ((natBlock[off + 1].toInt() and 0xff) shl 8) or
            ((natBlock[off + 2].toInt() and 0xff) shl 16) or
            ((natBlock[off + 3].toInt() and 0xff) shl 24)).toLong() and 0xffffffffL
    }

    private fun readInode(ino: Int): Inode? {
        val blkAddr = nidToBlkAddr(ino)
        if (blkAddr == 0L || blkAddr == NEW_ADDR || blkAddr == COMPRESS_ADDR) return null
        val raw = readBlock(blkAddr)
        val b = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
        val mode = b.getShort(0).toInt() and 0xffff
        val advise = b.get(2).toInt() and 0xff
        val inlineFlags = b.get(3).toInt() and 0xff
        val size = b.getLong(16)
        val flags = b.getInt(80)

        val hasExtra = (inlineFlags and F2FS_EXTRA_ATTR) != 0
        val extraIsize = if (hasExtra) (b.getShort(OFFSET_END_OF_I_EXT).toInt() and 0xffff) else 0
        if (extraIsize % 4 != 0 || OFFSET_END_OF_I_EXT + extraIsize > blockSize - NODE_FOOTER_SIZE - SIZE_OF_I_NID) {
            throw IOException("F2FS: invalid i_extra_isize $extraIsize in inode $ino")
        }

        val hasInlineXattr = (inlineFlags and F2FS_INLINE_XATTR) != 0
        val inlineXattrAddrs = when {
            !hasInlineXattr -> 0
            (feature and F2FS_FEATURE_FLEXIBLE_INLINE_XATTR) != 0 && hasExtra && extraIsize >= 4 ->
                b.getShort(OFFSET_END_OF_I_EXT + 2).toInt() and 0xffff
            else -> DEFAULT_INLINE_XATTR_ADDRS
        }

        val sbHasCompression = (feature and F2FS_FEATURE_COMPRESSION) != 0
        val comprAlgo = if (sbHasCompression && hasExtra && extraIsize >= 33) (b.get(OFFSET_END_OF_I_EXT + 32).toInt() and 0xff) else 0
        val logClusterSize = if (sbHasCompression && hasExtra && extraIsize >= 34) (b.get(OFFSET_END_OF_I_EXT + 33).toInt() and 0xff) else 0

        val addrsStart = OFFSET_END_OF_I_EXT + extraIsize
        val addrsEnd = blockSize - NODE_FOOTER_SIZE - SIZE_OF_I_NID - inlineXattrAddrs * 4
        if (addrsEnd < addrsStart) throw IOException("F2FS: invalid inline xattr size $inlineXattrAddrs in inode $ino")
        val addrsCount = (addrsEnd - addrsStart) / 4

        val nidBase = blockSize - NODE_FOOTER_SIZE - SIZE_OF_I_NID
        val nids = IntArray(5) { b.getInt(nidBase + it * 4) }

        return Inode(ino, mode, advise, inlineFlags, size, flags, comprAlgo, logClusterSize, addrsStart, addrsCount, nids, raw)
    }

    private fun nodeOf(inode: Inode): Node? = when {
        inode.isDir -> Node(inode.ino, 3, inode.mode, 0, "", inode)
        inode.isLink -> Node(inode.ino, 2, inode.mode, 0, readSymlink(inode), inode)
        inode.isFile -> Node(inode.ino, 1, inode.mode, inode.size, "", inode)
        else -> null // devices, fifos, sockets: the guest makes its own
    }

    private fun readSymlink(inode: Inode): String {
        if (inode.size <= 0L) return ""
        if (inode.size > 65536L) throw IOException("F2FS: symlink too long (${inode.size} bytes)")
        val baos = ByteArrayOutputStream(inode.size.toInt())
        copyInode(inode, baos)
        return String(baos.toByteArray(), Charsets.UTF_8)
    }

    fun fileMode(node: Node): Int = node.mode

    fun lookup(path: String): Node? {
        var ino = readInode(rootIno) ?: return null
        for (part in path.split('/').filter { it.isNotEmpty() }) {
            if (!ino.isDir) return null
            val childIno = listDir(ino).firstOrNull { it.first == part }?.second ?: return null
            ino = readInode(childIno) ?: return null
        }
        return nodeOf(ino)
    }

    fun walk(visit: (String, Node) -> Unit) {
        val seen = HashSet<Int>()
        walkDir(rootIno, "", 0, seen, visit)
    }

    private fun walkDir(ino: Int, path: String, depth: Int, seen: MutableSet<Int>, visit: (String, Node) -> Unit) {
        if (depth > 64 || !seen.add(ino)) return
        val dir = readInode(ino) ?: return
        if (!dir.isDir) return
        for ((name, childIno) in listDir(dir)) {
            checkCancelled()
            if (path.isEmpty() && name == "lost+found") continue
            val p = if (path.isEmpty()) name else "$path/$name"
            val child = readInode(childIno) ?: continue
            val n = nodeOf(child) ?: continue
            visit(p, n)
            if (n.type == 3) walkDir(childIno, p, depth + 1, seen, visit)
        }
    }

    private fun listDir(dir: Inode): List<Pair<String, Int>> {
        if (dir.isEncrypted) throw IOException("F2FS: encrypted directory (inode ${dir.ino}) is not supported")
        val out = ArrayList<Pair<String, Int>>()
        if (dir.hasInlineDentry) {
            parseDentryArea(dir.raw, dir.inlineDataOffset, dir.maxInlineData, out)
            return out
        }
        val totalBlocks = (dir.size + blockSize - 1) / blockSize
        val cursor = BlockCursor(dir)
        for (lblk in 0L until totalBlocks) {
            checkCancelled()
            val blkAddr = cursor.blockAddr(lblk)
            if (blkAddr == 0L || blkAddr == NEW_ADDR || blkAddr == COMPRESS_ADDR) continue
            val blk = readBlock(blkAddr)
            parseDentryArea(blk, 0, blockSize, out)
        }
        return out
    }

    private fun parseDentryArea(buf: ByteArray, base: Int, areaLen: Int, out: MutableList<Pair<String, Int>>) {
        if (areaLen < MIN_INLINE_DENTRY_SIZE || base + areaLen > buf.size) return
        val nrDentry = (areaLen * 8) / ((SIZE_OF_DIR_ENTRY + F2FS_SLOT_LEN) * 8 + 1)
        if (nrDentry <= 0) return
        val bitmapSize = (nrDentry + 7) / 8
        val reserved = areaLen - bitmapSize - nrDentry * (SIZE_OF_DIR_ENTRY + F2FS_SLOT_LEN)
        val dentryOff = base + bitmapSize + reserved
        val filenameOff = dentryOff + nrDentry * SIZE_OF_DIR_ENTRY
        val bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN)

        var slot = 0
        while (slot < nrDentry) {
            val valid = ((buf[base + (slot ushr 3)].toInt() ushr (slot and 7)) and 1) != 0
            if (!valid) {
                slot++
                continue
            }
            val de = dentryOff + slot * SIZE_OF_DIR_ENTRY
            val childIno = bb.getInt(de + 4)
            val nameLen = bb.getShort(de + 8).toInt() and 0xffff
            if (nameLen == 0) {
                slot++
                continue
            }
            val slots = (nameLen + F2FS_SLOT_LEN - 1) ushr 3
            if (slot + slots > nrDentry || nameLen > F2FS_NAME_LEN) {
                throw IOException("F2FS: corrupt directory entry (nameLen=$nameLen, slot=$slot/$nrDentry)")
            }
            val name = String(buf, filenameOff + slot * F2FS_SLOT_LEN, nameLen, Charsets.UTF_8)
            slot += slots
            if (childIno == 0 || name == "." || name == ".." || name.isEmpty() || name.contains('/')) continue
            out.add(name to childIno)
        }
    }

    fun copy(node: Node, out: OutputStream) {
        copyInode(node.inode, out)
    }

    private fun copyInode(inode: Inode, out: OutputStream) {
        if (inode.isEncrypted) throw IOException("F2FS: encrypted file (inode ${inode.ino}) is not supported")
        if (inode.size <= 0L) return
        if (inode.hasInlineData) {
            val avail = minOf(inode.size, inode.maxInlineData.toLong()).toInt()
            if (avail > 0) out.write(inode.raw, inode.inlineDataOffset, avail)
            if (inode.size > avail) writeZeros(out, inode.size - avail)
            return
        }

        val cursor = BlockCursor(inode)
        val zeros = ByteArray(blockSize)
        var remaining = inode.size

        if (inode.isCompressed) {
            val clusterSize = 1 shl inode.logClusterSize
            val clusterBytes = clusterSize * blockSize
            var clusterBlk = 0L
            val addrs = LongArray(clusterSize)
            while (remaining > 0L) {
                checkCancelled()
                for (i in 0 until clusterSize) addrs[i] = cursor.blockAddr(clusterBlk + i)
                val want = minOf(remaining, clusterBytes.toLong()).toInt()
                if (addrs[0] == COMPRESS_ADDR) {
                    val plain = decompressCluster(inode, addrs, clusterBytes, want)
                    out.write(plain, 0, want)
                    remaining -= want
                } else {
                    for (i in 0 until clusterSize) {
                        if (remaining <= 0L) break
                        val n = minOf(remaining, blockSize.toLong()).toInt()
                        val a = addrs[i]
                        if (a == 0L || a == NEW_ADDR || a == COMPRESS_ADDR) {
                            out.write(zeros, 0, n)
                        } else {
                            val blk = readBlock(a)
                            out.write(blk, 0, n)
                        }
                        remaining -= n
                    }
                }
                clusterBlk += clusterSize
            }
            return
        }

        var lblk = 0L
        while (remaining > 0L) {
            checkCancelled()
            val n = minOf(remaining, blockSize.toLong()).toInt()
            val a = cursor.blockAddr(lblk++)
            if (a == 0L || a == NEW_ADDR) {
                out.write(zeros, 0, n)
            } else {
                val blk = readBlock(a)
                out.write(blk, 0, n)
            }
            remaining -= n
        }
    }

    private fun writeZeros(out: OutputStream, count: Long) {
        val zeros = ByteArray(minOf(count, 65536L).toInt())
        var left = count
        while (left > 0L) {
            checkCancelled()
            val n = minOf(left, zeros.size.toLong()).toInt()
            out.write(zeros, 0, n)
            left -= n
        }
    }

    private fun decompressCluster(inode: Inode, addrs: LongArray, clusterBytes: Int, wantBytes: Int): ByteArray {
        val physBlocks = ArrayList<Long>(addrs.size)
        for (i in 1 until addrs.size) {
            val a = addrs[i]
            if (a != 0L && a != NEW_ADDR && a != COMPRESS_ADDR) physBlocks.add(a)
        }
        if (physBlocks.isEmpty()) throw IOException("F2FS: compressed cluster has no data blocks (inode ${inode.ino})")

        val cbuf = ByteArray(physBlocks.size * blockSize)
        for (i in physBlocks.indices) {
            src.read(physBlocks[i] * blockSize, ByteBuffer.wrap(cbuf, i * blockSize, blockSize))
        }
        val clen = ByteBuffer.wrap(cbuf, 0, 4).order(ByteOrder.LITTLE_ENDIAN).int
        if (clen <= 0 || clen > cbuf.size - COMPRESS_HEADER_SIZE) {
            throw IOException("F2FS: invalid compressed cluster length $clen (buf=${cbuf.size}, inode ${inode.ino})")
        }

        val out = ByteArray(clusterBytes)
        val decoded = when (inode.comprAlgo) {
            COMPRESS_LZ4 -> {
                try {
                    ArcStreams.lz4BlockPartial(cbuf, COMPRESS_HEADER_SIZE, clen, out, 0, clusterBytes)
                } catch (e: IOException) {
                    throw IOException("F2FS: corrupt LZ4 cluster in inode ${inode.ino}", e)
                }
            }
            COMPRESS_ZSTD -> {
                val n = Zstd.decompress(out, cbuf.copyOfRange(COMPRESS_HEADER_SIZE, COMPRESS_HEADER_SIZE + clen))
                if (Zstd.isError(n)) throw IOException("F2FS: zstd error in inode ${inode.ino}: ${Zstd.getErrorName(n)}")
                n.toInt()
            }
            COMPRESS_LZO, COMPRESS_LZORLE -> {
                val n = lzo_uintp(clusterBytes)
                val code = LzoLibrary.getInstance().newDecompressor(LzoAlgorithm.LZO1X, null)
                    .decompress(cbuf, COMPRESS_HEADER_SIZE, clen, out, 0, n)
                if (code != 0) {
                    val algoName = if (inode.comprAlgo == COMPRESS_LZORLE) "LZO-RLE" else "LZO"
                    throw IOException("F2FS: $algoName decompression error $code in inode ${inode.ino}")
                }
                n.value
            }
            else -> throw IOException("F2FS: unsupported compression algorithm ${inode.comprAlgo} in inode ${inode.ino}")
        }
        if (decoded < wantBytes) {
            throw IOException("F2FS: compressed cluster truncated ($decoded < $wantBytes in inode ${inode.ino})")
        }
        return out
    }

    /**
     * Per-call node block cache for walking an inode's direct/indirect/double-indirect tree. Thread-safe by confinement.
     *
     * Matches Linux `addrs_per_page()` / `get_node_path()`: for compressed regular files (`f2fs_compressed_file`),
     * both `ADDRS_PER_INODE` and `ADDRS_PER_BLOCK` are aligned down to `1 << logClusterSize` so compressed clusters
     * never cross node boundaries (e.g. `1018 -> 1016` for 4-block clusters), while `NIDS_PER_BLOCK` stays unaligned.
     */
    private inner class BlockCursor(private val inode: Inode) {
        private val clusterMask = if (inode.isCompressed) -(1 shl inode.logClusterSize) else -1
        private val inoAddrs = inode.addrsCount and clusterMask
        private val directAddrs = addrsPerBlock and clusterMask
        private val inoEnd = inoAddrs.toLong()
        private val d0End = inoEnd + directAddrs
        private val d1End = d0End + directAddrs
        private val indSpan = nidsPerBlock.toLong() * directAddrs
        private val ind0End = d1End + indSpan
        private val ind1End = ind0End + indSpan

        private var cachedDnodeNid = 0
        private var cachedDnode: ByteBuffer? = null
        private var cachedIndNid = 0
        private var cachedInd: ByteBuffer? = null
        private var cachedDindNid = 0
        private var cachedDind: ByteBuffer? = null

        private val inoBuf = ByteBuffer.wrap(inode.raw).order(ByteOrder.LITTLE_ENDIAN)

        fun blockAddr(lblk: Long): Long = when {
            lblk < inoEnd -> u32(inoBuf, inode.addrsStart + lblk.toInt() * 4)
            lblk < d0End -> directAddr(inode.nids[0], (lblk - inoEnd).toInt())
            lblk < d1End -> directAddr(inode.nids[1], (lblk - d0End).toInt())
            lblk < ind0End -> indirectAddr(inode.nids[2], lblk - d1End)
            lblk < ind1End -> indirectAddr(inode.nids[3], lblk - ind0End)
            else -> doubleIndirectAddr(inode.nids[4], lblk - ind1End)
        }

        private fun directAddr(nid: Int, idx: Int): Long {
            if (nid <= 0) return 0L
            val buf = if (nid == cachedDnodeNid && cachedDnode != null) cachedDnode!! else {
                val blkAddr = nidToBlkAddr(nid)
                if (blkAddr == 0L || blkAddr == NEW_ADDR || blkAddr == COMPRESS_ADDR) return 0L
                ByteBuffer.wrap(readBlock(blkAddr)).order(ByteOrder.LITTLE_ENDIAN).also {
                    cachedDnodeNid = nid
                    cachedDnode = it
                }
            }
            return u32(buf, idx * 4)
        }

        private fun indirectAddr(indNid: Int, rel: Long): Long {
            if (indNid <= 0 || directAddrs <= 0) return 0L
            val dnodeIdx = (rel / directAddrs).toInt()
            val blkIdx = (rel % directAddrs).toInt()
            if (dnodeIdx >= nidsPerBlock) return 0L
            val buf = if (indNid == cachedIndNid && cachedInd != null) cachedInd!! else {
                val blkAddr = nidToBlkAddr(indNid)
                if (blkAddr == 0L || blkAddr == NEW_ADDR || blkAddr == COMPRESS_ADDR) return 0L
                ByteBuffer.wrap(readBlock(blkAddr)).order(ByteOrder.LITTLE_ENDIAN).also {
                    cachedIndNid = indNid
                    cachedInd = it
                }
            }
            return directAddr(buf.getInt(dnodeIdx * 4), blkIdx)
        }

        private fun doubleIndirectAddr(dindNid: Int, rel: Long): Long {
            if (dindNid <= 0 || indSpan <= 0L) return 0L
            val indIdx = (rel / indSpan).toInt()
            val rem = rel % indSpan
            if (indIdx >= nidsPerBlock) return 0L
            val buf = if (dindNid == cachedDindNid && cachedDind != null) cachedDind!! else {
                val blkAddr = nidToBlkAddr(dindNid)
                if (blkAddr == 0L || blkAddr == NEW_ADDR || blkAddr == COMPRESS_ADDR) return 0L
                ByteBuffer.wrap(readBlock(blkAddr)).order(ByteOrder.LITTLE_ENDIAN).also {
                    cachedDindNid = dindNid
                    cachedDind = it
                }
            }
            return indirectAddr(buf.getInt(indIdx * 4), rem)
        }

        private fun u32(b: ByteBuffer, off: Int): Long = b.getInt(off).toLong() and 0xffffffffL
    }

    companion object {
        const val MAGIC = 0xF2F52010.toInt()
        private const val SUPER_SIZE = 3072
        private val SUPER_OFFSETS = longArrayOf(1024L, 1024L + 4096L, 1024L + 16384L)

        private const val CP_UMOUNT_FLAG = 0x00000001
        private const val CP_COMPACT_SUM_FLAG = 0x00000004
        private const val CP_LARGE_NAT_BITMAP_FLAG = 0x00000400
        private const val CP_MIN_CHKSUM_OFFSET = 192

        private const val F2FS_FEATURE_FLEXIBLE_INLINE_XATTR = 0x0040
        private const val F2FS_FEATURE_COMPRESSION = 0x2000

        private const val F2FS_INLINE_XATTR = 0x01
        private const val F2FS_INLINE_DATA = 0x02
        private const val F2FS_INLINE_DENTRY = 0x04
        private const val F2FS_EXTRA_ATTR = 0x20

        private const val FADVISE_ENCRYPT_BIT = 0x04
        private const val F2FS_COMPR_FL = 0x00000004
        private const val F2FS_ENCRYPT_FL = 0x00000800

        private const val OFFSET_END_OF_I_EXT = 360
        private const val SIZE_OF_I_NID = 20
        private const val NODE_FOOTER_SIZE = 24
        private const val DEFAULT_INLINE_XATTR_ADDRS = 50

        private const val NAT_ENTRY_SIZE = 9
        private const val NAT_JOURNAL_ENTRY_SIZE = 13
        private const val ENTRIES_IN_SUM = 512
        private const val SUMMARY_SIZE = 7
        private const val SUM_FOOTER_SIZE = 5
        private const val SUM_TYPE_DATA = 0

        private const val SIZE_OF_DIR_ENTRY = 11
        private const val F2FS_SLOT_LEN = 8
        private const val F2FS_NAME_LEN = 255
        private const val MIN_INLINE_DENTRY_SIZE = 40

        private const val NEW_ADDR = 0xFFFFFFFFL
        private const val COMPRESS_ADDR = 0xFFFFFFFEL
        private const val COMPRESS_HEADER_SIZE = 24
        private const val COMPRESS_LZO = 0
        private const val COMPRESS_LZ4 = 1
        private const val COMPRESS_ZSTD = 2
        private const val COMPRESS_LZORLE = 3

        private const val S_IFMT = 0xF000
        private const val S_IFDIR = 0x4000
        private const val S_IFREG = 0x8000
        private const val S_IFLNK = 0xA000

        private val CRC_TABLE = IntArray(256) { i ->
            var c = i
            repeat(8) { c = if ((c and 1) != 0) (c ushr 1) xor 0xEDB88320.toInt() else (c ushr 1) }
            c
        }

        internal fun crc32Le(seed: Int, data: ByteArray, off: Int, len: Int): Int {
            var crc = seed
            for (i in off until off + len) {
                crc = (crc ushr 8) xor CRC_TABLE[(crc xor data[i].toInt()) and 0xff]
            }
            return crc
        }

        internal fun checkpointCrc(blk: ByteArray, chksumOff: Int): Int {
            var crc = crc32Le(MAGIC, blk, 0, chksumOff)
            val after = chksumOff + 4
            if (after < blk.size) crc = crc32Le(crc, blk, after, blk.size - after)
            return crc
        }

        private fun isValidSuperHeader(b: ByteBuffer, off: Long): Boolean {
            if (b.getInt(0) != MAGIC) return false
            val logBlockSize = b.getInt(16)
            val logBlocksPerSeg = b.getInt(20)
            if (logBlockSize !in 12..16 || logBlocksPerSeg !in 1..16) return false
            return off == 1024L || off == 1024L + (1L shl logBlockSize)
        }

        /** F2FS superblock magic at byte 1024 (block 0) or backup superblock (block 1). */
        fun probe(src: RandomSource): Boolean = runCatching {
            if (src.size < 4096) return false
            val b = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN)
            for (off in SUPER_OFFSETS) {
                if (src.size < off + 24) continue
                b.clear()
                src.read(off, b)
                b.flip()
                if (isValidSuperHeader(b, off)) return true
            }
            false
        }.getOrDefault(false)
    }
}
