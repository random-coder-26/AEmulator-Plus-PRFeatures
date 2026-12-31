/* AEmulator Plus addition, 2026-12-28: "Import from clipboard". GPL-3.0; see NOTICE.md. */
package app.aemu.ui

import app.aemu.core.service

import android.content.ClipboardManager
import android.content.Context
import android.text.format.Formatter
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import app.aemu.R
import app.aemu.catalog.DownloadStatus

/** The text on the clipboard, or null when it is empty or cannot be read. Call it from a tap: Android only lets the app in front read it. */
fun readClipboardText(ctx: Context): String? = runCatching {
    val clip = ctx.service(ClipboardManager::class.java)?.primaryClip
    if (clip == null || clip.itemCount == 0) null else clip.getItemAt(0).coerceToText(ctx)?.toString()
}.getOrNull()

/**
 * The progress of a download or git import started from the library: what is being fetched, a bar, and the sizes or the step
 * ([DownloadStatus.Running.label]). Hide leaves it running in its notification; Cancel stops it.
 */
@Composable
fun DownloadProgressDialog(d: DownloadStatus.Running, onHide: () -> Unit, onCancel: () -> Unit) {
    val ctx = LocalContext.current
    AlertDialog(
        // no dismissing by a tap outside or Back: Hide or Cancel is the way out
        onDismissRequest = {},
        title = {
            Text(stringResource(when {
                d.name.isEmpty() -> R.string.catalog_download_checking
                d.label != null -> R.string.git_title
                else -> R.string.catalog_download_title
            }))
        },
        text = {
            Column {
                if (d.name.isNotEmpty()) {
                    Text(d.name, maxLines = 2, overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.bodyMedium)
                    Spacer(Modifier.height(12.dp))
                }
                if (d.total > 0) LinearProgressIndicator(progress = { (d.done.toFloat() / d.total).coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth())
                else LinearProgressIndicator(Modifier.fillMaxWidth())
                if (d.name.isNotEmpty()) {
                    Spacer(Modifier.height(8.dp))
                    val sizes = if (d.total > 0) "${Formatter.formatShortFileSize(ctx, d.done)} / ${Formatter.formatShortFileSize(ctx, d.total)}"
                        else Formatter.formatShortFileSize(ctx, d.done)
                    Text(d.label ?: if (d.speed > 0) "$sizes (${Formatter.formatShortFileSize(ctx, d.speed)}/s)" else sizes,
                        style = MaterialTheme.typography.bodySmall)
                }
            }
        },
        dismissButton = { TextButton(onClick = onHide) { Text(stringResource(R.string.rom_dl_hide)) } },
        confirmButton = { TextButton(onClick = onCancel) { Text(stringResource(R.string.cancel)) } },
    )
}
