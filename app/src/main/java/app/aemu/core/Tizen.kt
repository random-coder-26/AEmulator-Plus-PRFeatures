// Added for AEmulator Plus, 2026-12-26. GPL-3.0.
package app.aemu.core

import android.content.Context
import android.system.Os
import app.aemu.importer.tools.FirmwareToolset
import java.io.File

/**
 * Tizen 2.4 phones (Samsung Z1, SM-Z130H): a glibc 2.20 soft-float ARM userland with X.Org 1.16, Enlightenment and EFL.
 * The firmware's own programs run; what is replaced is what needs the SoC: the X video driver (sec_drv needs its DRM device),
 * the input driver, libEGL / libGLES (Mali) and the compositor module of Enlightenment. See native/tizen and docs/tizen.md.
 */
object Tizen {
    const val SKIN = "Tizen"
    const val DEFAULT_WIDTH = 480
    const val DEFAULT_HEIGHT = 800
    const val DEFAULT_DENSITY = 240
    const val SERVICE = "tizen_session"
    private const val ASSETS = "engines/tizen"
    private const val ASSETS5 = "engines/tizen5"
    private const val ASSETS2 = "engines/tizen2"

    /** The factory contents of /opt, which a Tizen 2.2 watch (Galaxy Gear) restores on a factory reset. */
    const val RESTORE_ZIP = "usr/system/RestoreDir/opt.zip"

    /** Tizen 2.2 watches: X server 1.13, and no system-data image in the firmware. */
    fun isWatch2(root: File): Boolean = isTizen(root) && File(root, "usr/bin/Xorg").exists() &&
        File(root, RESTORE_ZIP).isFile && release(root)?.let { it == "2.2" || it.startsWith("2.2.") } != false

    /**
     * What the watch's factory reset does: /opt out of the zip the root file system carries. Once per machine, so the settings and
     * data the guest writes later are kept. Nothing is written through a symbolic link, the firmware's or the zip's.
     */
    fun restoreOpt(root: File, log: (String) -> Unit) {
        val marker = File(root, "opt/.aemu-restored")
        if (marker.exists()) return
        val base = root.canonicalFile.toPath()
        fun safe(name: String): java.nio.file.Path? {
            val path = base.resolve(name).normalize()
            if (path == base || !path.startsWith(base.resolve("opt"))) return null
            var parent = path.parent
            while (parent != null && parent != base) {
                if (java.nio.file.Files.isSymbolicLink(parent)) return null
                parent = parent.parent
            }
            return path
        }
        var count = 0
        org.apache.commons.compress.archivers.zip.ZipFile.builder().setFile(File(root, RESTORE_ZIP)).get().use { zip ->
            for (e in zip.entries) {
                val path = safe(e.name) ?: continue
                val file = path.toFile()
                if (e.isDirectory) { file.mkdirs(); continue }
                file.parentFile?.mkdirs()
                java.nio.file.Files.deleteIfExists(path)
                if (e.isUnixSymlink) Os.symlink(zip.getUnixSymlink(e), file.absolutePath)
                else {
                    zip.getInputStream(e).use { src -> file.outputStream().use { src.copyTo(it) } }
                    if (e.unixMode and 73 != 0) file.setExecutable(true, false)   // 73 = 0111
                }
                count++
            }
        }
        marker.writeText("")
        log("$count files of /opt restored from the firmware's factory zip")
    }

    /** The partitions of an Odin AP package by image name, and where the phone mounts them. */
    val IMAGES = linkedMapOf("rootfs.img" to "", "system-data.img" to "opt", "user.img" to "opt/usr", "csc.img" to "opt/system/csc")

    fun isTizen(root: File): Boolean = File(root, "etc/tizen-release").isFile && File(root, "usr/bin/enlightenment").exists()

    /**
     * Tizen 3 and later have no X server: Enlightenment is a Wayland compositor over TDM (display) and TBM (buffers), which need the
     * SoC. A phone of 2.4 has /usr/bin/Xorg, a watch of 5.5 does not. See native/tizen5 and docs/tizen5.md.
     */
    fun isWayland(root: File): Boolean = isTizen(root) && !File(root, "usr/bin/Xorg").exists()

    /** The panel the firmware describes (etc/config/model-config.xml): a watch is 360x360 at 282 dpi, not the 480x800 of the Z1. */
    class Panel(val width: Int, val height: Int, val density: Int, val round: Boolean)

    fun panel(root: File): Panel {
        val text = runCatching { File(root, "etc/config/model-config.xml").readText() }.getOrDefault("")
        fun int(key: String): Int? = Regex("""screen\.$key"[^>]*>\s*(\d+)\s*<""").find(text)?.groupValues?.get(1)?.toIntOrNull()?.takeIf { it > 0 }
        val w = int("width"); val h = int("height")
        if (w == null || h == null) return Panel(DEFAULT_WIDTH, DEFAULT_HEIGHT, DEFAULT_DENSITY, false)
        return Panel(w, h, int("dpi") ?: DEFAULT_DENSITY, Regex("""screen\.shape\.circle"[^>]*>\s*true""").containsMatchIn(text))
    }

    /**
     * The Linux key code the firmware's own key layout gives a Tizen key (XF86Home, XF86Back, XF86Menu...). Tizen's layouts are per profile
     * (tizen_key_layout.txt is a link to the one of the image): a watch's Home button is 139, the code Linux calls KEY_MENU, not KEY_HOME.
     */
    fun keyCode(root: File, name: String): Int? {
        val dir = File(root, "usr/share/X11/xkb")
        val linked = runCatching { FsLinks.read(File(dir, "tizen_key_layout.txt").toPath()).fileName.toString() }.getOrNull()
        val files = listOfNotNull(linked, "tizen_key_layout.txt.wearable", "tizen_key_layout.txt.mobile", "tizen_key_layout.txt.common")
        for (f in files) {
            val text = runCatching { File(dir, f).readText() }.getOrNull() ?: continue
            for (line in text.lineSequence()) {
                val parts = line.trim().split(Regex("\\s+"))
                // "XF86Home 139", and "XF86AudioPlay 207 keyboard": the lines for a keyboard are not the device's buttons
                if (parts.size >= 2 && parts[0] == name && "keyboard" !in parts.drop(2)) parts[1].toIntOrNull()?.let { return it }
            }
        }
        return null
    }

    fun release(root: File): String? = runCatching {
        Regex("\\d+\\.\\d+(\\.\\d+)?").find(File(root, "etc/tizen-release").readText())?.value
    }.getOrNull()

    fun skin(root: File): String? = if (!isTizen(root)) null else release(root)?.let { "$SKIN $it" } ?: SKIN

    fun isSkin(skin: String?): Boolean = skin != null && skin.startsWith(SKIN)

    /** sdk 19: the universal 32-bit engine. */
    fun synthBuildProp(): String = "# generated by AEmulator: Tizen has no Android build.prop\n" +
        "ro.build.version.sdk=19\nro.build.version.release=4.4\nro.product.model=Tizen phone\n" +
        "ro.product.brand=Samsung\nro.product.cpu.abi=armeabi-v7a\n"

    fun service(): GuestService = GuestService(SERVICE, listOf("/bin/sh", "/opt/aemu/session.sh"))

    /** Plain variables for the guest (the 32-bit engine passes DHD_ENV_* on without the prefix). */
    fun env(width: Int, height: Int, density: Int): Map<String, String> = mapOf(
        "DHD_ENV_AEMU_FB_WIDTH" to width.toString(),
        "DHD_ENV_AEMU_FB_HEIGHT" to height.toString(),
        "DHD_ENV_AEMU_DPI" to density.toString(),
    )

    private fun asset(ctx: Context, name: String, to: File, dir: String = ASSETS) {
        to.parentFile?.mkdirs()
        to.delete()                       // never write through a link into the firmware
        EngineAssets.open(ctx, "$dir/$name").use { src -> to.outputStream().use { src.copyTo(it) } }
        to.setExecutable(true, false)
    }

    /** Everything the guest needs before its session starts. Safe to run at every boot. */
    fun prepare(ctx: Context, root: File, log: (String) -> Unit) {
        UbuntuTouch.relinkAbsoluteSymlinks(root).let { if (it > 0) log("$it absolute symlinks made relative") }
        if (isWayland(root)) { prepareWayland(ctx, root, log); return }
        // a 2.2 watch has its own session and X drivers (built for X server 1.13); the rest is what 2.4 uses
        val watch = isWatch2(root)
        // Some 2.4 phones also carry opt.zip. Restore their factory data with the 1.16 session.
        if (File(root, RESTORE_ZIP).isFile) restoreOpt(root, log)
        val xDir = if (watch) ASSETS2 else ASSETS
        asset(ctx, "session.sh", File(root, "opt/aemu/session.sh"), xDir)
        // Samsung's compositor module paints nothing here (black screen): an empty module takes its place
        listOf("e17-mod-tizen-comp", "comp-tizen").flatMap { File(root, "usr/lib/enlightenment/modules/$it").listFiles().orEmpty().toList() }
            .map { File(it, "module.so") }.filter { it.isFile }.forEach { asset(ctx, "nocomp_module.so", it) }
        asset(ctx, "xorg.conf", File(root, "etc/X11/xorg.aemu.conf"))
        File(root, "etc/X11/aemu.conf.d").mkdirs()
        asset(ctx, "system-bus.conf", File(root, "etc/aemu-system-bus.conf"))
        asset(ctx, "session-bus.conf", File(root, "etc/aemu-session-bus.conf"))
        asset(ctx, "aemu_drv.so", File(root, "usr/lib/xorg/modules/drivers/aemu_drv.so"), xDir)
        asset(ctx, "aemuinput_drv.so", File(root, "usr/lib/xorg/modules/input/aemuinput_drv.so"), xDir)
        asset(ctx, "libaemu_tizen.so", File(root, "opt/aemu/libaemu_tizen.so"), xDir)
        File(root, "etc/ld.so.preload").writeText("/opt/aemu/libaemu_tizen.so\n")

        val gl = File(root, "opt/aemu/gl")
        asset(ctx, "libaemu_tizengl.so", File(gl, "libaemu_tizengl.so"))
        for (n in listOf("libEGL.so", "libEGL.so.1", "libGLESv2.so", "libGLESv2.so.2", "libGLESv1_CM.so", "libGLESv1_CM.so.1")) {
            val link = File(gl, n)
            link.delete()
            Os.symlink("libaemu_tizengl.so", link.absolutePath)
        }
        unpackLocales(root, log)
    }

    /**
     * The bezel's device for libinput: a node, its sysfs entry and its udev database record (see [UbuntuTouch.prepareTouchInput] for the
     * touch screen's, which this follows). It is a pointer to libinput (REL_X/Y are declared, ID_INPUT_MOUSE is set) that only ever
     * sends REL_WHEEL; the guest preload (native/tizen5, "bezel") serves the node, which is why 13:65 and "event1" are fixed.
     */
    fun prepareBezel(root: File) {
        fun w(path: String, text: String) = File(root, path).apply { parentFile?.mkdirs() }.writeText(text)
        fun ln(path: String, target: String) {
            val f = File(root, path).apply { parentFile?.mkdirs() }
            java.nio.file.Files.deleteIfExists(f.toPath())
            FsLinks.symlink(f.toPath(), java.nio.file.Paths.get(target))
        }
        val name = RotaryProtocol.NODE_NAME
        val key = "70000 0 0 0 0 0 0 0 0"            // BTN_LEFT, BTN_RIGHT, BTN_MIDDLE (0x110..0x112)
        val dev = "sys/devices/virtual/input/input1"
        w("$dev/name", "$name\n"); w("$dev/phys", "\n"); w("$dev/uniq", "\n")
        w("$dev/uevent", "PRODUCT=19/1/2/1\nNAME=\"$name\"\nPHYS=\"\"\nEV=7\nKEY=$key\nREL=143\nPROP=0\n")
        w("$dev/id/bustype", "0019\n"); w("$dev/id/vendor", "0001\n"); w("$dev/id/product", "0002\n"); w("$dev/id/version", "0001\n")
        w("$dev/properties", "0\n")
        w("$dev/capabilities/ev", "7\n")               // EV_SYN, EV_KEY, EV_REL
        w("$dev/capabilities/key", "$key\n")
        w("$dev/capabilities/rel", "143\n")            // REL_X, REL_Y, REL_HWHEEL, REL_WHEEL
        for (c in listOf("abs", "msc", "led", "snd", "ff", "sw")) w("$dev/capabilities/$c", "0\n")
        ln("$dev/subsystem", "../../../../class/input")
        w("$dev/event1/uevent", "MAJOR=13\nMINOR=65\nDEVNAME=input/event1\n")
        w("$dev/event1/dev", "13:65\n")
        ln("$dev/event1/subsystem", "../../../../../class/input")
        ln("sys/class/input/input1", "../../devices/virtual/input/input1")
        ln("sys/class/input/event1", "../../devices/virtual/input/input1/event1")
        ln("sys/dev/char/13:65", "../../devices/virtual/input/input1/event1")
        w("run/udev/data/c13:65", "I:1\nE:ID_INPUT=1\nE:ID_INPUT_MOUSE=1\nE:LIBINPUT_DEVICE_GROUP=19/1/2/1:virtual\nG:seat\nQ:seat\n")
        w("run/udev/data/+input:input1", "I:1\nE:ID_INPUT=1\nE:ID_INPUT_MOUSE=1\nG:seat\nQ:seat\n")
        File(root, "dev/input").mkdirs()
        File(root, "dev/input/event1").createNewFile()
    }

    private fun link(file: File, target: String) {
        file.parentFile?.mkdirs()
        java.nio.file.Files.deleteIfExists(file.toPath())
        Os.symlink(target, file.absolutePath)
    }

    /**
     * Tizen 5.x. The firmware's TBM backend (libtbm-exynos-tgm) wants the SoC's DRM device and its TDM backend (exynos deconfb) the
     * display controller; they are replaced by the engine's shared-memory TBM backend and by libtdm-dummy, which the image already ships
     * (a backend with no hardware, 640x480). The preloaded libaemu_tizen5.so makes it the panel: mode, and every buffer to the framebuffer.
     */
    private fun prepareWayland(ctx: Context, root: File, log: (String) -> Unit) {
        asset(ctx, "session.sh", File(root, "opt/aemu/session.sh"), ASSETS5)
        asset(ctx, "system-bus.conf", File(root, "etc/aemu-system-bus.conf"))
        asset(ctx, "session-bus.conf", File(root, "etc/aemu-session-bus.conf"))
        asset(ctx, "libaemu_tizen.so", File(root, "opt/aemu/libaemu_tizen.so"))
        File(root, "etc/ld.so.preload").writeText("/opt/aemu/libaemu_tizen.so\n")
        asset(ctx, "libaemu_tizen5.so", File(root, "opt/aemu/libaemu_tizen5.so"), ASSETS5)
        asset(ctx, "aemu-activate", File(root, "opt/aemu/aemu-activate"), ASSETS5)
        asset(ctx, "libtbm_aemu.so", File(root, "usr/lib/bufmgr/libtbm_aemu.so"), ASSETS5)
        link(File(root, "usr/lib/bufmgr/libtbm_default.so"), "libtbm_aemu.so")
        // three of Enlightenment's modules link this library by name; the real one is a backend, loaded by path, and is not used
        asset(ctx, "libtdm-exynos-deconfb.so", File(root, "usr/lib/libtdm-exynos-deconfb.so"), ASSETS5)
        if (File(root, "usr/lib/tdm/libtdm-dummy.so").isFile) link(File(root, "usr/lib/tdm/libtdm-default.so"), "libtdm-dummy.so")
        else log("this firmware has no libtdm-dummy.so: the display cannot be set up")
        File(root, "opt/aemu").listFiles()?.forEach { it.setExecutable(true, false) }
        unpackLocales(root, log)
    }

    /** Tizen mounts its translations from a SquashFS image (usr-share-locale.mount); here they are unpacked in its place. */
    private fun unpackLocales(root: File, log: (String) -> Unit) {
        val image = File(root, "usr/share/usr_share_locale.squash")
        val dir = File(root, "usr/share/locale")
        val done = File(dir, ".aemu-unpacked")
        if (!image.isFile || done.exists()) return
        dir.mkdirs()
        fun inside(path: String): File? = File(dir, path).takeIf { it.canonicalPath.startsWith(dir.canonicalPath + File.separator) }
        runCatching {
            FirmwareToolset.walkSquashFs(image, { log(it) }, object : FirmwareToolset.SquashVisitor {
                override fun dir(path: String, mode: Int) { inside(path)?.mkdirs() }
                override fun link(path: String, target: String) {
                    val f = inside(path) ?: return
                    f.parentFile?.mkdirs()
                    if (!target.startsWith("/")) runCatching { Os.symlink(target, f.absolutePath) }
                }
                override fun file(path: String, mode: Int, size: Long): java.io.OutputStream? =
                    inside(path)?.also { it.parentFile?.mkdirs() }?.outputStream()
                override fun fileEnd(path: String) {}
            })
            done.writeText("")
            log("translations unpacked from ${image.name}")
        }.onFailure { log("translations could not be unpacked (${it.message}); the guest shows text ids") }
    }
}
