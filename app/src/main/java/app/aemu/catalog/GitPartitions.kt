/* AEmulator Plus addition, 2026-12-28: "Import from clipboard" - which parts of a git repository are firmware. GPL-3.0; see NOTICE.md. */
package app.aemu.catalog

import app.aemu.importer.PartKinds
import app.aemu.importer.PartitionNames

/**
 * What of a repository the importer is given. The names are the importer's own ([PartitionNames]), so "a partition" means
 * the same here as for a picked file or an archive member:
 *  - an image file (`boot.img`, `recovery.img`, `vendor_boot.img`, `system.img`, `vendor.img`, `product.img`, `super.img` ...);
 *  - a top-level folder with the files of a partition, the way device dump sites keep them (`system/`, `vendor/`,
 *    `product/`, `system_ext/`, `odm/` ...). Each such folder becomes `<folder>.tar`, a file the importer reads as the
 *    partition's files (it knows `vendor.tar`, `product.tar`, `system.tar` ... from firmware packages).
 */
internal object GitPartitions {
    /** The partition a file name stands for, or null when the importer would not take the file. Slot "_b" copies are not partitions of the active slot. */
    fun imageGroup(base: String): String? = when {
        PartitionNames.isSystem(base) -> "system"
        PartitionNames.isVendor(base) -> "vendor"
        PartitionNames.isOem(base) -> "oem"
        PartitionNames.isSuper(base) -> "super"
        PartKinds.isVendorBoot(base) -> "vendor_boot"
        PartitionNames.isBoot(base) -> "boot"
        PartitionNames.isRecovery(base) -> "recovery"
        else -> PartitionNames.extraMount(base)?.substringAfterLast('/')
    }

    /** Groups that only exist as an image: a folder with such a name (`boot/` of an unpacked ramdisk, say) is not read as partition files. */
    private val IMAGE_ONLY = setOf("super", "boot", "vendor_boot", "recovery")

    /** The partition a top-level folder holds the files of, or null when it is no partition (`META-INF`, `ramdisk`, `firmware`, `boot` ...). */
    fun folderGroup(dir: String): String? = imageGroup("${dir.lowercase()}.img")?.takeIf { it !in IMAGE_ONLY }

    /** Name of the tar made of a partition folder: what [app.aemu.importer.PartitionChoice] reads as that partition's files. */
    fun tarName(group: String) = "$group.tar"

    /** Whether the tar of [group] holds the root of the system partition (see [GitImport]): it gets its own layout rules. */
    fun isSystem(group: String) = group == "system"
}
