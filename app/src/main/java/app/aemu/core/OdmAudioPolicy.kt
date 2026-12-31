/* Added for AEmulator Plus (2026-12-28). GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.io.File
import java.nio.file.Files

/**
 * audioserver reads /odm/etc before /vendor/etc. Where the engine's audio policy took the place of the vendor's, a board file
 * left in odm still wins: the ADT-4 links /odm/etc/audio_policy_configuration.xml to /oem/etc, and its hardware A/V sync
 * output made audioserver abort on the engine's HAL ("HW_AV_SYNC requested but HAL does not implement pause and resume").
 * The odm entry (file or link) is set aside.
 */
object OdmAudioPolicy {
    private const val NAME = "audio_policy_configuration.xml"

    /** Returns the paths that were set aside. */
    fun park(root: File): List<String> {
        // only when the engine's policy is installed: the vendor's own is parked and another is in its place
        if (!File(root, "system/.aemu-parked/vendor#etc#$NAME").isFile || !File(root, "vendor/etc/$NAME").isFile) return emptyList()
        return listOf("odm/etc/audio/$NAME", "odm/etc/$NAME").filter { rel ->
            val f = File(root, rel)
            // (a link counts even when its target cannot be followed from the host)
            (Files.isSymbolicLink(f.toPath()) || f.isFile) &&
                // /odm may itself lead to the vendor's directory: that is the engine's file
                f.parentFile?.canonicalFile?.path?.startsWith(File(root, "vendor/etc").canonicalPath) != true &&
                f.renameTo(File(root, "system/.aemu-parked/${rel.replace('/', '#')}"))
        }
    }
}
