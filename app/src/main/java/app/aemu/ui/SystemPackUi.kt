/* AEmulator Plus, 2026-12-26: test feature, compressed system files. GPL-3.0; see LICENSE. */
package app.aemu.ui

import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import app.aemu.R
import app.aemu.core.GuestImage
import app.aemu.core.SystemPack
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** Confirm, run and report. Stays open while working. */
@Composable
internal fun SystemPackDialog(img: GuestImage, onClose: () -> Unit) {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()
    val library = androidx.lifecycle.viewmodel.compose.viewModel<LibraryModel>()
    val packed = remember { SystemPack.isPacked(ctx, img.id) }
    var busy by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf<String?>(null) }
    AlertDialog(
        onDismissRequest = { if (!busy) onClose() },
        title = { Text(stringResource(if (packed) R.string.pack_restore else R.string.pack_compress)) },
        text = { Text(status ?: stringResource(if (packed) R.string.pack_restore_sub else R.string.pack_compress_sub)) },
        confirmButton = {
            if (status == null) TextButton(onClick = {
                busy = true
                status = ctx.getString(R.string.pack_working)
                scope.launch {
                    val result = withContext(Dispatchers.IO) {
                        runCatching {
                            if (packed) { SystemPack.unpack(ctx, img.id) {}; ctx.getString(R.string.pack_restored) }
                            else SystemPack.pack(ctx, img.id) {}.let {
                                ctx.getString(R.string.pack_done, it.files, it.originalBytes shr 20, it.packedBytes shr 20, it.onDemandBytes shr 20)
                            }
                        }
                    }
                    status = result.getOrElse { it.message ?: it.toString() }
                    busy = false
                    library.refreshSizes()
                }
            }) { Text(stringResource(if (packed) R.string.pack_restore else R.string.pack_compress)) }
        },
        dismissButton = { TextButton(enabled = !busy, onClick = onClose) { Text(stringResource(R.string.cancel)) } },
    )
}
