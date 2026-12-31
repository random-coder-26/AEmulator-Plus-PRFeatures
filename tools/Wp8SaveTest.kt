package app.aemu.wp8

import java.io.*
import java.nio.file.Files

/** Run with the desktop Kotlin compiler alongside Wp8Save.kt. */
fun main() {
    val root = Files.createTempDirectory("wp8-save-test").toFile()
    try {
        val disk = File(root,"phone.raw").apply { writeBytes(ByteArray(584)) }
        val dir = File(root,"phone.raw.wp8-state").apply { mkdir() }
        val payload = File(dir, "Data/Programs/test.bin")
        checkNotNull(payload.parentFile).mkdirs()
        payload.writeText("local test")
        val overlay = File(dir, "overlay.bin")
        RandomAccessFile(overlay,"rw").use {
            it.setLength(1154695168L)
            it.writeBytes("WP8-RM820-v1")
            it.seek(it.length()-1)
            it.write(73)
        }
        val save = Wp8Save(disk)
        val bytes = ByteArrayOutputStream().also(save::export).toByteArray()
        check(runCatching { save.restore(bytes.inputStream()) }.isFailure)
        check(payload.readText() == "local test")
        check(dir.deleteRecursively())
        check(runCatching { save.restore(bytes.copyOf(bytes.size-5).inputStream()) }.isFailure)
        check(!dir.exists())
        save.restore(bytes.inputStream())
        check(payload.readText() == "local test")
        check(File(dir,"runner-v1").isFile)
        RandomAccessFile(overlay,"r").use {
            it.seek(1154695167L)
            check(it.read() == 73)
        }
        println("WP8 save round trip, overwrite refusal and truncated input checks passed")
    } finally {
        root.deleteRecursively()
    }
}
