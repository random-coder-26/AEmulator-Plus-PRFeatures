/* Added for AEmulator Plus, 2026-12-13: Firefox OS (B2G on Gonk) firmware. GPL-3.0; see LICENSE and NOTICE.md. Modified 2026-12-28: libhardware_legacy.so and libmedia.so stand-ins for blob-free trees, see installStandIns(); Gecko's content sandbox is switched off, see sandboxEnv(); fb0 reports four screens to Gecko 32 and later, see fbPages(). Modified 2026-12-15: engmoded and its stand-in, see engmoded(); fakeperm, see fakeperm(). */
package app.aemu.core

import java.io.File
import java.io.IOException
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.URLDecoder

/**
 * Firefox OS ("B2G", the Gonk port) is not an Android system that runs apps: its userland is the Android kernel, bionic,
 * the HALs and a handful of native daemons (servicemanager, netd, mediaserver, rild...), and then ONE program, /system/b2g/b2g
 * (Gecko), which draws on the framebuffer itself and runs Gaia, the web-app UI. There is no zygote, no app_process, no
 * framework.jar, no system_server and no SurfaceFlinger in such a tree (the ZTE Open's init.rc still names a zygote and a
 * SurfaceFlinger, but the programs are not in /system and `system_init.startsurfaceflinger` is 0).
 *
 * The generic boot plan (servicemanager -> surfaceflinger -> zygote) therefore cannot start it, and GuestVm.doBoot refuses a tree
 * without framework.jar. It boots through the framework-less path instead (GuestVm.doMmi: binderd + servicemanager, fb0 and input
 * from the host, one native program), with Gecko as that program. This object supplies what that path needs:
 *  - recognising the tree ([isFirefoxOs]) and naming it ([skin]: "Firefox OS 1.1");
 *  - the program that is started ([service]: what init.b2g.rc starts, /system/bin/b2g.sh, which sets LD_PRELOAD, LD_LIBRARY_PATH
 *    and GRE_HOME and execs /system/b2g/b2g) and the daemon it blocks on without ([mediaserver]);
 *  - the boot signal needs nothing: Gecko's own shell.js sets sys.boot_completed once the home screen has loaded.
 */
object FirefoxOs {
    /** The init service of Gecko, as init.b2g.rc names it. */
    const val SERVICE = "b2g"
    const val SKIN = "Firefox OS"

    private const val B2G_DIR = "system/b2g"

    /**
     * The device the platform was made for is 320x480 (ZTE Open, Alcatel One Touch Fire, Geeksphone Keon: HVGA at 1x). Gaia of 1.x
     * lays out for it and for 480x800; the image starts at the first and the person can change it.
     */
    const val DEFAULT_WIDTH = 320
    const val DEFAULT_HEIGHT = 480
    const val DEFAULT_DENSITY = 160

    /** Millimetres that [px] pixels take on a panel of [density] dpi (never 0: the guest divides by it). */
    internal fun millimetres(px: Int, density: Int): Int =
        Math.round(px * 25.4 / density.coerceIn(80, 960)).toInt().coerceAtLeast(1)

    /**
     * Added for AEmulator Plus (2026-12-13): the physical size of fb0. Gecko has no density property of its own (libxul reads no
     * ro.sf.lcd_density): the DPI it lays out with is the one gralloc computes from the width/height in millimetres that
     * FBIOGET_VSCREENINFO reports, and its CSS pixel ratio follows from that. The translator's default size is a 217 dpi panel
     * whatever the VM setting says, so a 320x480 screen set to 165 dpi (the real ZTE Open) was laid out at a ratio near 1.4 and
     * Gaia ran off the right and bottom edges. The size is now the one that makes the panel exactly [density] dpi.
     */
    fun displayEnv(width: Int, height: Int, density: Int): Map<String, String> = mapOf(
        "GUEST_FB_MM_W" to millimetres(width, density).toString(),
        "GUEST_FB_MM_H" to millimetres(height, density).toString(),
    )

    /**
     * Added for AEmulator Plus (2026-12-28). Gecko 44 (Firefox OS 2.5, the T2Mobile Flame build, log 2ns77z) stops in its first seconds:
     * the last guest log lines are "Sandboxing support is required on this platform.  Recompile kernel with CONFIG_SECCOMP_FILTER=y"
     * and then nothing, fb0 stays all zero and no home screen is ever drawn.
     * That text is the MOZ_CRASH of `ContentParent::StartUp` (dom/ipc/ContentParent.cpp, libxul.so at 0xf1ef12 in this build): the parent
     * process asks libmozsandbox's `SandboxInfo` and crashes when the content sandbox is enabled (flag 1<<1) but the kernel has no
     * seccomp-bpf (flag 1<<0). `SandboxInfo` probes it with `prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, NULL)`, which must fail with EFAULT;
     * qemu-user answers every PR_SET_SECCOMP with EINVAL on purpose (the guest must not filter the translator's own system calls), so
     * the probe says "no seccomp" however new the host kernel is. The earlier Gecko 18 to 28 builds have no such check, which is why only
     * this one stalls. `pinPrefs` does not help: the check runs before any pref is read and whether or not content processes are used.
     *
     * libmozsandbox's `SandboxInfo` reads MOZ_DISABLE_CONTENT_SANDBOX when it is loaded and then leaves the enabled flag clear, so the
     * crash is skipped. Nothing is lost: apps run in the main process here (see [pinPrefs]), and a content process would be killed by
     * the seccomp filter at once anyway, since the system calls it filters under qemu-user are the translator's. KaiOS 3 gets the same
     * variables (GuestVm.startService). The other variables are the switches of the later Gecko versions for their other sandboxed
     * processes; Gecko 44 does not read them and an unread variable is harmless.
     *
     * [plain] is for the native engine, which hands variables on to the guest as they are; the 32-bit engines take them in the
     * guest-only `DHD_ENV_<X>` form (GuestRunner), as Tizen and Ubuntu Touch do.
     */
    fun sandboxEnv(plain: Boolean): Map<String, String> =
        listOf("MOZ_DISABLE_CONTENT_SANDBOX", "MOZ_DISABLE_GMP_SANDBOX", "MOZ_DISABLE_MEDIA_SANDBOX").associate { (if (plain) it else "DHD_ENV_$it") to "1" }

    /**
     * Added for AEmulator Plus (2026-12-29, log 2gpx3r). Whether this tree's Gecko draws through the BufferQueue display (the
     * firmware's gralloc hands its FramebufferSurface buffers out of fb0), read from the executable itself: the display code
     * (libdisplay) is linked into /system/b2g/b2g, and a build with that backend has `mozilla::GonkDisplayJB` and
     * `android::FramebufferSurface` in it (a Gecko 44 b2g does; its libxul has neither). A build without them draws on fb0 itself
     * (Gecko's own framebuffer backend, or the ICS display) and keeps the two 16 bpp screens it was run with. This replaces the rule
     * used a day earlier, "Gecko 32 and later", which was a judgement about where the display code changes, not something read from
     * the tree. A tree whose b2g cannot be read counts as not having it. Only a Gecko 44 tree could be looked at; the marker is the
     * class name, which does not change with the version.
     */
    fun bufferQueueDisplay(root: File): Boolean {
        val b2g = File(root, "$B2G_DIR/b2g")
        if (!b2g.isFile) return false
        val key = b2g.path
        val stamp = b2g.lastModified() xor b2g.length()
        displayCache?.let { (k, st, v) -> if (k == key && st == stamp) return v }
        val found = runCatching {
            val n = minOf(b2g.length(), 8L shl 20).toInt()
            val bytes = ByteArray(n)
            b2g.inputStream().use { var off = 0; while (off < n) { val r = it.read(bytes, off, n - off); if (r <= 0) break; off += r } }
            val text = String(bytes, Charsets.ISO_8859_1)
            text.contains("GonkDisplayJB") || text.contains("FramebufferSurface")
        }.getOrDefault(false)
        displayCache = Triple(key, stamp, found)
        return found
    }

    @Volatile private var displayCache: Triple<String, Long, Boolean>? = null

    /**
     * Added for AEmulator Plus (2026-12-28, log 2ns77z; rule changed 2026-12-29). How many screens fb0 reports (`yres_virtual / yres`,
     * GUEST_FB_PAGES) and the host view watches. A Gecko that draws on fb0 itself uses two. One with the BufferQueue display
     * ([bufferQueueDisplay]) allocates its FramebufferSurface buffers from fb0 through the firmware's gralloc, which hands out one
     * buffer per screen of `yres_virtual / yres` and answers ENOMEM after that. With two screens the Gecko 44 log reads
     * `GraphicBufferAllocator: alloc(320, 480, 2, 0x1b33) failed -12 (Out of memory)` and `FramebufferSurface dequeueBuffer:
     * createGraphicBuffer failed`, and not one frame is drawn (fb0 all zero). A real Flame has three; the stand's fb0 file holds
     * four, so that is what such a tree gets.
     */
    fun fbPages(root: File): Int = if (bufferQueueDisplay(root)) 4 else 2

    /**
     * Added for AEmulator Plus (2026-12-29, log 2gpx3r). Whether fb0 is a 32 bpp framebuffer (GUEST_FB_DEEP, with [fbPages] screens).
     * Gecko 44 draws through a FramebufferSurface whose buffers are RGBX_8888 (`alloc(320, 480, 2, 0x1b33)`) however deep fb0 is
     * declared, and the firmware's gralloc cuts each of them out of fb0 in units of `line_length * yres`. Declared as 16 bpp, a
     * 614400-byte buffer gets a 307200-byte slot: the buffers overlap and the screen is garbage (fb0 reads `000000ff 000000ff ...`,
     * opaque black 32 bit pixels, over three screens: the boot animation's clear). At 32 bpp they fit exactly. Decided by
     * [bufferQueueDisplay], as [fbPages]; a Gecko that draws on fb0 itself keeps 16 bpp. The host view then decodes fb0 as format 1
     * (bytes R,G,B,A) and the stand's fb0 file holds [fbPages] 32 bpp screens (TreeFixer.makeFb). Needs a translator with
     * GUEST_FB_DEEP (guest_fb.c, 2026-12-29); an older one ignores the variable and keeps answering 16 bpp, which is the garbage
     * described above and no worse than before.
     */
    fun fbDeep(root: File): Boolean = bufferQueueDisplay(root)

    /**
     * Added for AEmulator Plus (2026-12-30). The record the translator keeps of the screen the guest last posted (GUEST_FB_FLIP; 16 bytes,
     * little endian: "FLIP", screen, count, screens), which the host view reads. A host path: the translator opens it itself. Reset at
     * every boot by TreeFixer.makeFb.
     */
    fun fbFlipFile(root: File): File = File(root, "dhd.fbflip")

    private const val PREF_BEGIN = "// aemu-begin"
    private const val PREF_END = "// aemu-end"

    /**
     * Prefs that keep Gecko running in this emulator, appended to the GRE's defaults/pref/user.js (the file the vendor already
     * uses for its own prefs; it is read after omni.ja's b2g.js). Idempotent: the block is replaced, not repeated.
     *  - dom.ipc.tabs.disabled: every app frame runs in the main process. Each content process that Gecko forks and execs
     *    (plugin-container) ends at once here, which left the home screen's frame without a browser (window.js: "this.iframe.setVisible is
     *    not a function") and the home screen blank.
     *  - dom.ipc.processPrelaunch.enabled=false: Gecko keeps one spare content process ready and forks a new one the moment
     *    it dies, about every 40 ms in the log, which starved the emulated CPU.
     * run/oop.keep (empty file) leaves the vendor settings alone, to test content processes.
     */
    fun pinPrefs(root: File, keepOop: Boolean = false): Boolean {
        val f = File(root, "$B2G_DIR/defaults/pref/user.js")
        if (!f.parentFile.isDirectory) return false
        val old = if (f.isFile) f.readText(Charsets.UTF_8) else ""
        val b = old.indexOf(PREF_BEGIN)
        val e = old.indexOf(PREF_END)
        val base = if (b >= 0 && e > b) (old.substring(0, b) + old.substring(e + PREF_END.length)).trimEnd() + "\n" else old
        val block = if (keepOop) "" else buildString {
            append(PREF_BEGIN).append('\n')
            append("pref(\"dom.ipc.tabs.disabled\", true);\n")
            append("pref(\"dom.ipc.processPrelaunch.enabled\", false);\n")
            append(PREF_END).append('\n')
        }
        val next = if (base.endsWith("\n") || base.isEmpty()) base + block else base + "\n" + block
        if (next == old) return true
        f.writeText(next, Charsets.UTF_8)
        return true
    }

    /**
     * Modified 2026-12-28: executables of the GRE that lost their execute bit. A build that was packed from the build's output
     * folder (a zip without Unix modes, a tar of /system made by a tool that drops them) has /system/b2g/b2g at 0644, and the guest's
     * shell then stops at "can't execute: Permission denied" (exit code 126) before Gecko starts. Every ELF program or script under
     * the GRE that is not a library or a data file (no .so, .ja, .ini, ...) gets 0755; nothing that is executable already is touched.
     * Returns the names that were changed.
     */
    fun fixExecutableModes(root: File): List<String> {
        val base = File(root, B2G_DIR)
        val changed = ArrayList<String>()
        if (!base.isDirectory) return changed
        val skipExt = setOf("so", "ja", "ini", "js", "json", "xml", "png", "gif", "jpg", "dic", "aff", "list", "txt", "manifest", "properties", "html", "css", "dat", "bin")
        base.walkTopDown().maxDepth(4).filter { it.isFile && !java.nio.file.Files.isSymbolicLink(it.toPath()) }.forEach { f ->
            val ext = f.name.substringAfterLast('.', "").lowercase()
            if (ext in skipExt || f.name.contains(".so.") || f.canExecute()) return@forEach
            val head = ByteArray(4)
            val n = runCatching { f.inputStream().use { it.read(head) } }.getOrDefault(-1)
            val elf = n == 4 && head[0] == 0x7f.toByte() && head[1] == 'E'.code.toByte() && head[2] == 'L'.code.toByte() && head[3] == 'F'.code.toByte()
            val script = n >= 2 && head[0] == '#'.code.toByte() && head[1] == '!'.code.toByte()
            if (!elf && !script) return@forEach
            val ok = runCatching { android.system.Os.chmod(f.path, 0x1ed /* 0755 */); true }.getOrDefault(false) ||
                f.setExecutable(true, false)
            if (ok) changed.add(f.relativeTo(base).path)
        }
        return changed
    }

    /**
     * Added 2026-12-28: libraries a blob-free build leaves out. aries_blobfree (Xperia Z3 Compact, Gecko 44) was built without
     * the vendor-modified AOSP libraries (blobs-toinject.txt): there is no libhardware_legacy.so and no libmedia.so (nor
     * libaudioflinger.so, mediaserver or fakeperm). b2g links against libhardware_legacy.so, so the linker stops with
     * "could not load library libhardware_legacy.so" and Gecko never starts; libxul.so, libstagefright.so and
     * libstagefright_omx.so need libmedia.so next. Real ones would not help here (libmedia waits for AudioFlinger without end),
     * so the stand-ins in assets/engines/ffos-fill/ (source and build: native/ffos-stubs) are put into system/lib. A library
     * is installed only when no copy of it exists anywhere in the tree, and only for a 32-bit ARM Gecko. Audio output reports
     * "no device" (AudioTrack::initCheck fails), AudioSystem calls succeed at once, vibration goes to the timed_output node.
     * Returns the names that were installed.
     */
    val STAND_INS = listOf("libhardware_legacy.so", "libmedia.so")

    /**
     * Modified 2026-12-30 (log 2gpx3r, third run): a stand-in left by an earlier build of the app is replaced. The first version only
     * installed a library that was not there, so the libhardware_legacy.so without the Wi-Fi functions (4380 bytes) stayed in the
     * tree and Gecko kept ending in `MOZ_CRASH(Symbol not found in shared library : wifi_load_driver)`. A copy counts as ours when
     * it contains the string `aemu-ffos-standin` (every build since 2026-12-30) or is byte for byte one of the builds shipped before
     * that ([LEGACY_STAND_IN_SHA256]); any other library with that name is the firmware's and is never touched.
     */
    private val LEGACY_STAND_IN_SHA256 = setOf(
        "23252be42a1fbd715101dc755e5df7cccc962f14a67111e7cc6b5e32d6240e3b",   // libhardware_legacy.so, first version (no wifi_*)
        "d5938a7ac47d2ebe2e7bb253154740f82652c9f1995a0649e9356591c269c596",   // libhardware_legacy.so, with wifi_*, no marker
        "4bfe756ad2d958ce23191f78fbbc293f3b101045e8b4fa2cf78e22bfcd2b4457"    // libmedia.so, first version
    )

    private fun sha256(bytes: ByteArray): String =
        java.security.MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun isStandIn(file: File): Boolean = runCatching {
        if (file.length() > (4L shl 20)) return@runCatching false
        val bytes = file.readBytes()
        String(bytes, Charsets.ISO_8859_1).contains("aemu-ffos-standin") || sha256(bytes) in LEGACY_STAND_IN_SHA256
    }.getOrDefault(false)

    /** Returns what was done, e.g. "libmedia.so (installed)", "libhardware_legacy.so (updated)". */
    fun installStandIns(root: File, open: (String) -> java.io.InputStream): List<String> {
        val done = ArrayList<String>()
        val b2g = File(root, "$B2G_DIR/b2g")
        val libDir = File(root, "system/lib")
        if (!b2g.isFile || !libDir.isDirectory) return done
        // ELF header: e_machine (offset 18, little endian) 40 = ARM, and 32-bit (EI_CLASS 1)
        val head = ByteArray(20)
        val n = runCatching { b2g.inputStream().use { it.read(head) } }.getOrDefault(-1)
        if (n < 20 || head[4].toInt() != 1 || (head[18].toInt() and 0xff) != 40) return done
        for (name in STAND_INS) {
            val existing = listOf("system/lib", "vendor/lib", "system/vendor/lib", "system/b2g").map { File(root, "$it/$name") }.firstOrNull { it.exists() }
            val wanted = runCatching { open("engines/ffos-fill/$name").use { it.readBytes() } }.getOrNull() ?: continue
            val target = when {
                existing == null -> File(libDir, name)
                isStandIn(existing) && !existing.readBytes().contentEquals(wanted) -> existing
                else -> continue          // the firmware's own, or already this build
            }
            runCatching {
                target.writeBytes(wanted)
                runCatching { android.system.Os.chmod(target.path, 0x1a4 /* 0644 */) }
                done.add("$name (${if (existing == null) "installed" else "updated"})")
            }.onFailure { if (existing == null) target.delete() }
        }
        return done
    }

    /**
     * Gecko's launcher and its libraries are in the tree: /system/b2g/b2g next to libxul.so (or at least its application.ini).
     * Modified 2026-12-21: not a KaiOS 3 tree. It has the same two files, but under them is a Treble Android 10 userland that the
     * framework-less path here cannot start (no hwbinder, no HALs); it boots through GuestVm.doKaiOs, see [KaiOs]. KaiOS 2.x
     * (Gecko 48, no Treble) is still Firefox OS underneath and stays on this path.
     */
    fun isFirefoxOs(root: File): Boolean =
        File(root, "$B2G_DIR/b2g").isFile &&
            (File(root, "$B2G_DIR/libxul.so").isFile || File(root, "$B2G_DIR/application.ini").isFile) &&
            !KaiOs.isTreble(root)

    /**
     * Gecko milestone of the build ("18.1"): platform.ini [Build] Milestone, else application.ini [App] Version.
     * Null when neither file says.
     */
    fun geckoMilestone(root: File): String? {
        fun read(name: String): Map<String, String> =
            runCatching { parseIni(File(root, "$B2G_DIR/$name").readText(Charsets.UTF_8)) }.getOrDefault(emptyMap())
        return read("platform.ini")["Milestone"]?.takeIf { it.isNotBlank() }
            ?: read("application.ini")["Version"]?.takeIf { it.isNotBlank() }
    }

    /** key=value lines of an .ini file as one flat map (the first of a repeated key wins); sections and comments are skipped. */
    internal fun parseIni(text: String): Map<String, String> {
        val out = LinkedHashMap<String, String>()
        for (raw in text.lineSequence()) {
            val l = raw.trim()
            if (l.isEmpty() || l.startsWith("[") || l.startsWith(";") || l.startsWith("#")) continue
            val i = l.indexOf('=')
            if (i > 0) out.putIfAbsent(l.substring(0, i).trim(), l.substring(i + 1).trim())
        }
        return out
    }

    /**
     * The Firefox OS release a Gecko milestone belongs to. Gecko 18.0 was 1.0, 18.1 was 1.1 (the "v1.1hd" branch the ZTE Open ships),
     * and from 26 on each release took the next milestones of the train. Null for a milestone that is not one of them.
     */
    internal fun releaseFor(milestone: String?): String? {
        val parts = milestone?.trim()?.split('.') ?: return null
        val major = parts.getOrNull(0)?.toIntOrNull() ?: return null
        val minor = parts.getOrNull(1)?.toIntOrNull() ?: 0
        return when (major) {
            18 -> if (minor >= 1) "1.1" else "1.0"
            26 -> "1.2"
            28 -> "1.3"
            30 -> "1.4"
            32 -> "2.0"
            34 -> "2.1"
            37 -> "2.2"
            44 -> "2.5"
            else -> null
        }
    }

    /** "Firefox OS 1.1" for a Firefox OS tree (just "Firefox OS" when the release is not known), else null. */
    fun skin(root: File): String? {
        if (!isFirefoxOs(root)) return null
        val release = releaseFor(geckoMilestone(root))
        return if (release != null) "$SKIN $release" else SKIN
    }

    fun isSkin(skin: String?): Boolean = skin != null && skin.startsWith(SKIN)

    /** init.b2g.rc's start of Gecko, for a tree whose script is missing (a repacked tree): the same environment b2g.sh sets. */
    private const val INLINE_START =
        "umask 0027; export TMPDIR=/data/local/tmp; mkdir -p \$TMPDIR; chmod 1777 \$TMPDIR; " +
            "export LD_PRELOAD=/system/b2g/libmozglue.so; export LD_LIBRARY_PATH=/vendor/lib:/system/lib:/system/b2g; " +
            "export GRE_HOME=/system/b2g; exec /system/b2g/b2g"

    /**
     * What init.b2g.rc starts: /system/bin/b2g.sh (or, for a tree without the script, the same environment inline) as root.
     * Null when the tree is not Firefox OS.
     */
    fun service(root: File): GuestService? {
        if (!isFirefoxOs(root)) return null
        val argv = if (File(root, "system/bin/b2g.sh").isFile) listOf("/system/bin/b2g.sh") else listOf("/system/bin/sh", "-c", INLINE_START)
        return GuestService(SERVICE, argv, uid = 0, gid = 0)
    }

    /**
     * fakeperm (init.b2g.rc: `service fakeperm /system/bin/fakeperm`, class main, root). Added for AEmulator Plus (2026-12-15).
     * Gonk has no system_server, so nothing registers the "permission" service that libbinder's checkPermission() asks for.
     * mediaserver (AudioFlinger / AudioPolicyService) checks android.permission.MODIFY_AUDIO_SETTINGS for every caller, and without that
     * service checkPermission() loops forever ("ServiceManager: Waiting to check permission ... from uid=0 pid=<gecko>", one try a second)
     * while Gecko's main thread sits in the binder reply of the call that mediaserver is holding. Gecko then never gets as far as loading
     * the system app, so nothing is ever drawn and fb0 stays all zero. fakeperm is the tiny program Mozilla ships for exactly this: it
     * registers "permission" and answers every check with yes. It must run after servicemanager and before mediaserver.
     * Null when the tree has no such program.
     */
    fun fakeperm(root: File): GuestService? =
        if (File(root, "system/bin/fakeperm").isFile) GuestService("fakeperm", listOf("/system/bin/fakeperm"), uid = 0, gid = 0, optional = true) else null

    /** TCP port of engmoded, the engineering-mode HTTP daemon the Spreadtrum Gaia talks to. */
    const val ENGMODE_PORT = 1380

    /**
     * engmoded (init.sp8810.rc: `service engmoded /system/bin/engmoded`, class main, root). Added for AEmulator Plus (2026-12-15).
     * The Spreadtrum builds of Gaia (Spice MI-FX1 / Firefox OS 1.3 checked) do not launch the home screen until this daemon answers:
     * system/js/homescreen_launcher.js (fetchSettings) and bootstrap.js ask http://127.0.0.1:1380/engmode/?cmd=shell&shellcommand=getprop%20ro.engtest
     * and only go on from the XHR's onload. A refused connection is only logged ("xhr.onerror"), nothing asks again, so
     * `homescreen-ready` never fires, FtuLauncher never runs and the screen stays on the OS logo while Gecko idles.
     * Null when the tree has no such program (other Firefox OS builds do not need it).
     */
    fun engmoded(root: File): GuestService? =
        if (File(root, "system/bin/engmoded").isFile) GuestService("engmoded", listOf("/system/bin/engmoded"), uid = 0, gid = 0, optional = true) else null

    /** True once something accepts connections on 127.0.0.1:[port] (polled for up to [timeoutMs]). */
    fun waitListening(port: Int, timeoutMs: Long): Boolean {
        val end = System.currentTimeMillis() + timeoutMs
        while (true) {
            val ok = try { Socket().use { it.connect(InetSocketAddress(InetAddress.getByName("127.0.0.1"), port), 300); true } } catch (e: IOException) { false }
            if (ok) return true
            if (System.currentTimeMillis() >= end) return false
            try { Thread.sleep(150) } catch (e: InterruptedException) { return false }
        }
    }

    /**
     * Asks the daemon on 127.0.0.1:[port] what Gaia asks (`getprop ro.aemu.host`) and says whether the answer is the kind Gaia accepts:
     * HTTP 200 with a non-empty body (its XHR check is `status === 200 && response`, anything else is dropped without a retry).
     */
    fun engmodeAnswers(port: Int): Boolean {
        val raw = StringBuilder()
        try {
            Socket().use { c ->
                c.connect(InetSocketAddress(InetAddress.getByName("127.0.0.1"), port), 1000)
                c.soTimeout = 4000
                c.getOutputStream().write(("GET /engmode/?cmd=shell&shellcommand=getprop%20ro.aemu.host HTTP/1.1\r\nHost: 127.0.0.1:$port\r\nConnection: close\r\n\r\n").toByteArray(Charsets.ISO_8859_1))
                c.getOutputStream().flush()
                val buf = ByteArray(2048)
                val ins = c.getInputStream()
                try {
                    while (true) { val n = ins.read(buf); if (n < 0) break; raw.append(String(buf, 0, n, Charsets.ISO_8859_1)); if (raw.length > 16_384) break }
                } catch (e: java.net.SocketTimeoutException) {
                    // a server that keeps the connection open: what arrived is the answer
                }
            }
        } catch (e: IOException) {
            return false
        }
        val text = raw.toString()
        val end = text.indexOf("\r\n\r\n")
        if (end < 0) return false
        val status = text.substringBefore("\r\n").split(' ').getOrNull(1)
        return status == "200" && text.length > end + 4
    }

    /**
     * Host-side stand-in for engmoded, started only when the real one is not listening (its binary missing, or it died in the
     * translator). It answers what Gaia asks of it: `cmd=shell&shellcommand=getprop <key>` gets the guest's property (an empty
     * line when unset, as the real getprop prints), anything else an empty line. Both are 200 responses with a body, which is
     * all Gaia's check wants, and carry the CORS header the real daemon sends (the system app is app://, the daemon http://).
     */
    class EngmodeStub(private val prop: (String) -> String?, private val log: (String) -> Unit) {
        @Volatile private var server: ServerSocket? = null

        fun start(): Boolean {
            val s = try { ServerSocket(ENGMODE_PORT, 8, InetAddress.getByName("127.0.0.1")) } catch (e: IOException) {
                log("engmoded stand-in: cannot listen on port $ENGMODE_PORT (${e.message})"); return false
            }
            server = s
            Thread({
                while (!s.isClosed) {
                    val c = try { s.accept() } catch (e: IOException) { break }
                    Thread({ serve(c) }, "engmode-stub-conn").apply { isDaemon = true; start() }
                }
            }, "engmode-stub").apply { isDaemon = true; start() }
            return true
        }

        fun stop() { try { server?.close() } catch (e: IOException) { } ; server = null }

        private fun serve(c: Socket) {
            try {
                c.use {
                    it.soTimeout = 5000
                    val r = it.getInputStream().bufferedReader(Charsets.ISO_8859_1)
                    val line = r.readLine() ?: return
                    while (true) { val h = r.readLine() ?: break; if (h.isEmpty()) break }
                    val parts = line.split(' ')
                    val method = parts.getOrElse(0) { "" }
                    val target = parts.getOrElse(1) { "" }
                    val body = if (method == "GET") answer(target) else ""
                    val bytes = body.toByteArray(Charsets.UTF_8)
                    val head = "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: ${bytes.size}\r\n" +
                        "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\n" +
                        "Access-Control-Allow-Headers: Origin, No-Cache, X-Requested-With, If-Modified-Since, Pragma, Last-Modified, Cache-Control, Expires, Content-Type, X-E4M-With\r\n" +
                        "Connection: close\r\n\r\n"
                    val out = it.getOutputStream()
                    out.write(head.toByteArray(Charsets.ISO_8859_1)); out.write(bytes); out.flush()
                }
            } catch (e: IOException) {
                // a client that went away
            }
        }

        private fun answer(target: String): String {
            val query = target.substringAfter('?', "")
            val args = HashMap<String, String>()
            for (kv in query.split('&')) {
                if (kv.isEmpty()) continue
                val k = kv.substringBefore('=')
                val v = kv.substringAfter('=', "")
                args[k] = try { URLDecoder.decode(v, "UTF-8") } catch (e: IllegalArgumentException) { v }
            }
            val m = GETPROP.matchEntire(args["shellcommand"] ?: "") ?: return "\n"
            return (prop(m.groupValues[1]) ?: "") + "\n"
        }

        private companion object {
            val GETPROP = Regex("\\s*getprop\\s+([A-Za-z0-9_.\\-]+)\\s*")
        }
    }

    /**
     * mediaserver (AudioFlinger and the media players). Gecko's audio manager asks for AudioFlinger at start-up and libmedia's
     * AudioSystem waits for it without a limit, so Gecko must not be started before it is up (init.b2g.rc has it restart with Gecko).
     * Null when the tree has no such program.
     */
    fun mediaserver(root: File): GuestService? =
        if (File(root, "system/bin/mediaserver").isFile) GuestService("mediaserver", listOf("/system/bin/mediaserver"), optional = true) else null
}
