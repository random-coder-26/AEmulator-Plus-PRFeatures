package app.aemu.wp8
import java.io.*


fun main(args:Array<String>) {
    val dir = java.nio.file.Files.createTempDirectory(File(args[1]).toPath(),"wp73-").toFile()
    try {
        val src = File(args[0])
        val disk = object:File(dir,"phone.raw") {
            override fun createNewFile():Boolean {
                if(exists())return false
                java.nio.file.Files.newByteChannel(toPath(),java.nio.file.StandardOpenOption.CREATE_NEW,java.nio.file.StandardOpenOption.WRITE,java.nio.file.StandardOpenOption.SPARSE).close()
                return true
            }
        }
        val data = src.inputStream().use { it.readNBytes(7 * 131072) }
        fun rejected(buf: ByteArray) {
            val ex = runCatching { Wp8Ffu.extract(buf.inputStream(), disk) }.exceptionOrNull()
            check(ex != null && !disk.exists())
            println("Rejected: $ex")
        }
        rejected(data)
        rejected(data.clone().also { it[it.lastIndex] = (it.last().toInt() xor 1).toByte() })
        var last = -1
        src.inputStream().use { Wp8Ffu.extract(it,disk) { n -> check(n >= last); last = n } }
        check(disk.length() == 10737418240L && last == 100)
        check(runCatching { Wp8Ffu.extract(data.inputStream(),disk) }.isFailure && disk.length()==10737418240L)
        println("Real FFU import OK, 10 GiB, 100%, overwrite refused")
        val test = ProcessBuilder("python", "-B", "-c", """
            import sys
            sys.path.insert(0,'tools')
            from wp8_ffu import layout
            with open(sys.argv[1],'rb') as f, open(sys.argv[2],'rb') as out:
                size,b,plan,start=layout(f)
                used={off:i for i,targets in enumerate(plan) for off in targets}
                for off,i in used.items():
                    f.seek(start+i*b)
                    out.seek(off)
                    if out.read(b)!=f.read(b): raise ValueError(off)
                print('Matched',len(used),'distinct output blocks')
        """.trimIndent(),src.path,disk.path).inheritIO().start()
        check(test.waitFor()==0)
    } finally { dir.deleteRecursively() }
}

