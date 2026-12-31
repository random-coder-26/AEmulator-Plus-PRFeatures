package app.aemu.wp8

import android.app.Activity
import android.content.Intent
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import app.aemu.core.*
import java.io.File
import kotlinx.coroutines.*

@Composable
internal fun Wp8Settings(id: String, onDismiss: () -> Unit) {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()
    var busy by remember { mutableStateOf(false) }
    var confirm by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf("") }

    fun operate(uri: Uri?, restore: Boolean = false) {
        if (busy) return
        busy = true
        status = "Working…"
        scope.launch {
            try {
                status = withContext(Dispatchers.IO) {
                    VmStorageLease(ctx.filesDir).use { lease ->
                        lease.acquire()
                        GuestStorageWriters.requireIdle(ctx)
                        val paths = VmPaths(ctx, id)
                        val disk = WindowsPhone.disk(paths)
                        check(disk.isFile) { "Missing phone disk" }
                        val save = Wp8Save(disk)
                        when {
                            uri == null -> {
                                val proc = ProcessBuilder(paths.nativeBin(WindowsPhone.ENGINE_LIB).absolutePath,
                                    "--disk", disk.absolutePath, "--reset").directory(disk.parentFile)
                                    .redirectErrorStream(true).start().reapable()
                                val result = proc.inputStream.bufferedReader().use { it.readText() }
                                check(proc.waitFor() == 0 && "WP8_RESET_OK" in result) { "Reset failed. " + result.takeLast(200) }
                                val temp = File(disk.path + ".restore")
                                check(!temp.exists() || temp.deleteRecursively()) { "Reset complete, temporary files remain" }
                                "Phone reset. The imported disk is unchanged."
                            }
                            restore -> {
                                checkNotNull(ctx.contentResolver.openInputStream(uri)).use(save::restore)
                                "Phone restored."
                            }
                            else -> {
                                checkNotNull(ctx.contentResolver.openOutputStream(uri, "wt")).use(save::export)
                                "Save exported."
                            }
                        }
                    }
                }
            } catch (e: Exception) {
                status = e.message ?: "Operation failed"
            } finally { busy = false }
        }
    }

    val export = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        if (it.resultCode == Activity.RESULT_OK) it.data?.data?.let { uri -> operate(uri) }
    }
    val restore = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        if (it.resultCode == Activity.RESULT_OK) it.data?.data?.let { uri -> operate(uri, true) }
    }
    fun document(action: String, mime: String) = Intent(action).addCategory(Intent.CATEGORY_OPENABLE)
        .setType(mime).putExtra(Intent.EXTRA_LOCAL_ONLY, true)

    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text("Windows Phone 8.0 · RM820") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text("Experimental offline NT mode. Choose Sign in later during setup. Stop all machines before managing saves.")
                Text("Saves contain unencrypted personal data. Restore only your own save to a new or reset phone.")
                TextButton(enabled = !busy, onClick = {
                    export.launch(document(Intent.ACTION_CREATE_DOCUMENT, "application/octet-stream")
                        .putExtra(Intent.EXTRA_TITLE, "RM820.wp8save"))
                }) { Text("Export save") }
                TextButton(enabled = !busy, onClick = {
                    restore.launch(document(Intent.ACTION_OPEN_DOCUMENT, "*/*"))
                }) { Text("Restore save") }
                TextButton(enabled = !busy, onClick = { confirm = true }) { Text("Reset phone") }
                if (status.isNotEmpty()) Text(status)
            }
        },
        confirmButton = { TextButton(enabled = !busy, onClick = onDismiss) { Text("Close") } }
    )
    if (confirm) AlertDialog(
        onDismissRequest = { confirm = false },
        title = { Text("Erase this phone’s local data?") },
        text = { Text("This permanently deletes apps, settings and files on this phone. The imported disk is kept.") },
        confirmButton = { TextButton(onClick = { confirm = false; operate(null) }) { Text("Erase data") } },
        dismissButton = { TextButton(onClick = { confirm = false }) { Text("Cancel") } }
    )
}
