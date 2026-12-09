/* Added for AEmulator Plus, 2026-12-08: dialog in the running VM's menu to trigger simulated
 * device failure scenarios (Samsung Upload Mode, modem/CP crashes, "Can't load Android system"
 * recovery, Android Verified Boot non-green states, and failed update screens).
 * GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import app.aemu.R
import app.aemu.core.AvbState
import app.aemu.core.BootFailMode
import app.aemu.core.FailedUpdateReason
import app.aemu.core.FailedUpdateStyle
import app.aemu.core.ModemCrashMode
import app.aemu.core.RecoveryCorruptReason
import app.aemu.core.UploadCause

@Composable
fun FailScenarioDialog(
    isSamsung: Boolean,
    radioEnabled: Boolean,
    inRecovery: Boolean,
    modemCrashed: Boolean,
    hasActiveFailScreen: Boolean,
    currentAvbState: AvbState,
    onTriggerSamsungUpload: (UploadCause) -> Unit,
    onTriggerModemCrash: (ModemCrashMode) -> Unit,
    onRecoverModem: () -> Unit,
    onTriggerCantLoadRecovery: (RecoveryCorruptReason, allowRealWipe: Boolean) -> Unit,
    onPreviewAvb: (AvbState) -> Unit,
    onApplyAvbAndReboot: (AvbState) -> Unit,
    onTriggerFailedUpdate: (FailedUpdateStyle, FailedUpdateReason, simulateProgress: Boolean) -> Unit,
    onExitFailScreenReboot: () -> Unit,
    onDismiss: () -> Unit,
) {
    var uploadCause by remember { mutableStateOf(UploadCause.KERNEL_PANIC) }
    var modemMode by remember { mutableStateOf(ModemCrashMode.SSR_RECOVER) }
    var corruptReason by remember { mutableStateOf(RecoveryCorruptReason.DATA_CORRUPT) }
    var allowRealWipe by remember { mutableStateOf(false) }
    var avbState by remember(currentAvbState) {
        mutableStateOf(if (currentAvbState.isNonGreen) currentAvbState else AvbState.ORANGE)
    }
    var updateStyle by remember { mutableStateOf(FailedUpdateStyle.AUTO) }
    var updateReason by remember { mutableStateOf(FailedUpdateReason.SIGNATURE_FAILED) }
    var updateProgress by remember { mutableStateOf(true) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            VmDialogWindowConfig()
            Text(stringResource(R.string.fail_title))
        },
        text = {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .heightIn(max = 460.dp)
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Text(
                    text = stringResource(R.string.fail_subtitle),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )

                if (hasActiveFailScreen) {
                    Surface(
                        color = MaterialTheme.colorScheme.errorContainer,
                        shape = RoundedCornerShape(12.dp),
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            Text(
                                text = stringResource(R.string.fail_active_banner),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onErrorContainer,
                            )
                            Button(
                                onClick = { onExitFailScreenReboot(); onDismiss() },
                                modifier = Modifier.fillMaxWidth(),
                            ) { Text(stringResource(R.string.fail_exit_reboot)) }
                        }
                    }
                }

                // 1. Samsung Upload Mode
                FailSectionCard(
                    title = stringResource(R.string.fail_upload_title),
                    subtitle = stringResource(if (isSamsung) R.string.fail_upload_sub else R.string.fail_upload_samsung_only),
                ) {
                    if (isSamsung) {
                        CompactDropdownRow(
                            label = stringResource(R.string.fail_upload_cause),
                            selectedText = uploadCauseLabel(uploadCause),
                            options = UploadCause.entries,
                            optionLabel = { uploadCauseLabel(it) },
                            onSelect = { uploadCause = it },
                        )
                        FilledTonalButton(
                            onClick = { onTriggerSamsungUpload(uploadCause); onDismiss() },
                            modifier = Modifier.fillMaxWidth(),
                        ) { Text(stringResource(R.string.fail_upload_trigger)) }
                    }
                }

                // 2. Modem Crash (CP Crash)
                FailSectionCard(
                    title = stringResource(R.string.fail_modem_title),
                    subtitle = stringResource(if (radioEnabled) R.string.fail_modem_sub else R.string.fail_modem_radio_off),
                ) {
                    if (modemCrashed) {
                        Text(
                            text = stringResource(R.string.fail_modem_crashed_badge),
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                    CompactDropdownRow(
                        label = stringResource(R.string.fail_modem_mode),
                        selectedText = modemModeLabel(modemMode),
                        options = ModemCrashMode.entries,
                        optionLabel = { modemModeLabel(it) },
                        onSelect = { modemMode = it },
                    )
                    val canLiveCrash = (radioEnabled && !inRecovery) || modemMode == ModemCrashMode.FATAL_CRASH_SCREEN
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        FilledTonalButton(
                            enabled = canLiveCrash,
                            onClick = { onTriggerModemCrash(modemMode); onDismiss() },
                            modifier = Modifier.weight(1f),
                        ) { Text(stringResource(R.string.fail_modem_trigger)) }
                        if (modemCrashed) {
                            OutlinedButton(
                                onClick = { onRecoverModem(); onDismiss() },
                                modifier = Modifier.weight(1f),
                            ) { Text(stringResource(R.string.fail_modem_recover)) }
                        }
                    }
                }

                // 3. "Can't load Android system" Recovery Mode
                FailSectionCard(
                    title = stringResource(R.string.fail_corrupt_title),
                    subtitle = stringResource(R.string.fail_corrupt_sub),
                ) {
                    CompactDropdownRow(
                        label = stringResource(R.string.fail_corrupt_reason),
                        selectedText = corruptReasonLabel(corruptReason),
                        options = RecoveryCorruptReason.entries,
                        optionLabel = { corruptReasonLabel(it) },
                        onSelect = { corruptReason = it },
                    )
                    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                        Column(Modifier.weight(1f).padding(end = 8.dp)) {
                            Text(stringResource(R.string.fail_corrupt_real_wipe), style = MaterialTheme.typography.bodySmall, fontWeight = FontWeight.Medium)
                            Text(
                                stringResource(R.string.fail_corrupt_real_wipe_sub),
                                style = MaterialTheme.typography.labelSmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        Switch(checked = allowRealWipe, onCheckedChange = { allowRealWipe = it })
                    }
                    FilledTonalButton(
                        onClick = { onTriggerCantLoadRecovery(corruptReason, allowRealWipe); onDismiss() },
                        modifier = Modifier.fillMaxWidth(),
                    ) { Text(stringResource(R.string.fail_corrupt_trigger)) }
                }

                // 4. Android Verified Boot (Non-Green States)
                FailSectionCard(
                    title = stringResource(R.string.fail_avb_title),
                    subtitle = stringResource(R.string.fail_avb_sub),
                ) {
                    CompactDropdownRow(
                        label = stringResource(R.string.fail_avb_state),
                        selectedText = avbStateLabel(avbState),
                        options = AvbState.entries,
                        optionLabel = { avbStateLabel(it) },
                        onSelect = { avbState = it },
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        if (avbState.isNonGreen) {
                            OutlinedButton(
                                onClick = { onPreviewAvb(avbState); onDismiss() },
                                modifier = Modifier.weight(1f),
                            ) { Text(stringResource(R.string.fail_avb_preview)) }
                        }
                        FilledTonalButton(
                            onClick = { onApplyAvbAndReboot(avbState); onDismiss() },
                            modifier = Modifier.weight(1f),
                        ) { Text(stringResource(R.string.fail_avb_apply_reboot)) }
                    }
                }

                // 5. Failed Update Screen
                FailSectionCard(
                    title = stringResource(R.string.fail_update_title),
                    subtitle = stringResource(R.string.fail_update_sub),
                ) {
                    CompactDropdownRow(
                        label = stringResource(R.string.fail_update_style),
                        selectedText = updateStyleLabel(updateStyle),
                        options = FailedUpdateStyle.entries,
                        optionLabel = { updateStyleLabel(it) },
                        onSelect = { updateStyle = it },
                    )
                    CompactDropdownRow(
                        label = stringResource(R.string.fail_update_reason),
                        selectedText = updateReasonLabel(updateReason),
                        options = FailedUpdateReason.entries,
                        optionLabel = { updateReasonLabel(it) },
                        onSelect = { updateReason = it },
                    )
                    if (updateStyle != FailedUpdateStyle.SAMSUNG_SMART_SWITCH) {
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text(stringResource(R.string.fail_update_progress), style = MaterialTheme.typography.bodySmall, modifier = Modifier.weight(1f))
                            Switch(checked = updateProgress, onCheckedChange = { updateProgress = it })
                        }
                    }
                    FilledTonalButton(
                        onClick = { onTriggerFailedUpdate(updateStyle, updateReason, updateProgress); onDismiss() },
                        modifier = Modifier.fillMaxWidth(),
                    ) { Text(stringResource(R.string.fail_update_trigger)) }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.close)) }
        },
    )
}

@Composable
private fun FailSectionCard(
    title: String,
    subtitle: String,
    content: @Composable () -> Unit,
) {
    Surface(
        color = MaterialTheme.colorScheme.surfaceContainerHigh,
        shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(
            modifier = Modifier.padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.5f))
            content()
        }
    }
}

@Composable
private fun <T> CompactDropdownRow(
    label: String,
    selectedText: String,
    options: List<T>,
    optionLabel: @Composable (T) -> String,
    onSelect: (T) -> Unit,
) {
    var open by remember { mutableStateOf(false) }
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
        Text(label, style = MaterialTheme.typography.bodySmall, modifier = Modifier.weight(1f))
        Box {
            TextButton(onClick = { open = true }) { Text(selectedText, maxLines = 1) }
            DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
                options.forEach { item ->
                    DropdownMenuItem(
                        text = { Text(optionLabel(item)) },
                        onClick = { open = false; onSelect(item) },
                    )
                }
            }
        }
    }
}

@Composable
fun avbStateLabel(state: AvbState): String = stringResource(
    when (state) {
        AvbState.GREEN -> R.string.fail_avb_green
        AvbState.YELLOW -> R.string.fail_avb_yellow
        AvbState.ORANGE -> R.string.fail_avb_orange
        AvbState.RED_CORRUPT -> R.string.fail_avb_red_corrupt
        AvbState.RED_NO_OS -> R.string.fail_avb_red_no_os
    },
)

@Composable
fun bootFailModeLabel(mode: BootFailMode): String = stringResource(
    when (mode) {
        BootFailMode.NONE -> R.string.vs_boot_fail_none
        BootFailMode.CANT_LOAD_ANDROID -> R.string.vs_boot_fail_corrupt
        BootFailMode.SAMSUNG_UPLOAD -> R.string.vs_boot_fail_upload
        BootFailMode.FAILED_UPDATE -> R.string.vs_boot_fail_update
    },
)

@Composable
private fun uploadCauseLabel(cause: UploadCause): String = stringResource(
    when (cause) {
        UploadCause.KERNEL_PANIC -> R.string.fail_upload_cause_panic
        UploadCause.CP_CRASH -> R.string.fail_upload_cause_cp
        UploadCause.FORCED_UPLOAD -> R.string.fail_upload_cause_forced
        UploadCause.WATCHDOG_RESET -> R.string.fail_upload_cause_wdt
        UploadCause.UNKNOWN -> R.string.fail_upload_cause_unknown
    },
)

@Composable
private fun modemModeLabel(mode: ModemCrashMode): String = stringResource(
    when (mode) {
        ModemCrashMode.SSR_RECOVER -> R.string.fail_modem_mode_ssr
        ModemCrashMode.PERMANENT -> R.string.fail_modem_mode_permanent
        ModemCrashMode.FATAL_CRASH_SCREEN -> R.string.fail_modem_mode_fatal
    },
)

@Composable
private fun corruptReasonLabel(reason: RecoveryCorruptReason): String = stringResource(
    when (reason) {
        RecoveryCorruptReason.DATA_CORRUPT -> R.string.fail_corrupt_reason_data
        RecoveryCorruptReason.RESCUE_PARTY -> R.string.fail_corrupt_reason_rescue
        RecoveryCorruptReason.INIT_USER0_FAILED -> R.string.fail_corrupt_reason_user0
        RecoveryCorruptReason.FS_MGR_MOUNT_ALL -> R.string.fail_corrupt_reason_mount
    },
)

@Composable
private fun updateStyleLabel(style: FailedUpdateStyle): String = stringResource(
    when (style) {
        FailedUpdateStyle.AUTO -> R.string.fail_update_style_auto
        FailedUpdateStyle.AOSP_ERROR -> R.string.fail_update_style_aosp
        FailedUpdateStyle.SAMSUNG_UPDATE_ERROR -> R.string.fail_update_style_samsung
        FailedUpdateStyle.SAMSUNG_SMART_SWITCH -> R.string.fail_update_style_smartswitch
        FailedUpdateStyle.AB_SLOT_FAIL -> R.string.fail_update_style_ab
    },
)

@Composable
private fun updateReasonLabel(reason: FailedUpdateReason): String = stringResource(
    when (reason) {
        FailedUpdateReason.SIGNATURE_FAILED -> R.string.fail_update_reason_sig
        FailedUpdateReason.STATUS_7 -> R.string.fail_update_reason_status7
        FailedUpdateReason.CORRUPT_PACKAGE -> R.string.fail_update_reason_corrupt
        FailedUpdateReason.AB_PAYLOAD_HASH -> R.string.fail_update_reason_ab
    },
)
