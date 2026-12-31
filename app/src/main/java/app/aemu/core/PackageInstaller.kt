/* Added for AEmulator Plus, 2026-12-24: "Install update package/ZIP". GPL-3.0; see LICENSE. */
package app.aemu.core

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import java.io.File
import java.util.zip.ZipFile

/** Takes whatever the person picked and routes it: OTA, whole ROM, or add-on (GApps). */
object PackageInstaller {
    sealed interface Pending : AutoCloseable {
        class Update(val prepared: DeltaOta.Prepared) : Pending {
            override fun close() = prepared.close()
        }
        /** A whole system that replaces this one. */
        class Rom(val prepared: DeltaOta.Prepared, val name: String) : Pending {
            override fun close() = prepared.close()
        }
        class Addon(val file: File, val kind: AddonZip.Kind, val plan: AddonZip.Plan, val name: String) : Pending {
            override fun close() { file.delete() }
        }
    }

    private const val DIR = "package"

    fun prepare(ctx: Context, id: String, uri: Uri): Pending {
        val name = displayName(ctx, uri)
        val dir = File(ctx.cacheDir, DIR)
        dir.deleteRecursively()
        dir.mkdirs()
        // the importer tells some formats apart by the file name, so it is kept
        val file = File(dir, name)
        try {
            (ctx.contentResolver.openInputStream(uri) ?: throw AddonZip.Failure("cannot open the file"))
                .use { i -> file.outputStream().use { o -> i.copyTo(o, 1 shl 16) } }
            val zip = runCatching { ZipFile(file) }.getOrNull()
            // not a zip (tar.md5, payload.bin, an image): only the importer can read it
            val kind = zip?.use { AddonZip.kind(it) } ?: AddonZip.Kind.ROM
            return when (kind) {
                AddonZip.Kind.OTA -> try {
                    Pending.Update(DeltaOta.prepare(ctx, id, Uri.fromFile(file))).also { file.delete() }
                } catch (e: OtaException) {
                    // a whole ROM that fails the OTA checks (another device, older build) can still be flashed over
                    if (!ZipFile(file).use { AddonZip.isWholeRom(it) }) throw e
                    Pending.Rom(DeltaOta.prepareReplace(ctx, id, file), name)
                }
                AddonZip.Kind.ROM -> Pending.Rom(DeltaOta.prepareReplace(ctx, id, file), name)
                AddonZip.Kind.UNSUPPORTED -> throw AddonZip.Failure(
                    "This package needs a recovery to run its script (or is a Magisk module). Use an Open GApps, NikGapps or MindTheGapps zip.")
                else -> {
                    val device = device(ctx, id)
                    val plan = ZipFile(file).use { AddonZip.plan(it, kind, device) }
                    check(ctx, id, plan)
                    Pending.Addon(file, kind, plan, name)
                }
            }
        } catch (t: Throwable) {
            file.delete()
            throw t
        }
    }

    private fun displayName(ctx: Context, uri: Uri): String {
        val shown = if (uri.scheme == "content") runCatching {
            ctx.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
        }.getOrNull() else uri.lastPathSegment
        return shown?.substringAfterLast('/')?.takeIf { it.isNotBlank() && it != "." && it != ".." } ?: "package.zip"
    }

    private fun props(root: File): Map<String, String> {
        val out = LinkedHashMap<String, String>()
        for (p in listOf("system", "vendor")) {
            val f = File(AddonZip.resolve(root, p), "build.prop").takeIf { it.isFile }
                ?: File(AddonZip.partitionDir(root, p), "build.prop")
            if (f.isFile) PropArea.parseProps(f.readText()).forEach { (k, v) -> out.putIfAbsent(k, v) }
        }
        return out
    }

    private fun device(ctx: Context, id: String): AddonZip.Device {
        val props = props(VmPaths(ctx, id).root)
        return AddonZip.Device(
            density = ImageStore.get(ctx, id)?.settings?.density,
            tablet = "tablet" in props["ro.build.characteristics"].orEmpty(),
            pixel = (props["ro.product.device"] ?: props["ro.product.system.device"]) in
                setOf("marlin", "sailfish", "walleye", "taimen", "crosshatch", "blueline", "bonito", "sargo", "coral", "flame",
                    "sunfish", "bramble", "redfin", "barbet"),
        )
    }

    /** Google apps built for another Android version or CPU bootloop the system, so they are refused. */
    private fun check(ctx: Context, id: String, plan: AddonZip.Plan) {
        val props = props(VmPaths(ctx, id).root)
        val sdk = (props["ro.build.version.sdk"] ?: props["ro.system.build.version.sdk"])?.toIntOrNull()
        if (plan.sdk != null && sdk != null && sdk != plan.sdk)
            throw AddonZip.Failure("This package is for Android ${plan.android} (API ${plan.sdk}), the VM is API $sdk.")
        // as installer.sh: Open GApps does not go on top of another GApps package (one that left etc/g.prop without a version)
        val system = AddonZip.partitionDir(VmPaths(ctx, id).root, "system")
        val gprop = File(system, "etc/g.prop")
        if (plan.archives.isNotEmpty() && File(system, "priv-app/GoogleServicesFramework").exists() && gprop.isFile &&
            "ro.addon.open_version" !in gprop.readText() && "ro.addon.open_version" !in props)
            throw AddonZip.Failure("Another GApps package is installed. Flash the ROM again first.")
        val release = props["ro.build.version.release"] ?: props["ro.system.build.version.release"]
        if (plan.android != null && release != null && release.substringBefore('.') != plan.android.substringBefore('.'))
            throw AddonZip.Failure("This package is for Android ${plan.android}, the VM runs Android $release.")
        val abis = listOf("ro.product.cpu.abilist", "ro.system.product.cpu.abilist", "ro.vendor.product.cpu.abilist", "ro.product.cpu.abi")
            .mapNotNull { props[it] }.flatMap { it.split(',') }.filter { it.isNotBlank() }
        if (plan.abi != null && abis.isNotEmpty() && plan.abi !in abis)
            throw AddonZip.Failure("This package is for ${plan.abi}, the VM supports ${abis.distinct().joinToString()}.")
    }

    /** Installs an add-on into a stopped VM. Returns the number of files written. */
    fun install(ctx: Context, id: String, addon: Pending.Addon, progress: (String) -> Unit): Int {
        VmStorageLease(ctx.filesDir).use { lease ->
            lease.acquire()
            GuestStorageWriters.requireIdle(ctx)
            val paths = VmPaths(ctx, id)
            check(ctx, id, addon.plan)
            val system = AddonZip.resolve(paths.root, "system")
            if (!system.isDirectory || java.nio.file.Files.isSymbolicLink(File(paths.root, "system").toPath()))
                throw AddonZip.Failure("This VM has no /system of its own.")
            val need = addon.plan.bytes + (64L shl 20)
            if (paths.dir.usableSpace < need) throw AddonZip.Failure("Not enough free space: ${need shr 20} MB are needed.")
            val count = ZipFile(addon.file).use { AddonZip.apply(it, addon.plan, paths.root, File(paths.dir, "addon-staging"), progress) }
            // PackageManager must scan the new apps instead of using what it cached
            File(paths.root, "data/system/package_cache").deleteRecursively()
            ImageStore.get(ctx, id)?.let { ImageStore.save(ctx, it.copy(sizeBytes = ImageStore.du(paths.dir))) }
            return count
        }
    }
}
