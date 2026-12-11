package com.topjohnwu.magisk.ui.whitelist

import android.content.pm.PackageManager.MATCH_UNINSTALLED_PACKAGES
import androidx.compose.runtime.Immutable
import androidx.lifecycle.viewModelScope
import com.topjohnwu.magisk.arch.AsyncLoadViewModel
import com.topjohnwu.magisk.core.AppContext
import com.topjohnwu.magisk.core.ktx.concurrentMap
import com.topjohnwu.magisk.core.ktx.getLabel
import com.topjohnwu.magisk.ui.component.AppSortBy
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.filter
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.flow.toCollection
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.withContext

/** One installed app and whether it is allowed to see root. */
@Immutable
data class AllowAppState(
    val packageName: String,
    val label: String,
    val isSystemApp: Boolean,
    val isApp: Boolean,
    val firstInstallTime: Long,
    val lastUpdateTime: Long,
    val isAllowed: Boolean,
    /** The manager is force-allowed natively; the UI must not offer to remove it. */
    val isLocked: Boolean = packageName == HwWhitelist.MANAGER_PACKAGE,
) : Comparable<AllowAppState> {
    override fun compareTo(other: AllowAppState) = comparator.compare(this, other)

    companion object {
        private val comparator = compareBy<AllowAppState>(
            { !it.isAllowed },
            { it.label.lowercase() },
            { it.packageName }
        )
    }
}

/**
 * Backing store for the whitelist screen. The allowlist lives in the native
 * daemon's database, so every toggle is pushed straight to the CLI and the
 * local state is updated optimistically to keep the list responsive.
 */
class WhitelistViewModel : AsyncLoadViewModel() {

    private val _loading = MutableStateFlow(true)
    val loading: StateFlow<Boolean> = _loading.asStateFlow()

    private val _enabled = MutableStateFlow(false)
    val enabled: StateFlow<Boolean> = _enabled.asStateFlow()

    private val _allApps = MutableStateFlow<List<AllowAppState>>(emptyList())

    private val _query = MutableStateFlow("")
    val query: StateFlow<String> = _query.asStateFlow()

    private val _showSystem = MutableStateFlow(false)
    val showSystem: StateFlow<Boolean> = _showSystem.asStateFlow()

    private val _showOS = MutableStateFlow(false)
    val showOS: StateFlow<Boolean> = _showOS.asStateFlow()

    private val _sortBy = MutableStateFlow(AppSortBy.NAME)
    val sortBy: StateFlow<AppSortBy> = _sortBy.asStateFlow()

    private val _sortReverse = MutableStateFlow(false)
    val sortReverse: StateFlow<Boolean> = _sortReverse.asStateFlow()

    val filteredApps: StateFlow<List<AllowAppState>> = combine(
        _allApps, _query, _showSystem, _showOS, _sortBy, _sortReverse
    ) { args ->
        @Suppress("UNCHECKED_CAST")
        val apps = args[0] as List<AllowAppState>
        val q = args[1] as String
        val showSys = args[2] as Boolean
        val showOS = args[3] as Boolean
        val sort = args[4] as AppSortBy
        val reverse = args[5] as Boolean

        val filtered = apps.filter { app ->
            val passFilter = app.isAllowed ||
                ((showSys || !app.isSystemApp) &&
                    ((showSys && showOS) || app.isApp))
            val passQuery = q.isBlank() ||
                app.label.contains(q, true) ||
                app.packageName.contains(q, true)
            passFilter && passQuery
        }

        val secondary: Comparator<AllowAppState> = when (sort) {
            AppSortBy.NAME -> compareBy(String.CASE_INSENSITIVE_ORDER) { it.label }
            AppSortBy.PACKAGE_NAME -> compareBy(String.CASE_INSENSITIVE_ORDER) { it.packageName }
            AppSortBy.INSTALL_TIME -> compareByDescending { it.firstInstallTime }
            AppSortBy.UPDATE_TIME -> compareByDescending { it.lastUpdateTime }
        }
        val comparator = compareBy<AllowAppState> { !it.isAllowed }
            .then(if (reverse) secondary.reversed() else secondary)
        filtered.sortedWith(comparator)
    }.stateIn(viewModelScope, SharingStarted.WhileSubscribed(5000), emptyList())

    fun setQuery(q: String) { _query.value = q }

    fun setShowSystem(v: Boolean) {
        _showSystem.value = v
        if (!v) _showOS.value = false
    }

    fun setShowOS(v: Boolean) { _showOS.value = v }
    fun setSortBy(s: AppSortBy) { _sortBy.value = s }
    fun toggleSortReverse() { _sortReverse.value = !_sortReverse.value }

    fun toggleWhitelist(enabled: Boolean) {
        HwWhitelist.setEnabled(enabled)
        _enabled.value = enabled
    }

    fun toggleApp(app: AllowAppState) {
        if (app.isLocked) return
        val newAllowed = !app.isAllowed
        if (newAllowed) HwWhitelist.add(app.packageName)
        else HwWhitelist.remove(app.packageName)

        _allApps.update { apps ->
            apps.map {
                if (it.packageName == app.packageName) it.copy(isAllowed = newAllowed) else it
            }
        }
    }

    override suspend fun doLoadWork() {
        _loading.value = true
        val enabled = HwWhitelist.isEnabled()
        val allowed = HwWhitelist.listAllowed()
        val apps = withContext(Dispatchers.Default) {
            val pm = AppContext.packageManager
            pm.getInstalledApplications(MATCH_UNINSTALLED_PACKAGES).run {
                asFlow()
                    .filter { AppContext.packageName != it.packageName }
                    .concurrentMap { info ->
                        val isAllowed = info.packageName in allowed
                        AllowAppState(
                            packageName = info.packageName,
                            label = info.getLabel(pm),
                            isSystemApp = info.flags and android.content.pm.ApplicationInfo.FLAG_SYSTEM != 0,
                            isApp = android.os.Process.isApplicationUid(info.uid),
                            firstInstallTime = runCatching {
                                pm.getPackageInfo(info.packageName, 0).firstInstallTime
                            }.getOrDefault(0L),
                            lastUpdateTime = runCatching {
                                pm.getPackageInfo(info.packageName, 0).lastUpdateTime
                            }.getOrDefault(0L),
                            isAllowed = isAllowed,
                        )
                    }
                    .toCollection(ArrayList(size + 1))
            }
        }
        _enabled.value = enabled
        _allApps.value = apps
        _loading.value = false
    }
}
