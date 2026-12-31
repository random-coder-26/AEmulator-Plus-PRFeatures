/* Added for AEmulator Plus, 2026-12-24: flashable add-on packages (GApps). GPL-3.0; see LICENSE. */
package app.aemu.core

import java.io.File
import java.io.IOException
import java.io.InputStream
import java.nio.file.Files
import java.util.zip.ZipFile
import java.util.zip.ZipInputStream

/**
 * What a flashable zip is, and the installation of the add-on kinds. No recovery runs in a VM, so a package's own
 * update-binary is never executed: only layouts that say where each file goes are installed. Plain java, no Android.
 */
object AddonZip {
    enum class Kind {
        /** has OTA metadata, or patches files: [DeltaOta] */
        OTA,
        /** a whole system: goes through the importer */
        ROM,
        NIKGAPPS,
        OPENGAPPS,
        /** system/, product/, system_ext/ folders to copy over (MindTheGapps and the like) */
        TREE,
        /** a Magisk module, or a zip that only works by running its own script */
        UNSUPPORTED,
    }

    class Failure(message: String) : IOException(message)

    private val ROM_MARK = Regex(
        "(payload\\.bin|(system|super)(_a)?\\.(new\\.dat(\\.br|\\.xz)?|transfer\\.list|img(\\.br|\\.lz4)?)|" +
            "(system/){1,2}(build\\.prop|framework/framework(-res)?\\.(jar|apk)))")
    private val TREE_TOPS = listOf("system/", "product/", "system_ext/")

    /** True for a package with a system of its own that is not an incremental update. */
    fun isWholeRom(zip: ZipFile): Boolean =
        text(zip, "META-INF/com/android/metadata")?.lineSequence()?.none { it.startsWith("pre-build=") } != false &&
            zip.entries().asSequence().any { ROM_MARK.matches(it.name) }

    fun kind(zip: ZipFile): Kind {
        val names = zip.entries().asSequence().filter { !it.isDirectory }.map { it.name }.toList()
        fun has(n: String) = zip.getEntry(n) != null
        if (has("META-INF/com/android/metadata")) return Kind.OTA
        if (has("common/install.sh") && names.any { it.startsWith("AppSet/") && it.endsWith(".zip") }) return Kind.NIKGAPPS
        if (OpenGapps.matches(zip)) return Kind.OPENGAPPS
        if (names.any { ROM_MARK.matches(it) }) return Kind.ROM
        val script = listOf("META-INF/com/google/android/updater-script", "META-INF/com/google/android/update-script")
            .mapNotNull { zip.getEntry(it) }.firstOrNull()
            ?.let { e -> zip.getInputStream(e).use { it.readBytes() }.toString(Charsets.UTF_8) }.orEmpty()
        if (script.contains("apply_patch") || script.contains("applypatch")) return Kind.OTA
        if (has("module.prop")) return Kind.UNSUPPORTED
        if (names.any { n -> TREE_TOPS.any { n.startsWith(it) } && (n.endsWith(".apk") || n.contains("/etc/")) }) return Kind.TREE
        if (has("META-INF/com/google/android/update-binary") && names.none { it.endsWith(".img") }) return Kind.UNSUPPORTED
        return Kind.ROM
    }

    /** One file to write: [path] is relative to [partition]. */
    class Item(val partition: String, val path: String, val entry: String, val inner: String?)

    /** A tar inside the package; the files under [folders] go to /system, without the folder. */
    class Archive(val entry: String, val folders: List<String>)

    /** What the choice of files in a package depends on. */
    class Device(val density: Int? = null, val tablet: Boolean = false, val pixel: Boolean = false)

    class Plan(
        val items: List<Item>,
        /** app folder names of the stock system which the package replaces */
        val remove: Set<String>,
        /** Android release ("17") and ABI the package is for; null when it does not say */
        val android: String?,
        val abi: String?,
        val packages: List<String>,
        val archives: List<Archive> = emptyList(),
        /** files and folders to take out of the system, relative to /system ("app/X", "product/app/X") */
        val removePaths: Set<String> = emptySet(),
        /** API level the package is for */
        val sdk: Int? = null,
        /** space the install needs */
        val bytes: Long = 0,
    )

    private fun safe(path: String): String {
        val parts = path.split('/').filter { it.isNotEmpty() }
        if (parts.isEmpty() || parts.any { it == ".." || it == "." } || path.contains('\u0000'))
            throw Failure("unsafe path in the package: $path")
        return parts.joinToString("/")
    }

    private fun text(zip: ZipFile, name: String): String? =
        zip.getEntry(name)?.let { e -> zip.getInputStream(e).use { it.readBytes() }.toString(Charsets.UTF_8) }

    fun plan(zip: ZipFile, kind: Kind, device: Device = Device()): Plan = when (kind) {
        Kind.OPENGAPPS -> OpenGapps.plan(zip, device)
        Kind.NIKGAPPS -> nikGapps(zip)
        Kind.TREE -> tree(zip)
        else -> throw Failure("this package is not an add-on")
    }

    private fun tree(zip: ZipFile): Plan {
        val items = zip.entries().asSequence()
            .filter { e -> !e.isDirectory && TREE_TOPS.any { e.name.startsWith(it) } }
            .filterNot { it.name.startsWith("system/addon.d/") }
            .map { e ->
                var p = safe(e.name)
                var partition = p.substringBefore('/')
                p = p.substringAfter('/')
                if (partition == "system" && (p.startsWith("product/") || p.startsWith("system_ext/"))) {
                    partition = p.substringBefore('/'); p = p.substringAfter('/')
                }
                Item(partition, p, e.name, null)
            }.toList()
        if (items.isEmpty()) throw Failure("the package has no files to install")
        return Plan(items, emptySet(), null, null, emptyList(), bytes = items.sumOf { zip.getEntry(it.entry).size } )
    }

    private fun nikGapps(zip: ZipFile): Plan {
        val install = text(zip, "common/install.sh") ?: throw Failure("common/install.sh is missing")
        // lines such as "GmsCore,189570,product"
        val partitions = Regex("(?m)^(\\w+),\\d+,(system|product|system_ext)\\s*$").findAll(install)
            .associate { it.groupValues[1] to it.groupValues[2] }
        val items = ArrayList<Item>()
        val remove = LinkedHashSet<String>()
        val packages = ArrayList<String>()
        for (e in zip.entries().asSequence().filter { it.name.startsWith("AppSet/") && it.name.endsWith(".zip") }) {
            val pkg = e.name.substringAfterLast('/').removeSuffix(".zip")
            val partition = partitions[pkg] ?: "product"
            packages += pkg
            ZipInputStream(zip.getInputStream(e).buffered()).use { z ->
                while (true) {
                    val f = z.nextEntry ?: break
                    if (f.isDirectory) continue
                    if (f.name.startsWith("___")) items += Item(partition, safe(f.name.replace("___", "/")), e.name, f.name)
                    else if (f.name == "installer.sh") {
                        val s = z.readBytes().toString(Charsets.UTF_8)
                        Regex("remove_aosp_apps_from_rom=\"([^\"]*)\"").find(s)?.groupValues?.get(1)
                            ?.split(Regex("\\s+"))?.filter { it.matches(Regex("[A-Za-z0-9_.-]+")) && it.any(Char::isLetter) }
                            ?.let { remove.addAll(it) }
                    }
                }
            }
        }
        if (items.isEmpty()) throw Failure("the package has no files to install")
        val manifest = text(zip, "nikgapps/build-manifest.json").orEmpty()
        fun value(k: String) = Regex("\"$k\"\\s*:\\s*\"([^\"]+)\"").find(manifest)?.groupValues?.get(1)
        val bytes = items.map { it.entry }.distinct().sumOf { zip.getEntry(it).size } * 2
        return Plan(items, remove, value("androidVersion"), value("architecture"), packages, bytes = bytes)
    }

    // ------------------------------------------------------------------ installing

    private fun isLink(f: File) = Files.isSymbolicLink(f.toPath())
    private fun there(f: File) = f.exists() || isLink(f)

    /** [path] of the guest as a host file under [root]; links (absolute ones are guest paths) are followed inside the tree. */
    fun resolve(root: File, path: String): File {
        var parts = ArrayDeque(path.split('/').filter { it.isNotEmpty() })
        var at = root
        var hops = 0
        while (parts.isNotEmpty()) {
            val n = parts.removeFirst()
            if (n == ".") continue
            if (n == "..") { if (at != root) at = at.parentFile!!; continue }
            val next = File(at, n)
            if (!isLink(next)) { at = next; continue }
            if (++hops > 40) throw Failure("too many links: $path")
            val to = FsLinks.read(next.toPath()).toString()
            if (to.startsWith("/")) at = root
            parts = ArrayDeque(to.split('/').filter { it.isNotEmpty() } + parts)
        }
        return at
    }

    /** The folder of the VM tree a partition's files live in. */
    fun partitionDir(root: File, partition: String): File {
        var system = resolve(root, "system")
        if (!File(system, "build.prop").isFile && File(system, "system/build.prop").isFile) system = File(system, "system")
        if (partition == "system") return system
        val inSystem = resolve(root, system.relativeTo(root).path + "/" + partition)
        return listOf(resolve(root, partition), inSystem).firstOrNull { !it.list().isNullOrEmpty() } ?: inSystem
    }

    private fun move(from: File, to: File) {
        to.parentFile!!.mkdirs()
        if (!from.renameTo(to)) throw Failure("cannot move ${from.name}")
    }

    private fun setMode(f: File) {
        f.setReadable(true, false)
        f.setWritable(true, true)
    }

    private fun mkdirs(dir: File) {
        if (dir.isDirectory) return
        mkdirs(dir.parentFile!!)
        if (!dir.mkdir() && !dir.isDirectory) throw Failure("cannot create ${dir.name}")
        setMode(dir); dir.setExecutable(true, false)
    }

    /**
     * Writes [plan] into the VM tree [root]. Everything is unpacked into [work] (same file system) first; the files and
     * app folders it replaces are moved there and put back if anything fails. Returns the number of files written.
     */
    fun apply(zip: ZipFile, plan: Plan, root: File, work: File, progress: (String) -> Unit = {}): Int {
        work.deleteRecursivelyNoFollow()
        val staged = File(work, "new")
        val old = File(work, "old")
        if (!staged.mkdirs() || !old.mkdirs()) throw Failure("cannot create a working folder")
        val undo = ArrayList<() -> Unit>()
        var keep = false
        try {
            // ---- unpack
            val files = ArrayList<Pair<Item, File>>()
            var n = 0
            fun unpack(item: Item, input: InputStream) {
                val f = File(staged, "${n++}")
                f.outputStream().use { input.copyTo(it, 1 shl 16) }
                setMode(f)
                files += item to f
            }
            for ((outer, items) in plan.items.groupBy { it.entry }) {
                progress(outer.substringAfterLast('/'))
                val e = zip.getEntry(outer) ?: throw Failure("missing $outer")
                if (items.first().inner == null) items.forEach { item -> zip.getInputStream(e).use { unpack(item, it) } }
                else {
                    val wanted = items.associateBy { it.inner }
                    ZipInputStream(zip.getInputStream(e).buffered()).use { z ->
                        while (true) { val f = z.nextEntry ?: break; wanted[f.name]?.let { unpack(it, z) } }
                    }
                }
            }
            if (files.size != plan.items.size) throw Failure("the package is incomplete")
            for (a in plan.archives) {
                progress(a.entry.substringAfterLast('/'))
                val e = zip.getEntry(a.entry) ?: throw Failure("missing ${a.entry}")
                zip.getInputStream(e).use { raw ->
                    OpenGapps.untar(raw, a.entry.endsWith(".xz")) { name, body ->
                        val folder = a.folders.firstOrNull { name.startsWith(it) }
                        if (folder != null) unpack(Item("system", safe(name.removePrefix(folder)), a.entry, name), body)
                    }
                }
            }

            var moved = 0
            fun aside(f: File) {
                val to = File(old, "${moved++}")
                move(f, to)
                undo.add { f.deleteRecursivelyNoFollow(); to.renameTo(f) }
            }
            // ---- the apps being replaced: the stock ones the package names, and earlier copies of its own
            val ours = files.map { it.first.path.split('/') }
                .filter { it.size > 2 && (it[0] == "app" || it[0] == "priv-app") }.map { it[1] }.toSet()
            for (p in listOf("system", "product", "system_ext")) for (sub in listOf("app", "priv-app"))
                for (name in plan.remove + ours) {
                    val f = File(partitionDir(root, p), "$sub/$name")
                    if (there(f)) aside(f)
                }
            for (path in plan.removePaths) {
                val clean = safe(path)
                val first = clean.substringBefore('/')
                val partition = if (first == "product" || first == "system_ext") first else "system"
                val inside = if (partition == "system") clean else clean.substringAfter('/', "")
                // never a whole top folder such as app/ or etc/
                if ('/' !in inside) continue
                val base = partitionDir(root, partition).relativeTo(root).path
                val parent = resolve(root, "$base/${inside.substringBeforeLast('/')}")
                val f = File(parent, inside.substringAfterLast('/'))
                if (there(f)) aside(f)
            }
            // ---- the new files
            for ((item, f) in files) {
                val base = partitionDir(root, item.partition)
                val rel = base.relativeTo(root).path + "/" + item.path
                val parent = resolve(root, rel.substringBeforeLast('/'))
                mkdirs(parent)
                val dest = File(parent, rel.substringAfterLast('/'))
                if (dest.isDirectory && !isLink(dest)) throw Failure("${item.path} is a folder in this system")
                if (there(dest)) aside(dest)
                move(f, dest)
                undo.add { dest.delete() }
            }
            return files.size
        } catch (t: Throwable) {
            for (u in undo.asReversed()) runCatching { u() }.onFailure { keep = true }
            throw t
        } finally {
            // a failed rollback keeps the originals for hand recovery
            if (!keep) work.deleteRecursivelyNoFollow()
        }
    }

    private fun File.deleteRecursivelyNoFollow() {
        if (!isLink(this)) listFiles()?.forEach { it.deleteRecursivelyNoFollow() }
        delete()
    }
}
