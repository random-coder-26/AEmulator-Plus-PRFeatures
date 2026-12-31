/* AEmulator Plus addition, 2026-12-28: "Import from clipboard" - firmware from a git repository (JGit). GPL-3.0; see NOTICE.md. */
package app.aemu.catalog

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import org.apache.commons.compress.archivers.tar.TarArchiveEntry
import org.apache.commons.compress.archivers.tar.TarArchiveOutputStream
import org.apache.commons.compress.archivers.tar.TarConstants
import org.eclipse.jgit.api.Git
import org.eclipse.jgit.api.TransportConfigCallback
import org.eclipse.jgit.lib.Constants
import org.eclipse.jgit.lib.FileMode
import org.eclipse.jgit.lib.ObjectId
import org.eclipse.jgit.lib.ObjectReader
import org.eclipse.jgit.lib.ProgressMonitor
import org.eclipse.jgit.lib.Ref
import org.eclipse.jgit.lib.Repository
import org.eclipse.jgit.revwalk.RevWalk
import org.eclipse.jgit.storage.file.WindowCacheConfig
import org.eclipse.jgit.transport.RefSpec
import org.eclipse.jgit.transport.TagOpt
import org.eclipse.jgit.transport.Transport
import org.eclipse.jgit.transport.TransportHttp
import org.eclipse.jgit.treewalk.TreeWalk
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.atomic.AtomicBoolean

/** Why a repository could not be turned into firmware, in a form the screen can word in the person's language. */
class GitImportException(val kind: Kind, val detail: String? = null, cause: Throwable? = null) :
    IOException("git import: $kind${detail?.let { " ($it)" } ?: ""}", cause) {
    enum class Kind {
        /** The repository is not there, or the host does not serve it over https. */
        NOT_FOUND,
        /** It needs a login. */
        AUTH,
        /** The branch or tag of the link is not in it ([detail] is its name). */
        BRANCH,
        /** Nothing has been pushed. */
        EMPTY,
        /** None of its files is a firmware partition. */
        NO_PARTITIONS,
        /** It has boot / recovery images but no system partition. */
        NO_SYSTEM,
        /** The partition images are Git LFS pointers; the real files are not in the repository. */
        LFS,
        /** [detail] is "needed MB/free MB", or null when only the error is known. */
        NO_SPACE,
        /** Anything else: [detail] is the error's own text. */
        OTHER,
    }
}

/**
 * Firmware from a git repository, e.g. a device dump (`https://dumps.tadiphone.dev/dumps/<brand>/<device>`, one firmware per branch).
 *
 *  1. The address is asked for its branches (ls-remote) and the one the link names, or the default one, is chosen.
 *  2. Only that branch is fetched, into a bare repository in [repoDir] (no tags, no other branches, no working tree: a dump has
 *     tens of thousands of files, and a checkout would be a second copy of all of them on the phone's storage).
 *  3. The partitions are streamed from the repository's objects into [outDir]: image files as they are, and each partition folder
 *     (`system/`, `vendor/`, `product/` ...) as one `<partition>.tar` that keeps the file modes and the symbolic links. That is what
 *     the importer reads as the files of a partition, just like a `vendor.tar` of a firmware package.
 *  4. The repository is deleted.
 *
 * The caller hands [outDir]'s files to the importer. Nothing here touches Android; JGit does the git work.
 */
object GitImport {
    sealed interface Step {
        /** Asking the server which branches it has. */
        data object Checking : Step
        /** Receiving the branch; [percent] of the work (objects received, then deltas resolved). */
        data class Cloning(val percent: Int) : Step
        /** Writing [name]: [done] of [total] bytes of all the partitions ([total] is -1 until the size is known). */
        data class Extracting(val name: String, val done: Long, val total: Long) : Step
    }

    /** The branch (or tag) to fetch: [ref] is its full name. */
    private class Target(val url: String, val ref: String)
    private class ImagePick(val name: String, val group: String, val id: ObjectId, val depth: Int, val size: Long)
    private class FolderPick(val group: String, val treeId: ObjectId)

    @Volatile private var configured = false

    /** Tries per request of the git work: the first with the defaults, the others (after a pause) with the plainest protocol. */
    private const val ATTEMPTS = 4
    private const val FETCH_ATTEMPTS = 3

    /**
     * What a real git client calls itself. On Android JGit would announce the platform's "Dalvik/..." agent, and a host behind a
     * firewall may drop such connections without a word, which shows up as "Connection reset".
     */
    private const val GIT_AGENT = "git/2.43.0"

    private val httpTweaks = TransportConfigCallback { t: Transport ->
        if (t is TransportHttp) t.setAdditionalHeaders(mapOf("User-Agent" to GIT_AGENT))
    }

    /** Whether trying again can help: the connection was cut, timed out, or the server (or a proxy before it) was busy. */
    private fun isTransient(t: Throwable): Boolean {
        val chain = generateSequence(t) { it.cause }.take(8).toList()
        if (chain.any { it is CancellationException }) return false
        if (chain.any { it is java.net.SocketException || it is java.net.SocketTimeoutException || it is java.io.EOFException || it is javax.net.ssl.SSLException }) return true
        val text = chain.joinToString(" | ") { it.message ?: it.javaClass.simpleName }.lowercase()
        return listOf("reset", "broken pipe", "unexpected end", "premature", "timed out", "timeout", "connection closed",
            "stream was reset", "502", "503", "504", "429", "too many requests").any { it in text }
    }

    /** Sleeps [ms] in short steps so a cancellation is noticed. */
    private fun pause(ms: Long, cancelled: () -> Boolean) {
        var left = ms
        while (left > 0) {
            if (cancelled()) throw CancellationException("cancelled")
            val step = minOf(left, 200L)
            Thread.sleep(step)
            left -= step
        }
    }

    private fun configure(home: File) {
        if (configured) return
        synchronized(this) {
            if (configured) return
            // JGit looks for the user's git config under user.home; Android has none
            if (System.getProperty("user.home").isNullOrBlank()) System.setProperty("user.home", home.absolutePath)
            // a dump's pack holds files of hundreds of MB: big objects are streamed, and the caches stay small
            WindowCacheConfig().apply {
                packedGitLimit = 64L shl 20
                packedGitWindowSize = 1 shl 20
                setPackedGitMMAP(false)
                deltaBaseCacheLimit = 8 shl 20
                streamFileThreshold = 8 shl 20
                // there is no JMX on Android
                exposeStatsViaJmx = false
            }.install()
            configured = true
        }
    }

    /**
     * Fetches [src] into [repoDir] and writes its partitions to [outDir]; returns the files written (never empty). Both folders are
     * made here; [repoDir] is removed again, [outDir] too when this fails. [home] is any private folder, for JGit's settings.
     *
     * The git work blocks (JGit only looks at a cancellation between two objects, and a dump holds images of a gigabyte), so it runs
     * on a thread of its own: cancelling the coroutine returns at once, and the thread stops at its next check (every few
     * hundred KB while writing, between objects while receiving) and removes its folders. Give every run folders of its own.
     */
    suspend fun run(src: GitSource, repoDir: File, outDir: File, home: File, onStep: (Step) -> Unit): List<File> {
        configure(home)
        val stop = AtomicBoolean(false)
        val result = CompletableDeferred<List<File>>()
        Thread({
            try { result.complete(work(src, repoDir, outDir, { stop.get() }, onStep)) }
            catch (t: Throwable) { result.completeExceptionally(t) }
        }, "git-import").apply { isDaemon = true; start() }
        try {
            return result.await()
        } finally {
            if (!result.isCompleted) stop.set(true)
        }
    }

    private fun work(src: GitSource, repoDir: File, outDir: File, cancelled: () -> Boolean, onStep: (Step) -> Unit): List<File> {
        onStep(Step.Checking)
        val target = locate(src, cancelled)
        repoDir.deleteRecursively()
        outDir.deleteRecursively()
        if (!repoDir.mkdirs() || !outDir.mkdirs()) throw GitImportException(GitImportException.Kind.OTHER, "cannot create ${repoDir.parent}")
        try {
            return Git.init().setBare(true).setDirectory(repoDir).call().use { git ->
                fetch(git, target, cancelled, onStep)
                extract(git.repository, target, outDir, cancelled, onStep)
            }
        } catch (t: Throwable) {
            outDir.deleteRecursively()
            if (cancelled() || t is CancellationException) throw CancellationException("cancelled")
            throw explain(t)
        } finally {
            repoDir.deleteRecursively()
        }
    }

    /** Removes what a run that was killed left behind (folders of [parent] older than [maxAgeMs]). */
    fun purgeStale(parent: File, maxAgeMs: Long = 24L * 3600_000L) {
        val now = System.currentTimeMillis()
        parent.listFiles()?.forEach { if (it.isDirectory && it.name.startsWith("git-") && now - it.lastModified() > maxAgeMs) it.deleteRecursively() }
    }

    // ------------------------------------------------------------------ 1. which branch

    private fun locate(src: GitSource, cancelled: () -> Boolean): Target {
        var failure: Throwable? = null
        for (url in src.repoUrls) {
            var refs: Map<String, Ref>? = null
            var attempt = 0
            while (refs == null) {
                if (cancelled()) throw CancellationException("cancelled")
                try {
                    refs = Git.lsRemoteRepository().setRemote(url).setTimeout(30).setTransportConfigCallback(httpTweaks).callAsMap()
                } catch (e: Exception) {
                    if (failure == null) failure = e
                    if (++attempt >= ATTEMPTS || !isTransient(e)) break
                    pause(1500L * attempt, cancelled)
                }
            }
            if (refs == null) continue
            if (refs.isEmpty()) throw GitImportException(GitImportException.Kind.EMPTY)
            val ref = choose(refs, src.branches)
                ?: throw GitImportException(GitImportException.Kind.BRANCH, src.branches.firstOrNull())
            return Target(url, ref)
        }
        val f = failure ?: IOException("no address")
        val described = describe(f, "checking the repository")
        if (described is GitImportException && described.kind == GitImportException.Kind.OTHER && isTransient(f))
            throw GitImportException(GitImportException.Kind.OTHER, "${described.detail}; ${src.repoUrls.first()} answers: ${probe(src.repoUrls.first())}", f)
        throw described
    }

    /** The full name of the branch (or tag) to take: the first of [wanted] the repository has, or its default branch when none was named. */
    private fun choose(refs: Map<String, Ref>, wanted: List<String>): String? {
        for (b in wanted) {
            if ("refs/heads/$b" in refs) return "refs/heads/$b"
            if ("refs/tags/$b" in refs) return "refs/tags/$b"
        }
        if (wanted.isNotEmpty()) return null
        val head = refs["HEAD"]
        val symbolic = head?.takeIf { it.isSymbolic }?.target?.name
        if (symbolic != null && symbolic in refs) return symbolic
        val heads = refs.values.filter { it.name.startsWith("refs/heads/") }
        val id = head?.objectId
        val same = if (id != null) heads.filter { it.objectId == id } else emptyList()
        return (same.ifEmpty { heads }).let { list ->
            list.firstOrNull { it.name == "refs/heads/main" } ?: list.firstOrNull { it.name == "refs/heads/master" } ?: list.firstOrNull()
        }?.name
    }

    // ------------------------------------------------------------------ 2. fetch

    /**
     * A dump's pack is hundreds of MB and the server (or a firewall before it) may cut the connection part way. A failed fetch leaves
     * nothing behind, so it is simply started again, after a pause and with protocol version 0 (the plain one, which every server
     * and proxy handles) from the second try on.
     */
    private fun fetch(git: Git, target: Target, cancelled: () -> Boolean, onStep: (Step) -> Unit) {
        val started = System.nanoTime()
        var attempt = 0
        while (true) {
            // the server may take minutes to prepare a big branch before the first byte comes: show the repository, not "checking"
            onStep(Step.Cloning(0))
            try {
                git.fetch()
                    .setRemote(target.url)
                    .setRefSpecs(RefSpec("+${target.ref}:${target.ref}"))
                    .setTagOpt(TagOpt.NO_TAGS)
                    .setTimeout(120)
                    .setTransportConfigCallback(httpTweaks)
                    .setProgressMonitor(Monitor(cancelled) { onStep(Step.Cloning(it)) })
                    .call()
                return
            } catch (t: Throwable) {
                if (cancelled() || t is CancellationException) throw t
                attempt++
                if (attempt >= FETCH_ATTEMPTS || !isTransient(t)) {
                    val secs = (System.nanoTime() - started) / 1_000_000_000L
                    throw describe(t, "receiving ${target.ref.removePrefix("refs/heads/")} from ${target.url}, try $attempt of $FETCH_ATTEMPTS, $secs s")
                }
                git.repository.config.apply { setString("protocol", null, "version", "0"); save() }
                pause(3000L * attempt, cancelled)
            }
        }
    }

    /**
     * JGit's progress as one percentage: the first task with a known amount of work is receiving the objects (the first 80 %), the
     * second is resolving the deltas. (The tasks are told apart by their order, not by their titles, which JGit translates.)
     */
    private class Monitor(private val stop: () -> Boolean, private val onPercent: (Int) -> Unit) : ProgressMonitor {
        private var counted = 0
        private var total = 0
        private var done = 0
        private var last = 0L
        override fun start(totalTasks: Int) {}
        override fun beginTask(title: String?, totalWork: Int) {
            total = totalWork; done = 0
            if (totalWork > 0) counted++
            report(true)
        }
        override fun update(completed: Int) { done += completed; report(false) }
        override fun endTask() { done = total; report(true) }
        override fun isCancelled(): Boolean = stop()
        private fun report(force: Boolean) {
            if (total <= 0 || counted == 0) return
            val now = System.nanoTime()
            if (!force && now - last < 200_000_000L) return
            last = now
            val f = (done.toDouble() / total).coerceIn(0.0, 1.0)
            onPercent(if (counted == 1) (f * 80).toInt() else (80 + f * 19).toInt())
        }
    }

    // ------------------------------------------------------------------ 3. partitions out of the objects

    private fun extract(repo: Repository, target: Target, outDir: File, cancelled: () -> Boolean, onStep: (Step) -> Unit): List<File> {
        val tip = repo.resolve(target.ref) ?: throw GitImportException(GitImportException.Kind.EMPTY)
        RevWalk(repo).use { rw ->
            val commit = rw.parseCommit(tip)
            val modMs = commit.commitTime * 1000L
            repo.newObjectReader().use { reader ->
                onStep(Step.Extracting("", 0, -1))
                val plan = scan(repo, reader, commit.tree.id)
                val groups = plan.images.map { it.group }.toSet()
                // an image of a partition wins over a folder of it; a super image holds the partitions of every folder
                val folders = plan.folders.filter { it.group !in groups && "super" !in groups }
                if (plan.images.isEmpty() && folders.isEmpty())
                    throw GitImportException(if (plan.lfs) GitImportException.Kind.LFS else GitImportException.Kind.NO_PARTITIONS)
                val haveSystem = "system" in groups || "super" in groups || folders.any { it.group == "system" }
                if (!haveSystem) throw GitImportException(if (plan.lfs) GitImportException.Kind.LFS else GitImportException.Kind.NO_SYSTEM)

                var total = plan.images.sumOf { it.size }
                for (f in folders) { walk(repo, f.treeId, "", null) { _, id, _ -> total += size(reader, id) } }
                if (cancelled()) throw CancellationException("cancelled")
                val need = total + (64L shl 20)
                val free = outDir.usableSpace
                if (free in 1 until need) throw GitImportException(GitImportException.Kind.NO_SPACE, "${(need + (1L shl 20) - 1) shr 20}/${free shr 20}")

                val progress = Progress(total, cancelled, onStep)
                for (img in plan.images) {
                    progress.name = img.name
                    FileOutputStream(File(outDir, img.name)).use { out ->
                        reader.open(img.id, Constants.OBJ_BLOB).copyTo(Pipe(out, progress::add))
                    }
                }
                for (f in folders) {
                    val name = GitPartitions.tarName(f.group)
                    progress.name = name
                    writeTar(repo, reader, File(outDir, name), f, modMs, progress)
                }
                progress.finish()
            }
        }
        return outDir.listFiles().orEmpty().filter { it.isFile }.sortedBy { it.name }
    }

    private class Plan(val images: List<ImagePick>, val folders: List<FolderPick>, val lfs: Boolean)

    /**
     * Looks through the top of the tree: image files up to three folders deep (dumps keep them at the top, other repositories
     * in `images/` or `firmware/`), and the top-level folders that are partitions. Partition folders are not entered here.
     */
    private fun scan(repo: Repository, reader: ObjectReader, root: ObjectId): Plan {
        val found = ArrayList<ImagePick>()
        val folders = LinkedHashMap<String, FolderPick>()
        var lfs = false
        TreeWalk(repo).use { tw ->
            tw.addTree(root)
            tw.isRecursive = false
            while (tw.next()) {
                val name = tw.nameString
                if (tw.isSubtree) {
                    val group = if (tw.depth == 0) GitPartitions.folderGroup(name) else null
                    if (group != null) { folders.putIfAbsent(group, FolderPick(group, tw.getObjectId(0))); continue }
                    if (tw.depth < 3 && !name.startsWith(".")) tw.enterSubtree()
                    continue
                }
                val mode = tw.getRawMode(0)
                if (!FileMode.REGULAR_FILE.equals(mode) && !FileMode.EXECUTABLE_FILE.equals(mode)) continue
                val group = GitPartitions.imageGroup(name) ?: continue
                val id = tw.getObjectId(0)
                val size = size(reader, id)
                if (size <= 0) continue
                if (isLfsPointer(reader, id, size)) { lfs = true; continue }
                found += ImagePick(name, group, id, tw.depth, size)
            }
        }
        // one image per partition (the importer would have to ask which): the shallowest, then the plainest name (boot.img before boot_a.img)
        val images = found.groupBy { it.group }.values
            .map { list -> list.minWithOrNull(compareBy<ImagePick>({ it.depth }, { it.name.length }, { it.name }))!! }
            .sortedBy { it.name }
        return Plan(images, folders.values.toList(), lfs)
    }

    private fun size(reader: ObjectReader, id: ObjectId): Long = reader.getObjectSize(id, Constants.OBJ_BLOB)

    /** A file the repository keeps in Git LFS is a few lines of text: "version https://git-lfs.github.com/spec/v1", an id and the size. */
    private fun isLfsPointer(reader: ObjectReader, id: ObjectId, size: Long): Boolean {
        if (size > 1024) return false
        val text = String(reader.open(id, Constants.OBJ_BLOB).bytes, Charsets.ISO_8859_1)
        return text.startsWith("version https://git-lfs.github.com/spec/")
    }

    /** Calls [visit] for every file below [treeId] (path prefixed with [prefix]), skipping the top-level folder called [skipTop]. Submodules are not files. */
    private fun walk(repo: Repository, treeId: ObjectId, prefix: String, skipTop: String?, visit: (path: String, id: ObjectId, mode: Int) -> Unit) {
        TreeWalk(repo).use { tw ->
            tw.addTree(treeId)
            tw.isRecursive = false
            while (tw.next()) {
                if (tw.isSubtree) {
                    if (skipTop == null || tw.depth != 0 || tw.nameString != skipTop) tw.enterSubtree()
                    continue
                }
                val mode = tw.getRawMode(0)
                if (FileMode.GITLINK.equals(mode)) continue
                visit(prefix + tw.pathString, tw.getObjectId(0), mode)
            }
        }
    }

    private fun childTree(repo: Repository, treeId: ObjectId, name: String): ObjectId? {
        TreeWalk(repo).use { tw ->
            tw.addTree(treeId)
            tw.isRecursive = false
            while (tw.next()) if (tw.isSubtree && tw.nameString == name) return tw.getObjectId(0)
        }
        return null
    }

    /**
     * The files of one partition folder as a tar. The tar's paths are the partition's own (the folder's name is not in them), except for
     * system, which the importer reads under `system/`:
     *  - a classic /system folder (build.prop, app/, framework/ ...) gets the prefix `system/`, the layout of a system folder dump;
     *  - a system-as-root dump (the folder holds `system/`, `init`, `etc/` ... of the whole root) keeps its paths, with the inner
     *    `system/` written first so the importer knows from the first file that it is reading a root file system.
     */
    private fun writeTar(repo: Repository, reader: ObjectReader, file: File, folder: FolderPick, modMs: Long, progress: Progress) {
        TarArchiveOutputStream(BufferedOutputStream(FileOutputStream(file), 1 shl 20)).use { tar ->
            tar.setLongFileMode(TarArchiveOutputStream.LONGFILE_POSIX)
            tar.setBigNumberMode(TarArchiveOutputStream.BIGNUMBER_POSIX)
            tar.setAddPaxHeadersForNonAsciiNames(true)
            val put = { path: String, id: ObjectId, mode: Int -> putEntry(tar, reader, path, id, mode, modMs, progress) }
            if (GitPartitions.isSystem(folder.group)) {
                val inner = childTree(repo, folder.treeId, "system")
                if (inner != null) {
                    walk(repo, inner, "system/", null, put)
                    walk(repo, folder.treeId, "", "system", put)
                } else walk(repo, folder.treeId, "system/", null, put)
            } else walk(repo, folder.treeId, "", null, put)
        }
    }

    private fun putEntry(tar: TarArchiveOutputStream, reader: ObjectReader, path: String, id: ObjectId, mode: Int, modMs: Long, progress: Progress) {
        val loader = reader.open(id, Constants.OBJ_BLOB)
        if (FileMode.SYMLINK.equals(mode)) {
            val entry = TarArchiveEntry(path, TarConstants.LF_SYMLINK)
            entry.setLinkName(String(loader.bytes, Charsets.UTF_8))
            entry.setMode(0x1FF) // 0777
            entry.setModTime(modMs)
            tar.putArchiveEntry(entry)
            tar.closeArchiveEntry()
        } else {
            val entry = TarArchiveEntry(path)
            entry.setSize(loader.size)
            entry.setMode(if (FileMode.EXECUTABLE_FILE.equals(mode)) 0x1ED else 0x1A4) // 0755, 0644
            entry.setModTime(modMs)
            tar.putArchiveEntry(entry)
            loader.copyTo(Pipe(tar, progress::add))
            tar.closeArchiveEntry()
        }
        progress.add(0)
    }

    /** Bytes written so far, as progress; checks for cancellation on the way, so even one huge image stops quickly. */
    private class Progress(private val total: Long, private val cancelled: () -> Boolean, private val onStep: (Step) -> Unit) {
        var name = ""
        private var done = 0L
        private var last = 0L
        fun add(n: Int) {
            done += n
            if (cancelled()) throw CancellationException("cancelled")
            val now = System.nanoTime()
            if (now - last >= 200_000_000L) { last = now; onStep(Step.Extracting(name, done, total)) }
        }
        fun finish() = onStep(Step.Extracting(name, total, total))
    }

    private class Pipe(private val sink: OutputStream, private val onBytes: (Int) -> Unit) : OutputStream() {
        override fun write(b: Int) { sink.write(b); onBytes(1) }
        override fun write(b: ByteArray, off: Int, len: Int) { sink.write(b, off, len); onBytes(len) }
    }

    // ------------------------------------------------------------------ errors

    /** What a plain HTTPS request for the repository's ref list gets, for the error text: tells a blocked host from a failing git client. */
    private fun probe(url: String): String {
        val t0 = System.nanoTime()
        fun ms() = (System.nanoTime() - t0) / 1_000_000
        return try {
            val c = URL("$url/info/refs?service=git-upload-pack").openConnection() as HttpURLConnection
            try {
                c.connectTimeout = 10_000; c.readTimeout = 10_000
                c.setRequestProperty("User-Agent", GIT_AGENT)
                "HTTP ${c.responseCode} ${c.contentType} in ${ms()} ms"
            } finally { c.disconnect() }
        } catch (e: Exception) { "${e.javaClass.simpleName}: ${e.message} after ${ms()} ms" }
    }

    /** [explain] plus, for an error nothing else names, where it happened ([phase]) and the cause underneath. */
    private fun describe(t: Throwable, phase: String): Throwable {
        val e = explain(t)
        if (e !is GitImportException || e.kind != GitImportException.Kind.OTHER) return e
        val head = t.message ?: t.javaClass.simpleName
        val root = generateSequence(t) { it.cause }.last()
        val tail = if (root !== t && root.message != null && root.message != t.message) " (${root.javaClass.simpleName}: ${root.message})" else ""
        return GitImportException(GitImportException.Kind.OTHER, "$phase: $head$tail", t)
    }


    /** JGit's and the file system's failures as [GitImportException]s the screen can word; anything else is passed on with its own text. */
    private fun explain(t: Throwable): Throwable {
        if (t is GitImportException || t is CancellationException) return t
        val text = generateSequence(t) { it.cause }.mapNotNull { it.message }.joinToString(" | ").lowercase()
        val kind = when {
            "authentication is required" in text || "not authorized" in text || "401" in text || "403" in text || "forbidden" in text -> GitImportException.Kind.AUTH
            "not found" in text || "404" in text -> GitImportException.Kind.NOT_FOUND
            "no space left" in text -> GitImportException.Kind.NO_SPACE
            else -> return GitImportException(GitImportException.Kind.OTHER, t.message ?: t.javaClass.simpleName, t)
        }
        return GitImportException(kind, null, t)
    }
}
