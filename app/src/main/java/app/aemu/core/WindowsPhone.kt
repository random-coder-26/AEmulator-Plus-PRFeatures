/* Windows Phone 8.0 (RM820): an NT user-mode machine listed in the library like any other. GPL-3.0; see LICENSE. */
package app.aemu.core

import android.content.Context
import java.io.File

/**
 * A Windows Phone machine is NOT an Android guest. It never goes through the Android analyser, the universal engine
 * or doBoot(): GuestVm.boot() hands it to [app.aemu.wp8.Wp8Machine] (libwp8nt.so) before anything
 * Android-specific runs. Everything that decides "is this Android?" must test [isSkin] / [isMachine] first.
 */
object WindowsPhone {
    const val SKIN = "Windows Phone 8.0"
    const val WIDTH = 768
    const val HEIGHT = 1280
    const val ENGINE_LIB = "libwp8nt.so"

    fun isSkin(skin: String?) = skin == SKIN
    fun isMachine(img: GuestImage) = isSkin(img.skin)

    /** The phone's own folder inside the machine: read-only disk and writable NT state. */
    fun dir(paths: VmPaths) = File(paths.dir, "wp8")
    fun disk(paths: VmPaths) = File(dir(paths), "phone.raw")

    /** The panel is fixed by the NT display driver, whatever was stored. */
    fun settings(s: VmSettings) = s.copy(width = WIDTH, height = HEIGHT, density = 320, gpu = false,
        hostResolution = false, skinResolution = false, showNavBar = false)

    fun image(id: String, name: String) = GuestImage(
        id = id, name = "Windows Phone 8.0", release = "8.0", api = 19, brand = "Nokia", model = "RM-820", skin = SKIN,
        engine = Engine.KK, bootclasspath = "", exports = emptyMap(), dirs = emptyList(), services = emptyList(),
        sdcardPath = "", settings = settings(VmSettings()), createdAt = System.currentTimeMillis(), sourceName = name,
        // the Android analyser must never re-read this machine (its tree is empty, it would invent an Android 2.3 profile)
        profileVersion = app.aemu.importer.Analyzer.VERSION,
    )

    /**
     * A machine made by an earlier build: the Android analyser re-profiled it as "Android 2.3 (API 10), AOSP" and wrote a stub
     * system/build.prop into its empty tree. The phone disk is the proof of what it really is; the profile is put right (name, dates,
     * boot count kept) and the stub is removed.
     */
    fun heal(ctx: Context, img: GuestImage): GuestImage {
        if (isSkin(img.skin)) return img
        val paths = VmPaths(ctx, img.id)
        if (!disk(paths).isFile) return img
        val fixed = image(img.id, img.sourceName).copy(
            name = img.name, createdAt = img.createdAt, sizeBytes = img.sizeBytes,
            lastBootMs = img.lastBootMs, bootCount = img.bootCount, settings = settings(img.settings),
        )
        runCatching {
            File(paths.root, "system/build.prop").delete()
            File(paths.root, "system").takeIf { it.isDirectory && it.list().isNullOrEmpty() }?.delete()
            File(paths.dir, "props.base").delete()
            ImageStore.save(ctx, fixed)
        }
        return fixed
    }
}
