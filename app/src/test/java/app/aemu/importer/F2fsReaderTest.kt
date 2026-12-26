package app.aemu.importer

import org.anarres.lzo.LzoAlgorithm
import org.anarres.lzo.LzoLibrary
import org.anarres.lzo.lzo_uintp
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder

class F2fsReaderTest {

    private fun memSource(bytes: ByteArray) = object : RandomSource {
        override val size: Long = bytes.size.toLong()
        override fun read(pos: Long, dst: ByteBuffer) {
            val p = pos.toInt()
            val count = minOf(dst.remaining(), maxOf(0, bytes.size - p))
            if (count > 0) dst.put(bytes, p, count)
            while (dst.hasRemaining()) dst.put(0)
        }
    }

    private fun copyBytes(reader: F2fsReader, node: F2fsReader.Node): ByteArray =
        ByteArrayOutputStream().also { reader.copy(node, it) }.toByteArray()

    @Test
    fun probesPrimaryAndBackupSuperblockAndRejectsNonF2fs() {
        val img = F2fsBuilder().apply {
            addInlineFile(rootIno, "hello.txt", "hi".toByteArray(), 0x81a4)
        }.build()

        assertTrue(F2fsReader.probe(memSource(img)))

        // Wipe block 0 (primary superblock) so only backup superblock in block 1 remains
        val backupOnly = img.copyOf()
        backupOnly.fill(0, 0, 4096)
        assertTrue(F2fsReader.probe(memSource(backupOnly)))
        val r = F2fsReader(memSource(backupOnly))
        assertEquals("hi", String(copyBytes(r, r.lookup("hello.txt")!!), Charsets.UTF_8))

        // Rejects non-F2FS and tiny buffers
        assertFalse(F2fsReader.probe(memSource(ByteArray(2048))))
        assertFalse(F2fsReader.probe(memSource(ByteArray(16384))))
    }

    @Test
    fun selectsHigherVersionValidCheckpointAndSupportsLargeNatBitmap() {
        // Put the real root inode in NAT shadow segment (segment 1) via MSB-first nat_bitmap bit 0 = 1,
        // and place an older/wrong checkpoint in pack 1 vs newer valid CP_LARGE_NAT_BITMAP checkpoint in pack 2.
        val b = F2fsBuilder(
            cpFlags = CP_UMOUNT_FLAG or CP_LARGE_NAT_BITMAP_FLAG,
            useShadowNatForBlock0 = true,
            cp1Version = 5L,
            cp2Version = 12L,
            corruptCp2 = false,
            activeCpPack = 2,
        )
        b.addInlineFile(b.rootIno, "marker", "from-cp2-shadow".toByteArray(), 0x81a4)
        val img = b.build()

        val r = F2fsReader(memSource(img))
        val node = r.lookup("marker")
        assertNotNull(node)
        assertEquals("from-cp2-shadow", String(copyBytes(r, node!!), Charsets.UTF_8))

        // Now corrupt CP2 CRC so reader must fall back to valid CP1
        val bFallback = F2fsBuilder(
            cpFlags = CP_UMOUNT_FLAG or CP_LARGE_NAT_BITMAP_FLAG,
            useShadowNatForBlock0 = true,
            cp1Version = 5L,
            cp2Version = 12L,
            corruptCp2 = true,
            activeCpPack = 1,
        )
        bFallback.addInlineFile(bFallback.rootIno, "marker", "from-cp1-fallback".toByteArray(), 0x81a4)
        val r2 = F2fsReader(memSource(bFallback.build()))
        assertEquals("from-cp1-fallback", String(copyBytes(r2, r2.lookup("marker")!!), Charsets.UTF_8))
    }

    @Test
    fun supportsCpPayloadNatBitmapLayout() {
        val b = F2fsBuilder(
            cpFlags = CP_UMOUNT_FLAG,
            cpPayload = 1,
            useShadowNatForBlock0 = true,
        )
        b.addInlineFile(b.rootIno, "payload.txt", "cp-payload-ok".toByteArray(), 0x81a4)
        val r = F2fsReader(memSource(b.build()))
        assertEquals("cp-payload-ok", String(copyBytes(r, r.lookup("payload.txt")!!), Charsets.UTF_8))
    }

    @Test
    fun resolvesNatJournalForCompactAndUmountSummaries() {
        for (flags in listOf(CP_UMOUNT_FLAG or CP_COMPACT_SUM_FLAG, CP_UMOUNT_FLAG)) {
            val b = F2fsBuilder(cpFlags = flags)
            val ino = b.addInlineFile(b.rootIno, "journaled.txt", "via-journal-$flags".toByteArray(), 0x81a4, putInJournalOnly = true)
            assertTrue(ino > 0)
            val r = F2fsReader(memSource(b.build()))
            val node = r.lookup("journaled.txt")
            assertNotNull("flags=$flags", node)
            assertEquals("via-journal-$flags", String(copyBytes(r, node!!), Charsets.UTF_8))
        }
    }

    @Test
    fun readsSamsungS22StyleReadOnlyImageWithInlineDentryFlexibleXattrAndSystemAsRoot() {
        val b = F2fsBuilder(
            feature = F2FS_FEATURE_EXTRA_ATTR or F2FS_FEATURE_FLEXIBLE_INLINE_XATTR or
                F2FS_FEATURE_COMPRESSION or F2FS_FEATURE_RO,
            segCountSsa = 0,
            useInlineDentry = true,
            extraIsize = 36,
            flexibleInlineXattrAddrs = 20,
        )
        b.addSymlink(b.rootIno, "init", "/system/bin/init", inline = true)
        val sysDir = b.addDir(b.rootIno, "system")
        b.addDir(b.rootIno, "lost+found")
        b.addInlineFile(sysDir, "build.prop", "ro.build.version.release=16\n".toByteArray(), 0x81a4)
        val longName = "samsung_one_ui_8_long_filename_entry.xml"
        b.addInlineFile(sysDir, longName, "<config/>".toByteArray(), 0x81a4)

        val binDir = b.addDir(sysDir, "bin")
        val payload = ByteArray(10000) { (it * 31 + 7).toByte() }
        // Make middle block a sparse hole (all zeros)
        payload.fill(0, 4096, 8192)
        b.addBlockFile(binDir, "init", payload, 0x81ed, sparseZeroBlocks = true)

        val r = F2fsReader(memSource(b.build()))
        val walked = LinkedHashMap<String, F2fsReader.Node>()
        r.walk { path, node -> walked[path] = node }

        // lost+found is skipped in walk
        assertFalse(walked.containsKey("lost+found"))
        assertTrue(walked.containsKey("init"))
        assertTrue(walked.containsKey("system"))
        assertTrue(walked.containsKey("system/build.prop"))
        assertTrue(walked.containsKey("system/$longName"))
        assertTrue(walked.containsKey("system/bin/init"))

        // Verify system-as-root detection matches Importer expectations
        assertTrue(
            AbLayout.isSystemAsRoot(
                r.lookup("init")?.type,
                r.lookup("system")?.type,
                r.lookup("system/build.prop") != null,
                r.lookup("system/framework") != null,
            ),
        )

        val initLink = r.lookup("init")!!
        assertEquals(2, initLink.type)
        assertEquals("/system/bin/init", initLink.target)

        val buildProp = r.lookup("system/build.prop")!!
        assertEquals(1, buildProp.type)
        assertEquals(0x81a4, r.fileMode(buildProp))
        assertEquals("ro.build.version.release=16\n", String(copyBytes(r, buildProp), Charsets.UTF_8))

        val initBin = r.lookup("system/bin/init")!!
        assertEquals(0x81ed, r.fileMode(initBin))
        assertArrayEquals(payload, copyBytes(r, initBin))
        assertNull(r.lookup("system/does-not-exist"))
    }

    @Test
    fun readsRegularDentryBlocksAndMultiLevelNodeChains() {
        val b = F2fsBuilder(useInlineDentry = false, extraIsize = 0, inlineXattr = false)
        // With 4 KiB blocks, no extra_attr, no inline_xattr:
        // inode holds 923 addrs; direct node holds 1018 addrs.
        // Build a file that reaches:
        // - inode i_addr[0]
        // - direct node i_nid[0] (logical block 923)
        // - indirect node i_nid[2] (logical block 923 + 1018 + 1018 = 2959)
        // - double-indirect node i_nid[4] (logical block 923 + 2*1018 + 2*1018*1018 = 2075607)
        // Keeping most blocks sparse so the image stays tiny!
        val addrsPerInode = 923
        val addrsPerBlock = 1018
        val blkInode = 0L
        val blkDirect0 = addrsPerInode.toLong() + 1
        val blkIndirect0 = addrsPerInode.toLong() + 2L * addrsPerBlock + 5
        val blkDoubleIndirect = addrsPerInode.toLong() + 2L * addrsPerBlock + 2L * addrsPerBlock * addrsPerBlock + 3

        val data0 = ByteArray(4096) { 0x11 }
        val dataD0 = ByteArray(4096) { 0x22 }
        val dataI0 = ByteArray(4096) { 0x33 }
        val dataDI = ByteArray(100) { 0x44 } // tail partial block

        val totalSize = blkDoubleIndirect * 4096L + dataDI.size
        b.addSparseMultiLevelFile(
            parentIno = b.rootIno,
            name = "huge.bin",
            fileSize = totalSize,
            blocks = mapOf(
                blkInode to data0,
                blkDirect0 to dataD0,
                blkIndirect0 to dataI0,
                blkDoubleIndirect to dataDI,
            ),
        )

        val r = F2fsReader(memSource(b.build()))
        val node = r.lookup("huge.bin")!!
        assertEquals(totalSize, node.size)

        // Verify via streaming verifier (avoid allocating 8+ GiB buffer)
        var pos = 0L
        val fastVerifier = object : java.io.OutputStream() {
            override fun write(v: Int) = write(byteArrayOf(v.toByte()), 0, 1)
            override fun write(buf: ByteArray, off: Int, len: Int) {
                val lblk = pos / 4096L
                val expectedBlk = when (lblk) {
                    blkInode -> data0
                    blkDirect0 -> dataD0
                    blkIndirect0 -> dataI0
                    blkDoubleIndirect -> dataDI
                    else -> null
                }
                if (expectedBlk == null) {
                    for (k in off until off + len) {
                        if (buf[k].toInt() != 0) throw AssertionError("Expected zero at lblk=$lblk")
                    }
                } else {
                    val inBlk = (pos % 4096L).toInt()
                    for (k in 0 until len) {
                        assertEquals("lblk=$lblk off=${inBlk + k}", expectedBlk[inBlk + k], buf[off + k])
                    }
                }
                pos += len
            }
        }
        r.copy(node, fastVerifier)
        assertEquals(totalSize, pos)
    }

    @Test
    fun decompressesLz4AndLzoClustersWithClusterAlignedNodeBoundaries() {
        val b = F2fsBuilder(
            feature = F2FS_FEATURE_EXTRA_ATTR or F2FS_FEATURE_COMPRESSION or F2FS_FEATURE_RO,
            segCountSsa = 0,
            extraIsize = 36,
            inlineXattr = true,
        )
        // With extraIsize=40 and default inline_xattr=50:
        // raw addrsCount = (4096 - 24 - 20 - 50*4 - (360 + 40)) / 4 = 863.
        // Linux addrs_per_page(inode, true) aligns down to cluster_size (4): 863 -> 860, so slots 860..862
        // in the inode are unused padding and cluster 215 (blocks 860..863) lives at direct node i_nid[0][0..3].
        val bAligned = F2fsBuilder(
            feature = F2FS_FEATURE_EXTRA_ATTR or F2FS_FEATURE_COMPRESSION or F2FS_FEATURE_RO,
            segCountSsa = 0,
            extraIsize = 40,
            inlineXattr = true,
        )
        val clusterBytes = 4 * 4096 // logClusterSize = 2 -> 16 KiB

        // Build 3 clusters of test data:
        // Cluster 0: highly compressible pattern (LZ4 compressed into 1 block, trailing NULL_ADDRs)
        val c0 = ByteArray(clusterBytes) { i -> ('A'.code + (i % 16)).toByte() }
        // Cluster 1: uncompressed fallback cluster (no COMPRESS_ADDR)
        val c1 = ByteArray(clusterBytes) { i -> ((i * 73 + 19) and 0xff).toByte() }
        // Cluster 2: partial tail cluster (5000 bytes, LZ4 compressed)
        val c2Full = ByteArray(clusterBytes)
        for (i in 0 until 5000) c2Full[i] = ('0'.code + (i % 10)).toByte()

        val expectedLz4 = ByteArray(clusterBytes * 2 + 5000)
        c0.copyInto(expectedLz4, 0)
        c1.copyInto(expectedLz4, clusterBytes)
        c2Full.copyInto(expectedLz4, clusterBytes * 2, 0, 5000)

        b.addCompressedFile(
            parentIno = b.rootIno,
            name = "libart.so",
            fileSize = expectedLz4.size.toLong(),
            algo = COMPRESS_LZ4,
            logClusterSize = 2,
            clusters = listOf(
                ClusterSpec.Compressed(lz4CompressSimple(c0)),
                ClusterSpec.Raw(c1),
                ClusterSpec.Compressed(lz4CompressSimple(c2Full)),
            ),
        )

        // LZO-compressed file
        val lzoPlain = ByteArray(clusterBytes) { i -> ((i / 32) and 0xff).toByte() }
        val lzoCompressed = lzoCompress(lzoPlain)
        b.addCompressedFile(
            parentIno = b.rootIno,
            name = "framework.jar",
            fileSize = 12345L,
            algo = COMPRESS_LZO,
            logClusterSize = 2,
            clusters = listOf(ClusterSpec.Compressed(lzoCompressed)),
        )

        val r = F2fsReader(memSource(b.build()))
        assertArrayEquals(expectedLz4, copyBytes(r, r.lookup("libart.so")!!))
        assertArrayEquals(lzoPlain.copyOf(12345), copyBytes(r, r.lookup("framework.jar")!!))

        // Unaligned inode addrsCount (863): ALIGN_DOWN(863, 4) = 860, so cluster 215 (blocks 860..863)
        // sits in directNode[0][0..3] rather than spanning inode[860..862] + directNode[0][0].
        val alignedPlain = ByteArray(clusterBytes) { i -> ('Z'.code - (i % 26)).toByte() }
        val alignedFileSize = 864L * 4096L
        bAligned.addMultiNodeCompressedFile(
            parentIno = bAligned.rootIno,
            name = "aligned.bin",
            fileSize = alignedFileSize,
            logClusterSize = 2,
            clusters = mapOf(215L to ClusterSpec.Compressed(lz4CompressSimple(alignedPlain))),
        )
        val rAligned = F2fsReader(memSource(bAligned.build()))
        val actualAligned = copyBytes(rAligned, rAligned.lookup("aligned.bin")!!)
        assertEquals(alignedFileSize.toInt(), actualAligned.size)
        for (i in 0 until 215 * clusterBytes) {
            if (actualAligned[i].toInt() != 0) throw AssertionError("Expected 0 at $i")
        }
        assertArrayEquals(alignedPlain, actualAligned.copyOfRange(215 * clusterBytes, 216 * clusterBytes))
    }

    @Test
    fun readsLargeCompressedFilesAcrossAlignedDirectAndIndirectNodes() {
        // Reproduces Samsung Galaxy S22+ F2FS_FEATURE_RO + F2FS_FEATURE_COMPRESSION layout:
        // extraIsize=36, default inline_xattr=50 -> inoAddrs = 864 (aligned to 4 and 16),
        // while DEF_ADDRS_PER_BLOCK = 1018 is NOT aligned to 4 (ALIGN_DOWN(1018, 4) = 1016,
        // leaving slots 1016..1017 unused in every direct node) nor to 16 (ALIGN_DOWN(1018, 16) = 1008).
        val b = F2fsBuilder(
            feature = F2FS_FEATURE_EXTRA_ATTR or F2FS_FEATURE_COMPRESSION or F2FS_FEATURE_RO,
            segCountSsa = 0,
            extraIsize = 36,
            inlineXattr = true,
        )

        // logClusterSize = 2 (4 blocks = 16 KiB per cluster), directAddrs = 1016:
        // - inode:     blocks 0..863      (clusters 0..215)
        // - i_nid[0]:  blocks 864..1879   (clusters 216..469; tail cluster 469 = slots 1012..1015)
        // - i_nid[1]:  blocks 1880..2895  (clusters 470..723; > 7.70 MB, e.g. surfaceflinger / runtime.apex)
        // - i_nid[2]:  blocks 2896..      (dnode 0: clusters 724..977; dnode 1: clusters 978..1231, > 16 MB)
        val cBytes4 = 4 * 4096
        val cIno = ByteArray(cBytes4) { i -> ('A'.code + (i % 16)).toByte() }
        val cD0Tail = ByteArray(cBytes4) { i -> ('a'.code + (i % 26)).toByte() }
        val cD1Head = ByteArray(cBytes4) { i -> ((i * 53 + 11) and 0xff).toByte() } // raw cluster in compressed inode (e.g. .apex)
        val cD1Tail = ByteArray(cBytes4) { i -> ('0'.code + (i % 10)).toByte() }
        val cInd0 = ByteArray(cBytes4) { i -> ('K'.code + (i % 16)).toByte() }
        val cInd1 = ByteArray(cBytes4) { i -> ((i * 97 + 3) and 0xff).toByte() } // raw tail in indirect dnode 1 (e.g. ZIP EOCD)

        val expected4 = mapOf(
            0L to cIno,
            469L to cD0Tail,
            470L to cD1Head,
            723L to cD1Tail,
            724L to cInd0,
            978L to cInd1,
        )
        val size4 = 978L * cBytes4 + 12345L // partial tail cluster in indirect dnode 1
        b.addMultiNodeCompressedFile(
            parentIno = b.rootIno,
            name = "com.android.runtime.apex",
            fileSize = size4,
            logClusterSize = 2,
            clusters = mapOf(
                0L to ClusterSpec.Compressed(lz4CompressSimple(cIno)),
                469L to ClusterSpec.Compressed(lz4CompressSimple(cD0Tail)),
                470L to ClusterSpec.Raw(cD1Head),
                723L to ClusterSpec.Compressed(lz4CompressSimple(cD1Tail)),
                724L to ClusterSpec.Compressed(lz4CompressSimple(cInd0)),
                978L to ClusterSpec.Raw(cInd1),
            ),
        )

        // logClusterSize = 4 (16 blocks = 64 KiB per cluster), directAddrs = ALIGN_DOWN(1018, 16) = 1008:
        // - inode:    blocks 0..863    (clusters 0..53)
        // - i_nid[0]: blocks 864..1871 (clusters 54..116)
        // - i_nid[1]: blocks 1872..    (cluster 117 starts at i_nid[1][0..15])
        val cBytes16 = 16 * 4096
        val c16D1 = ByteArray(cBytes16) { i -> ('M'.code + (i % 16)).toByte() }
        val size16 = 117L * cBytes16 + 5000L
        b.addMultiNodeCompressedFile(
            parentIno = b.rootIno,
            name = "cluster16.bin",
            fileSize = size16,
            logClusterSize = 4,
            clusters = mapOf(117L to ClusterSpec.Compressed(lz4CompressSimple(c16D1))),
        )

        // Directory with inherited F2FS_COMPR_FL must still be read normally (not treated as compressed file)
        val comprDir = b.addDir(b.rootIno, "compr_dir", flags = F2FS_COMPR_FL)
        b.addInlineFile(comprDir, "child.txt", "ok".toByteArray(), 0x81a4)

        val r = F2fsReader(memSource(b.build()))

        val actual4 = copyBytes(r, r.lookup("com.android.runtime.apex")!!)
        assertEquals(size4.toInt(), actual4.size)
        for (ci in 0L..978L) {
            val start = (ci * cBytes4).toInt()
            val end = minOf(actual4.size, start + cBytes4)
            val exp = expected4[ci]
            if (exp == null) {
                for (p in start until end) {
                    if (actual4[p].toInt() != 0) throw AssertionError("Expected 0 at cluster=$ci offset=${p - start}")
                }
            } else {
                assertArrayEquals("cluster=$ci", exp.copyOf(end - start), actual4.copyOfRange(start, end))
            }
        }

        val actual16 = copyBytes(r, r.lookup("cluster16.bin")!!)
        assertEquals(size16.toInt(), actual16.size)
        for (p in 0 until (117 * cBytes16)) {
            if (actual16[p].toInt() != 0) throw AssertionError("Expected 0 at $p")
        }
        assertArrayEquals(c16D1.copyOf(5000), actual16.copyOfRange(117 * cBytes16, actual16.size))

        assertEquals("ok", String(copyBytes(r, r.lookup("compr_dir/child.txt")!!), Charsets.UTF_8))
    }

    @Test
    fun rejectsEncryptedFilesAndDirectories() {
        val b = F2fsBuilder()
        b.addInlineFile(b.rootIno, "secret.bin", "enc".toByteArray(), 0x81a4, advise = FADVISE_ENCRYPT_BIT)
        val encDir = b.addDir(b.rootIno, "encdir", flags = F2FS_ENCRYPT_FL)
        b.addInlineFile(encDir, "inside.txt", "x".toByteArray(), 0x81a4)

        val r = F2fsReader(memSource(b.build()))
        val secret = r.lookup("secret.bin")!!
        assertThrows(IOException::class.java) { copyBytes(r, secret) }
        assertThrows(IOException::class.java) { r.lookup("encdir/inside.txt") }
    }

    // ---- Compression test helpers ----

    /** Minimal valid raw LZ4 block compressor emitting both literals and RLE/repeating matches. */
    private fun lz4CompressSimple(input: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        var pos = 0
        var anchor = 0
        val n = input.size

        fun emitSequence(litStart: Int, litLen: Int, matchOffset: Int, matchLen: Int) {
            val litToken = minOf(litLen, 15)
            val matchToken = if (matchOffset > 0) minOf(matchLen - 4, 15) else 0
            out.write((litToken shl 4) or matchToken)
            if (litLen >= 15) {
                var rem = litLen - 15
                while (rem >= 255) { out.write(255); rem -= 255 }
                out.write(rem)
            }
            out.write(input, litStart, litLen)
            if (matchOffset > 0) {
                out.write(matchOffset and 0xff)
                out.write((matchOffset ushr 8) and 0xff)
                if (matchLen - 4 >= 15) {
                    var rem = (matchLen - 4) - 15
                    while (rem >= 255) { out.write(255); rem -= 255 }
                    out.write(rem)
                }
            }
        }

        val lastMatchLimit = n - 12
        while (pos < lastMatchLimit) {
            // Check simple small periods (1, 10, 16, 26) for compact test compression
            var bestOff = 0
            var bestLen = 0
            for (d in intArrayOf(1, 10, 16, 26)) {
                if (pos >= d && input[pos] == input[pos - d]) {
                    var m = 0
                    while (pos + m < n - 5 && input[pos + m] == input[pos - d + m]) m++
                    if (m >= 4 && m > bestLen) {
                        bestOff = d
                        bestLen = m
                    }
                }
            }
            if (bestLen >= 4) {
                emitSequence(anchor, pos - anchor, bestOff, bestLen)
                pos += bestLen
                anchor = pos
            } else {
                pos++
            }
        }
        emitSequence(anchor, n - anchor, 0, 0)
        return out.toByteArray()
    }

    private fun lzoCompress(input: ByteArray): ByteArray {
        val comp = LzoLibrary.getInstance().newCompressor(LzoAlgorithm.LZO1X, null)
        val dst = ByteArray(input.size + input.size / 16 + 64)
        val dstLen = lzo_uintp(dst.size)
        val rc = comp.compress(input, 0, input.size, dst, 0, dstLen)
        assertEquals(0, rc)
        return dst.copyOf(dstLen.value)
    }

    // ---- Synthetic F2FS image builder ----

    private sealed class ClusterSpec {
        class Compressed(val data: ByteArray) : ClusterSpec()
        class Raw(val data: ByteArray) : ClusterSpec()
    }

    private class F2fsBuilder(
        private val feature: Int = F2FS_FEATURE_EXTRA_ATTR,
        private val segCountSsa: Int = 1,
        private val cpFlags: Int = CP_UMOUNT_FLAG,
        private val cpPayload: Int = 0,
        private val useShadowNatForBlock0: Boolean = false,
        private val cp1Version: Long = 1L,
        private val cp2Version: Long = 0L,
        private val corruptCp2: Boolean = false,
        private val activeCpPack: Int = 1,
        private val useInlineDentry: Boolean = true,
        private val extraIsize: Int = 36,
        private val inlineXattr: Boolean = true,
        private val flexibleInlineXattrAddrs: Int = 0,
    ) {
        private val blockSize = 4096
        private val logBlockSize = 12
        private val logBlocksPerSeg = 3
        private val blocksPerSeg = 1 shl logBlocksPerSeg // 8 blocks per segment

        private val cpBlkaddr = blocksPerSeg // seg 1 (pack 1 = blocks 8..15, pack 2 = blocks 16..23)
        private val sitBlkaddr = blocksPerSeg * 3 // seg 3
        private val natBlkaddr = blocksPerSeg * 4 // seg 4 (orig = 32..39, shadow = 40..47)
        private val ssaBlkaddr = blocksPerSeg * 6 // seg 6
        private val mainBlkaddr = blocksPerSeg * 7 // seg 7 (block 56+)

        val rootIno = 3
        private var nextIno = 4
        private var nextDataBlk = mainBlkaddr

        private val blocks = HashMap<Int, ByteArray>()
        private val natEntries = HashMap<Int, Int>()
        private val journalEntries = ArrayList<Pair<Int, Int>>()
        private val dirChildren = HashMap<Int, MutableList<Pair<String, Int>>>()
        private val dirFlags = HashMap<Int, Int>()

        init {
            dirChildren[rootIno] = ArrayList()
        }

        private fun allocBlock(): Int = nextDataBlk++

        private fun putBlock(blk: Int, data: ByteArray) {
            require(data.size == blockSize)
            blocks[blk] = data
        }

        private fun registerNode(nid: Int, blk: Int, journalOnly: Boolean = false) {
            if (journalOnly) {
                journalEntries.add(nid to blk)
            } else {
                natEntries[nid] = blk
            }
        }

        fun addDir(parentIno: Int, name: String, flags: Int = 0): Int {
            val ino = nextIno++
            dirChildren[ino] = ArrayList()
            dirFlags[ino] = flags
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        fun addInlineFile(
            parentIno: Int,
            name: String,
            data: ByteArray,
            mode: Int,
            advise: Int = 0,
            putInJournalOnly: Boolean = false,
        ): Int {
            val ino = nextIno++
            val blk = allocBlock()
            val (raw, addrsStart, _) = makeInodeBase(
                mode = mode,
                advise = advise,
                inlineFlags = baseInlineFlags() or F2FS_INLINE_DATA,
                size = data.size.toLong(),
            )
            data.copyInto(raw, addrsStart + 4)
            putBlock(blk, raw)
            registerNode(ino, blk, journalOnly = putInJournalOnly)
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        fun addSymlink(parentIno: Int, name: String, target: String, inline: Boolean): Int {
            val bytes = target.toByteArray(Charsets.UTF_8)
            return if (inline) {
                addInlineFile(parentIno, name, bytes, 0xA1FF)
            } else {
                addBlockFile(parentIno, name, bytes, 0xA1FF)
            }
        }

        fun addBlockFile(
            parentIno: Int,
            name: String,
            data: ByteArray,
            mode: Int,
            sparseZeroBlocks: Boolean = false,
        ): Int {
            val ino = nextIno++
            val blk = allocBlock()
            val (raw, addrsStart, addrsCount) = makeInodeBase(
                mode = mode,
                advise = 0,
                inlineFlags = baseInlineFlags(),
                size = data.size.toLong(),
            )
            val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            val numBlks = (data.size + blockSize - 1) / blockSize
            require(numBlks <= addrsCount)
            for (i in 0 until numBlks) {
                val slice = ByteArray(blockSize)
                val len = minOf(blockSize, data.size - i * blockSize)
                data.copyInto(slice, 0, i * blockSize, i * blockSize + len)
                if (sparseZeroBlocks && slice.all { it.toInt() == 0 }) {
                    bb.putInt(addrsStart + i * 4, 0)
                } else {
                    val dblk = allocBlock()
                    putBlock(dblk, slice)
                    bb.putInt(addrsStart + i * 4, dblk)
                }
            }
            putBlock(blk, raw)
            registerNode(ino, blk)
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        fun addSparseMultiLevelFile(
            parentIno: Int,
            name: String,
            fileSize: Long,
            blocks: Map<Long, ByteArray>,
        ): Int {
            val ino = nextIno++
            val inoBlk = allocBlock()
            val (raw, addrsStart, addrsCount) = makeInodeBase(
                mode = 0x81a4,
                advise = 0,
                inlineFlags = baseInlineFlags(),
                size = fileSize,
            )
            val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            val addrsPerBlock = (blockSize - 24) / 4
            val nidBase = blockSize - 24 - 20

            val d0End = addrsCount.toLong() + addrsPerBlock
            val d1End = d0End + addrsPerBlock
            val indSpan = addrsPerBlock.toLong() * addrsPerBlock
            val ind0End = d1End + indSpan
            val ind1End = ind0End + indSpan

            val directNodes = HashMap<Int, ByteArray>() // nid -> block
            val indNodes = HashMap<Int, ByteArray>()
            val dindNodes = HashMap<Int, ByteArray>()

            fun getOrCreateNode(map: HashMap<Int, ByteArray>, existingNid: Int, writeNid: (Int) -> Unit): ByteArray {
                if (existingNid > 0) return map[existingNid]!!
                val nid = nextIno++
                val arr = ByteArray(blockSize)
                map[nid] = arr
                writeNid(nid)
                return arr
            }

            for ((lblk, content) in blocks) {
                val dblk = allocBlock()
                val padded = ByteArray(blockSize)
                content.copyInto(padded, 0, 0, minOf(blockSize, content.size))
                putBlock(dblk, padded)

                when {
                    lblk < addrsCount -> bb.putInt(addrsStart + lblk.toInt() * 4, dblk)
                    lblk < d0End -> {
                        val dn = getOrCreateNode(directNodes, bb.getInt(nidBase)) { bb.putInt(nidBase, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN)
                            .putInt((lblk - addrsCount).toInt() * 4, dblk)
                    }
                    lblk < ind0End -> {
                        val rel = lblk - d1End
                        val dnIdx = (rel / addrsPerBlock).toInt()
                        val bIdx = (rel % addrsPerBlock).toInt()
                        val ind = getOrCreateNode(indNodes, bb.getInt(nidBase + 8)) { bb.putInt(nidBase + 8, it) }
                        val indBb = ByteBuffer.wrap(ind).order(ByteOrder.LITTLE_ENDIAN)
                        val dn = getOrCreateNode(directNodes, indBb.getInt(dnIdx * 4)) { indBb.putInt(dnIdx * 4, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN).putInt(bIdx * 4, dblk)
                    }
                    else -> {
                        val rel = lblk - ind1End
                        val indIdx = (rel / indSpan).toInt()
                        val rem = rel % indSpan
                        val dnIdx = (rem / addrsPerBlock).toInt()
                        val bIdx = (rem % addrsPerBlock).toInt()
                        val dind = getOrCreateNode(dindNodes, bb.getInt(nidBase + 16)) { bb.putInt(nidBase + 16, it) }
                        val dindBb = ByteBuffer.wrap(dind).order(ByteOrder.LITTLE_ENDIAN)
                        val ind = getOrCreateNode(indNodes, dindBb.getInt(indIdx * 4)) { dindBb.putInt(indIdx * 4, it) }
                        val indBb = ByteBuffer.wrap(ind).order(ByteOrder.LITTLE_ENDIAN)
                        val dn = getOrCreateNode(directNodes, indBb.getInt(dnIdx * 4)) { indBb.putInt(dnIdx * 4, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN).putInt(bIdx * 4, dblk)
                    }
                }
            }

            // Flush all allocated node blocks into NAT
            for (map in listOf(directNodes, indNodes, dindNodes)) {
                for ((nid, arr) in map) {
                    val nb = allocBlock()
                    putBlock(nb, arr)
                    registerNode(nid, nb)
                }
            }
            putBlock(inoBlk, raw)
            registerNode(ino, inoBlk)
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        fun addCompressedFile(
            parentIno: Int,
            name: String,
            fileSize: Long,
            algo: Int,
            logClusterSize: Int,
            clusters: List<ClusterSpec>,
        ): Int {
            val ino = nextIno++
            val inoBlk = allocBlock()
            val (raw, addrsStart, _) = makeInodeBase(
                mode = 0x81a4,
                advise = 0,
                inlineFlags = baseInlineFlags(),
                size = fileSize,
                flags = F2FS_COMPR_FL,
                comprAlgo = algo,
                logClusterSize = logClusterSize,
            )
            val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            val clusterSize = 1 shl logClusterSize
            var slot = 0
            for (spec in clusters) {
                when (spec) {
                    is ClusterSpec.Compressed -> {
                        val cbuf = wrapCompressHeader(spec.data)
                        val physCount = (cbuf.size + blockSize - 1) / blockSize
                        require(physCount < clusterSize)
                        bb.putInt(addrsStart + slot * 4, COMPRESS_ADDR)
                        for (i in 0 until physCount) {
                            val dblk = allocBlock()
                            val blk = ByteArray(blockSize)
                            cbuf.copyInto(blk, 0, i * blockSize, minOf(cbuf.size, (i + 1) * blockSize))
                            putBlock(dblk, blk)
                            bb.putInt(addrsStart + (slot + 1 + i) * 4, dblk)
                        }
                        // Remaining cluster slots left as 0 (NULL_ADDR, as in F2FS_COMPRESS_RELEASED)
                    }
                    is ClusterSpec.Raw -> {
                        for (i in 0 until clusterSize) {
                            val dblk = allocBlock()
                            val blk = ByteArray(blockSize)
                            spec.data.copyInto(blk, 0, i * blockSize, minOf(spec.data.size, (i + 1) * blockSize))
                            putBlock(dblk, blk)
                            bb.putInt(addrsStart + (slot + i) * 4, dblk)
                        }
                    }
                }
                slot += clusterSize
            }
            putBlock(inoBlk, raw)
            registerNode(ino, inoBlk)
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        fun addMultiNodeCompressedFile(
            parentIno: Int,
            name: String,
            fileSize: Long,
            logClusterSize: Int,
            clusters: Map<Long, ClusterSpec>,
            algo: Int = COMPRESS_LZ4,
        ): Int {
            val ino = nextIno++
            val inoBlk = allocBlock()
            val (raw, addrsStart, addrsCount) = makeInodeBase(
                mode = 0x81a4,
                advise = 0,
                inlineFlags = baseInlineFlags(),
                size = fileSize,
                flags = F2FS_COMPR_FL,
                comprAlgo = algo,
                logClusterSize = logClusterSize,
            )
            val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            val clusterSize = 1 shl logClusterSize
            val clusterMask = -clusterSize
            val inoAddrs = (addrsCount and clusterMask).toLong()
            val directAddrs = (((blockSize - 24) / 4) and clusterMask).toLong()
            val d0End = inoAddrs + directAddrs
            val d1End = d0End + directAddrs
            val nidBase = blockSize - 24 - 20

            val directNodes = HashMap<Int, ByteArray>()
            val indNodes = HashMap<Int, ByteArray>()

            fun getOrCreateNode(map: HashMap<Int, ByteArray>, existingNid: Int, writeNid: (Int) -> Unit): ByteArray {
                if (existingNid > 0) return map[existingNid]!!
                val nid = nextIno++
                val arr = ByteArray(blockSize)
                map[nid] = arr
                writeNid(nid)
                return arr
            }

            fun putAddr(lblk: Long, value: Int) {
                when {
                    lblk < inoAddrs -> bb.putInt(addrsStart + lblk.toInt() * 4, value)
                    lblk < d0End -> {
                        val dn = getOrCreateNode(directNodes, bb.getInt(nidBase)) { bb.putInt(nidBase, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN)
                            .putInt((lblk - inoAddrs).toInt() * 4, value)
                    }
                    lblk < d1End -> {
                        val dn = getOrCreateNode(directNodes, bb.getInt(nidBase + 4)) { bb.putInt(nidBase + 4, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN)
                            .putInt((lblk - d0End).toInt() * 4, value)
                    }
                    else -> {
                        val rel = lblk - d1End
                        val dnIdx = (rel / directAddrs).toInt()
                        val bIdx = (rel % directAddrs).toInt()
                        val ind = getOrCreateNode(indNodes, bb.getInt(nidBase + 8)) { bb.putInt(nidBase + 8, it) }
                        val indBb = ByteBuffer.wrap(ind).order(ByteOrder.LITTLE_ENDIAN)
                        val dn = getOrCreateNode(directNodes, indBb.getInt(dnIdx * 4)) { indBb.putInt(dnIdx * 4, it) }
                        ByteBuffer.wrap(dn).order(ByteOrder.LITTLE_ENDIAN).putInt(bIdx * 4, value)
                    }
                }
            }

            for ((clusterIdx, spec) in clusters) {
                val baseLblk = clusterIdx * clusterSize
                when (spec) {
                    is ClusterSpec.Compressed -> {
                        val cbuf = wrapCompressHeader(spec.data)
                        val physCount = (cbuf.size + blockSize - 1) / blockSize
                        require(physCount < clusterSize)
                        putAddr(baseLblk, COMPRESS_ADDR)
                        for (i in 0 until physCount) {
                            val dblk = allocBlock()
                            val blk = ByteArray(blockSize)
                            cbuf.copyInto(blk, 0, i * blockSize, minOf(cbuf.size, (i + 1) * blockSize))
                            putBlock(dblk, blk)
                            putAddr(baseLblk + 1 + i, dblk)
                        }
                    }
                    is ClusterSpec.Raw -> {
                        for (i in 0 until clusterSize) {
                            val dblk = allocBlock()
                            val blk = ByteArray(blockSize)
                            spec.data.copyInto(blk, 0, i * blockSize, minOf(spec.data.size, (i + 1) * blockSize))
                            putBlock(dblk, blk)
                            putAddr(baseLblk + i, dblk)
                        }
                    }
                }
            }

            for (map in listOf(directNodes, indNodes)) {
                for ((nid, arr) in map) {
                    val nb = allocBlock()
                    putBlock(nb, arr)
                    registerNode(nid, nb)
                }
            }
            putBlock(inoBlk, raw)
            registerNode(ino, inoBlk)
            dirChildren[parentIno]!!.add(name to ino)
            return ino
        }

        private fun wrapCompressHeader(compressed: ByteArray): ByteArray {
            val out = ByteArray(24 + compressed.size)
            ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(0, compressed.size)
            compressed.copyInto(out, 24)
            return out
        }

        private fun baseInlineFlags(): Int {
            var f = 0
            if (inlineXattr) f = f or F2FS_INLINE_XATTR
            if (extraIsize > 0) f = f or F2FS_EXTRA_ATTR
            return f
        }

        private fun makeInodeBase(
            mode: Int,
            advise: Int,
            inlineFlags: Int,
            size: Long,
            flags: Int = 0,
            comprAlgo: Int = 0,
            logClusterSize: Int = 0,
        ): Triple<ByteArray, Int, Int> {
            val raw = ByteArray(blockSize)
            val bb = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
            bb.putShort(0, mode.toShort())
            bb.put(2, advise.toByte())
            bb.put(3, inlineFlags.toByte())
            bb.putLong(16, size)
            bb.putInt(80, flags)
            if (extraIsize > 0) {
                bb.putShort(360, extraIsize.toShort())
                if (flexibleInlineXattrAddrs > 0) {
                    bb.putShort(362, flexibleInlineXattrAddrs.toShort())
                }
                if (extraIsize >= 36) {
                    bb.put(392, comprAlgo.toByte())
                    bb.put(393, logClusterSize.toByte())
                }
            }
            val xattrAddrs = when {
                !inlineXattr -> 0
                (feature and F2FS_FEATURE_FLEXIBLE_INLINE_XATTR) != 0 && flexibleInlineXattrAddrs > 0 -> flexibleInlineXattrAddrs
                else -> 50
            }
            val addrsStart = 360 + extraIsize
            val addrsEnd = blockSize - 24 - 20 - xattrAddrs * 4
            val addrsCount = (addrsEnd - addrsStart) / 4
            return Triple(raw, addrsStart, addrsCount)
        }

        private fun writeDentriesIntoArea(buf: ByteArray, base: Int, areaLen: Int, entries: List<Pair<String, Int>>) {
            val nrDentry = (areaLen * 8) / ((11 + 8) * 8 + 1)
            val bitmapSize = (nrDentry + 7) / 8
            val reserved = areaLen - bitmapSize - nrDentry * 19
            val dentryOff = base + bitmapSize + reserved
            val filenameOff = dentryOff + nrDentry * 11
            val bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN)

            var slot = 0
            for ((name, childIno) in entries) {
                val nameBytes = name.toByteArray(Charsets.UTF_8)
                val slots = (nameBytes.size + 7) ushr 3
                require(slot + slots <= nrDentry)
                // LSB-first dentry_bitmap (test_bit_le)
                buf[base + (slot ushr 3)] = (buf[base + (slot ushr 3)].toInt() or (1 shl (slot and 7))).toByte()
                val de = dentryOff + slot * 11
                bb.putInt(de, 0) // hash_code
                bb.putInt(de + 4, childIno)
                bb.putShort(de + 8, nameBytes.size.toShort())
                bb.put(de + 10, 1) // file_type
                nameBytes.copyInto(buf, filenameOff + slot * 8)
                slot += slots
            }
        }

        fun build(): ByteArray {
            // Materialize all directories
            for ((dirIno, children) in dirChildren) {
                val blk = allocBlock()
                if (useInlineDentry) {
                    val (raw, addrsStart, addrsCount) = makeInodeBase(
                        mode = 0x41ed,
                        advise = 0,
                        inlineFlags = baseInlineFlags() or F2FS_INLINE_DENTRY,
                        size = 0L,
                        flags = dirFlags[dirIno] ?: 0,
                    )
                    val inlineArea = (addrsCount - 1) * 4
                    ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN).putLong(16, inlineArea.toLong())
                    writeDentriesIntoArea(raw, addrsStart + 4, inlineArea, children)
                    putBlock(blk, raw)
                } else {
                    val (raw, addrsStart, _) = makeInodeBase(
                        mode = 0x41ed,
                        advise = 0,
                        inlineFlags = baseInlineFlags(),
                        size = blockSize.toLong(),
                        flags = dirFlags[dirIno] ?: 0,
                    )
                    val dblk = allocBlock()
                    val dentryBlock = ByteArray(blockSize)
                    writeDentriesIntoArea(dentryBlock, 0, blockSize, children)
                    putBlock(dblk, dentryBlock)
                    ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN).putInt(addrsStart, dblk)
                    putBlock(blk, raw)
                }
                registerNode(dirIno, blk)
            }

            // Write NAT blocks (segment 0 = natBlkaddr, shadow segment 1 = natBlkaddr + blocksPerSeg)
            val natEntriesPerBlock = blockSize / 9
            val natBlockMap = HashMap<Int, ByteArray>()
            for ((nid, blkAddr) in natEntries) {
                val blockOff = nid / natEntriesPerBlock
                val idx = nid % natEntriesPerBlock
                val targetSegOff = if (blockOff == 0 && useShadowNatForBlock0) blocksPerSeg else 0
                val natBlk = natBlkaddr + (blockOff shl 1) - (blockOff and (blocksPerSeg - 1)) + targetSegOff
                val arr = natBlockMap.getOrPut(natBlk) { ByteArray(blockSize) }
                val bb = ByteBuffer.wrap(arr).order(ByteOrder.LITTLE_ENDIAN)
                bb.put(idx * 9, 1) // version
                bb.putInt(idx * 9 + 1, nid)
                bb.putInt(idx * 9 + 5, blkAddr)
            }
            for ((natBlk, arr) in natBlockMap) putBlock(natBlk, arr)

            // Write superblock at block 0 (offset 1024) and backup at block 1 (offset 1024)
            val sb = ByteArray(blockSize)
            val sbb = ByteBuffer.wrap(sb).order(ByteOrder.LITTLE_ENDIAN)
            sbb.putInt(1024 + 0, F2fsReader.MAGIC)
            sbb.putInt(1024 + 16, logBlockSize)
            sbb.putInt(1024 + 20, logBlocksPerSeg)
            sbb.putInt(1024 + 64, segCountSsa)
            sbb.putInt(1024 + 76, cpBlkaddr)
            sbb.putInt(1024 + 80, sitBlkaddr)
            sbb.putInt(1024 + 84, natBlkaddr)
            sbb.putInt(1024 + 88, ssaBlkaddr)
            sbb.putInt(1024 + 92, mainBlkaddr)
            sbb.putInt(1024 + 96, rootIno)
            sbb.putInt(1024 + 1664, cpPayload)
            sbb.putInt(1024 + 2180, feature)
            putBlock(0, sb.copyOf())
            putBlock(1, sb.copyOf())

            // Write checkpoints
            writeCheckpointPack(
                startBlk = cpBlkaddr,
                version = cp1Version,
                useRealNat = (activeCpPack == 1),
                corruptCrc = false,
            )
            if (cp2Version > 0L) {
                writeCheckpointPack(
                    startBlk = cpBlkaddr + blocksPerSeg,
                    version = cp2Version,
                    useRealNat = (activeCpPack == 2),
                    corruptCrc = corruptCp2,
                )
            }

            val totalBlocks = maxOf(nextDataBlk + 2, mainBlkaddr + 8)
            val out = ByteArray(totalBlocks * blockSize)
            for ((blk, arr) in blocks) {
                arr.copyInto(out, blk * blockSize)
            }
            return out
        }

        private fun writeCheckpointPack(startBlk: Int, version: Long, useRealNat: Boolean, corruptCrc: Boolean) {
            val hasJournal = journalEntries.isNotEmpty()
            val startSum = 1 + cpPayload
            val totalBlks = 1 + cpPayload + (if (hasJournal) 1 else 0) + 1
            val largeNat = (cpFlags and CP_LARGE_NAT_BITMAP_FLAG) != 0
            val sitBitmapSize = 64
            val natBitmapSize = 64
            val chksumOff = if (largeNat) 192 else blockSize - 4

            val hdr = ByteArray(blockSize)
            val hb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
            hb.putLong(0, version)
            hb.putInt(132, cpFlags)
            hb.putInt(136, totalBlks)
            hb.putInt(140, startSum)
            hb.putInt(156, sitBitmapSize)
            hb.putInt(160, natBitmapSize)
            hb.putInt(164, chksumOff)

            val natOff = when {
                largeNat -> 192 + 4
                cpPayload > 0 -> 192
                else -> 192 + sitBitmapSize
            }
            if (useRealNat && useShadowNatForBlock0) {
                // MSB-first bit 0 = 0x80
                hdr[natOff] = (hdr[natOff].toInt() or 0x80).toByte()
            } else if (!useRealNat && !useShadowNatForBlock0) {
                // Point inactive CP to empty shadow segment
                hdr[natOff] = (hdr[natOff].toInt() or 0x80).toByte()
            }

            val crc = F2fsReader.checkpointCrc(hdr, chksumOff)
            hb.putInt(chksumOff, if (corruptCrc) crc xor 0x55AA55AA else crc)

            putBlock(startBlk, hdr)
            for (p in 1..cpPayload) putBlock(startBlk + p, ByteArray(blockSize))

            if (hasJournal) {
                val sumBlk = ByteArray(blockSize)
                val sb = ByteBuffer.wrap(sumBlk).order(ByteOrder.LITTLE_ENDIAN)
                val compact = (cpFlags and CP_COMPACT_SUM_FLAG) != 0
                val jOff = if (compact) 0 else 512 * 7
                sb.putShort(jOff, journalEntries.size.toShort())
                for (i in journalEntries.indices) {
                    val (nid, blkAddr) = journalEntries[i]
                    val e = jOff + 2 + i * 13
                    sb.putInt(e, nid)
                    sb.put(e + 4, 1)
                    sb.putInt(e + 5, nid)
                    sb.putInt(e + 9, blkAddr)
                }
                if (!compact) {
                    sumBlk[blockSize - 5] = 0 // SUM_TYPE_DATA
                }
                putBlock(startBlk + startSum, sumBlk)
            }

            // Footer is a mirror of header with same version + valid CRC
            val ftr = hdr.copyOf()
            putBlock(startBlk + totalBlks - 1, ftr)
        }
    }

    companion object {
        private const val CP_UMOUNT_FLAG = 0x00000001
        private const val CP_COMPACT_SUM_FLAG = 0x00000004
        private const val CP_LARGE_NAT_BITMAP_FLAG = 0x00000400

        private const val F2FS_FEATURE_EXTRA_ATTR = 0x0008
        private const val F2FS_FEATURE_FLEXIBLE_INLINE_XATTR = 0x0040
        private const val F2FS_FEATURE_COMPRESSION = 0x2000
        private const val F2FS_FEATURE_RO = 0x4000

        private const val F2FS_INLINE_XATTR = 0x01
        private const val F2FS_INLINE_DATA = 0x02
        private const val F2FS_INLINE_DENTRY = 0x04
        private const val F2FS_EXTRA_ATTR = 0x20

        private const val FADVISE_ENCRYPT_BIT = 0x04
        private const val F2FS_COMPR_FL = 0x00000004
        private const val F2FS_ENCRYPT_FL = 0x00000800

        private const val COMPRESS_ADDR = 0xFFFFFFFE.toInt()
        private const val COMPRESS_LZO = 0
        private const val COMPRESS_LZ4 = 1
    }
}
