package app.aemu

import android.app.Application
import app.aemu.core.Keeper
import app.aemu.core.OrphanGuard
import java.io.File

class AemuApp : Application() {
    override fun onCreate() {
        super.onCreate()
        app.aemu.core.HostAbi.init(this)
        Keeper.ensureChannel(this)
        OrphanGuard.init(this)
        // every process runs this; only the main one sweeps
        val name = runCatching { File("/proc/self/cmdline").readText().substringBefore('\u0000') }.getOrDefault("")
        if (name == packageName) OrphanGuard.sweep(this)
    }
}
