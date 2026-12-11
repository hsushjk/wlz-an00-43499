package com.topjohnwu.magisk.ui.superuser

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.lazy.staggeredgrid.LazyVerticalStaggeredGrid
import androidx.compose.foundation.lazy.staggeredgrid.StaggeredGridCells
import androidx.compose.foundation.lazy.staggeredgrid.items
import androidx.compose.foundation.lazy.staggeredgrid.rememberLazyStaggeredGridState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Search
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SearchBarDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TextField
import androidx.compose.material3.TextFieldDefaults
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.topjohnwu.magisk.ui.component.AppIcon
import com.topjohnwu.magisk.ui.component.AppSortFilterActions
import com.topjohnwu.magisk.ui.component.rememberBiometricAuth
import com.topjohnwu.magisk.ui.component.verticalScrollbar
import com.topjohnwu.magisk.core.R as CoreR

/**
 * Unified access list. Toggling an app on grants su AND hides root from every
 * other app (allowlist). Because a toggle grants root, every change is gated
 * behind biometric authentication when the user enabled it.
 *
 * Tapping a row body opens the process dialog, where root can be granted to a
 * subset of the app's processes instead of the whole package.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun UnifiedAccessScreen(
    viewModel: UnifiedAccessViewModel,
    modifier: Modifier = Modifier
) {
    val loading by viewModel.loading.collectAsStateWithLifecycle()
    val apps by viewModel.filteredApps.collectAsStateWithLifecycle()
    val uids by viewModel.filteredUids.collectAsStateWithLifecycle()
    val query by viewModel.query.collectAsStateWithLifecycle()
    val showSystem by viewModel.showSystem.collectAsStateWithLifecycle()
    val showOS by viewModel.showOS.collectAsStateWithLifecycle()
    val sortBy by viewModel.sortBy.collectAsStateWithLifecycle()
    val sortReverse by viewModel.sortReverse.collectAsStateWithLifecycle()
    val running by viewModel.runningProcesses.collectAsStateWithLifecycle()
    val requireAuth = rememberBiometricAuth()

    // The dialog follows the live row so the checkboxes update as rules change.
    var processPackage by remember { mutableStateOf<String?>(null) }
    val processApp = processPackage?.let { pkg -> apps.firstOrNull { it.packageName == pkg } }

    // Two independent sections: packages (whole package / per process) and raw
    // uids. They are OR dimensions of the same allowlist and never conflict.
    var section by rememberSaveable { mutableStateOf(0) }

    LaunchedEffect(processApp?.packageName) {
        processApp?.let { viewModel.loadRunningProcesses(it) }
    }

    val scrollBehavior = TopAppBarDefaults.pinnedScrollBehavior()
    Scaffold(
        modifier = modifier,
        topBar = {
            TopAppBar(
                title = { Text(stringResource(CoreR.string.access_title)) },
                actions = {
                    AppSortFilterActions(
                        sortBy = sortBy,
                        sortReverse = sortReverse,
                        onSortByChanged = { viewModel.setSortBy(it) },
                        onToggleSortReverse = { viewModel.toggleSortReverse() },
                        showSystem = showSystem,
                        showOS = showOS,
                        onShowSystemChanged = { viewModel.setShowSystem(it) },
                        onShowOSChanged = { viewModel.setShowOS(it) },
                    )
                },
                scrollBehavior = scrollBehavior
            )
        }
    ) { padding ->
        Column(modifier = Modifier.fillMaxSize().padding(padding)) {
            TextField(
                value = query,
                onValueChange = viewModel::setQuery,
                modifier = Modifier
                    .widthIn(max = 720.dp)
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 6.dp),
                placeholder = { Text(stringResource(CoreR.string.hide_filter_hint)) },
                leadingIcon = {
                    Icon(
                        imageVector = Icons.Default.Search,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                },
                trailingIcon = if (query.isNotEmpty()) {
                    {
                        IconButton(onClick = { viewModel.setQuery("") }) {
                            Icon(
                                imageVector = Icons.Default.Close,
                                contentDescription = stringResource(CoreR.string.close),
                                tint = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                        }
                    }
                } else null,
                shape = SearchBarDefaults.inputFieldShape,
                singleLine = true,
                colors = TextFieldDefaults.colors(
                    focusedContainerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
                    unfocusedContainerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
                    focusedIndicatorColor = Color.Transparent,
                    unfocusedIndicatorColor = Color.Transparent,
                    disabledIndicatorColor = Color.Transparent,
                )
            )

            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 2.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                FilterChip(
                    selected = section == 0,
                    onClick = { section = 0 },
                    label = { Text(stringResource(CoreR.string.access_tab_packages)) }
                )
                FilterChip(
                    selected = section == 1,
                    onClick = { section = 1 },
                    label = { Text(stringResource(CoreR.string.access_tab_uids)) }
                )
            }

            if (loading) {
                Box(
                    modifier = Modifier.fillMaxSize(),
                    contentAlignment = Alignment.Center
                ) {
                    CircularProgressIndicator()
                }
            } else if (section == 1) {
                val listState = rememberLazyListState()
                LazyColumn(
                    state = listState,
                    modifier = Modifier
                        .fillMaxSize()
                        .verticalScrollbar(listState, contentPadding = PaddingValues(vertical = 8.dp)),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)
                ) {
                    item {
                        Text(
                            text = stringResource(CoreR.string.access_uid_hint),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.padding(horizontal = 4.dp, vertical = 6.dp)
                        )
                    }
                    items(uids.size, key = { uids[it].uid }) { index ->
                        val row = uids[index]
                        UidRow(
                            state = row,
                            onToggle = { requireAuth { viewModel.toggleUid(row.uid, !row.isAllowed) } }
                        )
                    }
                }
            } else {
                val gridState = rememberLazyStaggeredGridState()
                LazyVerticalStaggeredGrid(
                    columns = StaggeredGridCells.Adaptive(320.dp),
                    state = gridState,
                    modifier = Modifier
                        .fillMaxSize()
                        .nestedScroll(scrollBehavior.nestedScrollConnection)
                        .verticalScrollbar(gridState, contentPadding = PaddingValues(vertical = 8.dp)),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
                    verticalItemSpacing = 8.dp,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    items(
                        items = apps,
                        key = { it.packageName },
                        contentType = { "AccessAppCard" }
                    ) { app ->
                        AccessAppCard(
                            app = app,
                            onToggle = { requireAuth { viewModel.toggleApp(app) } },
                            onOpenProcesses = { processPackage = app.packageName },
                        )
                    }
                }
            }
        }
    }

    processApp?.let { app ->
        ProcessRulesDialog(
            app = app,
            running = running[app.packageName].orEmpty(),
            onDismiss = { processPackage = null },
            onWholePackage = { allowed ->
                requireAuth { viewModel.setWholePackage(app, allowed) }
            },
            onProcess = { process, allowed ->
                requireAuth { viewModel.setProcessAllowed(app, process, allowed) }
            },
        )
    }
}

@Composable
private fun AccessAppCard(
    app: AccessAppState,
    onToggle: () -> Unit,
    onOpenProcesses: () -> Unit,
    modifier: Modifier = Modifier
) {
    Card(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(20.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerLow)
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(20.dp))
                .clickable(enabled = !app.isLocked, onClick = onOpenProcesses)
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            AppIcon(
                packageName = app.packageName,
                contentDescription = app.label,
                modifier = Modifier.size(40.dp)
            )
            Spacer(Modifier.width(12.dp))
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = app.label,
                    style = MaterialTheme.typography.titleMedium,
                )
                Spacer(Modifier.height(2.dp))
                Text(
                    text = when {
                        app.isLocked ->
                            "${app.packageName} · ${stringResource(CoreR.string.whitelist_locked)}"
                        app.uidAllowed ->
                            stringResource(CoreR.string.access_uid_rule, app.uid)
                        app.allowedProcesses.isNotEmpty() ->
                            stringResource(CoreR.string.access_processes_count, app.allowedProcesses.size)
                        else -> app.packageName
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    color = if (app.allowedProcesses.isNotEmpty() && !app.isAllowed)
                        MaterialTheme.colorScheme.primary
                    else MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
            Spacer(Modifier.width(8.dp))
            Checkbox(
                // Coverage from a uid rule is owned by the uid section.
                checked = app.isAllowed || app.uidAllowed,
                enabled = !app.isLocked && !app.uidAllowed,
                onCheckedChange = { onToggle() }
            )
        }
    }
}

/**
 * One row of the uid section: raw uid plus the processes (and known package
 * labels) living on it. Toggling grants or revokes the whole uid.
 */
@Composable
private fun UidRow(
    state: UidState,
    onToggle: () -> Unit,
    modifier: Modifier = Modifier
) {
    Card(
        modifier = modifier
            .fillMaxWidth()
            .padding(vertical = 4.dp),
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(
            containerColor = if (state.isAllowed)
                MaterialTheme.colorScheme.primaryContainer
            else MaterialTheme.colorScheme.surfaceContainerLow
        )
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clickable(onClick = onToggle, role = Role.Switch)
                .padding(horizontal = 14.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = stringResource(CoreR.string.access_uid_row_title, state.uid),
                    style = MaterialTheme.typography.titleSmall
                )
                val detail = state.processes.joinToString(", ").ifEmpty {
                    state.packages.joinToString(", ")
                }
                Text(
                    text = detail.ifEmpty { stringResource(CoreR.string.access_no_running_process) },
                    style = MaterialTheme.typography.bodySmall,
                    color = if (state.isAllowed)
                        MaterialTheme.colorScheme.onPrimaryContainer
                    else MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 3,
                    overflow = TextOverflow.Ellipsis
                )
            }
            Spacer(Modifier.width(8.dp))
            Checkbox(
                checked = state.isAllowed,
                onCheckedChange = { onToggle() }
            )
        }
    }
}

/**
 * Per-app rule editor: either the whole package, or an explicit subset of its
 * processes. The two are mutually exclusive by construction -- checking a
 * process while the whole package is on downgrades to that process.
 */
@Composable
private fun ProcessRulesDialog(
    app: AccessAppState,
    running: List<String>,
    onDismiss: () -> Unit,
    onWholePackage: (Boolean) -> Unit,
    onProcess: (String, Boolean) -> Unit,
) {
    var custom by remember(app.packageName) { mutableStateOf("") }

    val processes = remember(running, app.allowedProcesses) {
        (running + app.allowedProcesses).distinct().sorted()
    }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(app.label) },
        text = {
            Column(modifier = Modifier.heightIn(max = 520.dp)) {
                if (app.uidAllowed) {
                    // A raw uid rule owns this package; manage it in the uid
                    // section. Package/process rows here would be redundant.
                    Text(
                        text = stringResource(CoreR.string.access_uid_owned, app.uid),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.padding(bottom = 8.dp)
                    )
                }

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = stringResource(CoreR.string.access_whole_app),
                            style = MaterialTheme.typography.titleSmall
                        )
                        Text(
                            text = stringResource(CoreR.string.access_process_summary),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    Spacer(Modifier.width(12.dp))
                    Switch(
                        checked = app.isAllowed,
                        enabled = !app.isLocked && !app.uidAllowed,
                        onCheckedChange = onWholePackage
                    )
                }

                HorizontalDivider(modifier = Modifier.padding(vertical = 10.dp))

                Text(
                    text = stringResource(CoreR.string.access_running_processes),
                    style = MaterialTheme.typography.titleSmall
                )
                Spacer(Modifier.height(4.dp))
                if (processes.isEmpty()) {
                    Text(
                        text = stringResource(CoreR.string.access_no_running_process),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                } else {
                    LazyColumn(modifier = Modifier.heightIn(max = 200.dp)) {
                        items(processes.size) { index ->
                            val process = processes[index]
                            val checked = app.isAllowed || process in app.allowedProcesses
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    // While the whole package or the whole uid is
                                    // open every process is already covered; rows
                                    // only become selectable after both are off.
                                    .clickable(enabled = !app.isAllowed && !app.uidAllowed) {
                                        onProcess(process, process !in app.allowedProcesses)
                                    }
                                    .padding(vertical = 2.dp),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Column(modifier = Modifier.weight(1f)) {
                                    val short = shortProcess(process, app.packageName)
                                    Text(
                                        text = short,
                                        style = MaterialTheme.typography.bodyMedium
                                    )
                                    // The main process name is already the package name;
                                    // only sub-processes get a `pkg:proc` subtitle.
                                    if (short != process) {
                                        Text(
                                            text = process,
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant
                                        )
                                    }
                                }
                                Checkbox(
                                    checked = checked,
                                    enabled = !app.isAllowed && !app.uidAllowed,
                                    onCheckedChange = { onProcess(process, !checked) }
                                )
                            }
                        }
                    }
                }

                Spacer(Modifier.height(8.dp))
                Row(verticalAlignment = Alignment.CenterVertically) {
                    OutlinedTextField(
                        value = custom,
                        onValueChange = { custom = it.trim() },
                        modifier = Modifier.weight(1f),
                        placeholder = { Text(stringResource(CoreR.string.access_process_hint)) },
                        singleLine = true,
                        textStyle = MaterialTheme.typography.bodyMedium,
                        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
                        keyboardActions = KeyboardActions(onDone = {
                            if (custom.isNotEmpty() && !app.isAllowed && !app.uidAllowed) {
                                onProcess(custom, true)
                                custom = ""
                            }
                        })
                    )
                    Spacer(Modifier.width(8.dp))
                    TextButton(
                        enabled = custom.isNotEmpty() && !app.isAllowed && !app.uidAllowed,
                        onClick = {
                            onProcess(custom, true)
                            custom = ""
                        }
                    ) {
                        Text(stringResource(CoreR.string.access_add_process))
                    }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(CoreR.string.close))
            }
        }
    )
}

/** `com.pkg:remote` -> `:remote`, so the long package name is not repeated. */
private fun shortProcess(process: String, packageName: String): String {
    val prefix = "$packageName:"
    return if (process.startsWith(prefix)) process.removePrefix(packageName) else process
}
