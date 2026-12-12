package com.topjohnwu.magisk.ui.superuser

import android.content.pm.ApplicationInfo.FLAG_SYSTEM
import android.content.pm.PackageManager.MATCH_UNINSTALLED_PACKAGES
import android.os.Process.FIRST_APPLICATION_UID
import android.os.Process.isApplicationUid
import androidx.compose.runtime.Immutable
import androidx.lifecycle.viewModelScope
import com.topjohnwu.magisk.arch.AsyncLoadViewModel
import com.topjohnwu.magisk.core.AppContext
import com.topjohnwu.magisk.core.data.magiskdb.PolicyDao
import com.topjohnwu.magisk.core.ktx.concurrentMap
import com.topjohnwu.magisk.core.ktx.getLabel
import com.topjohnwu.magisk.core.model.su.SuPolicy
import com.topjohnwu.magisk.core.su.SuEvents
import com.topjohnwu.magisk.ui.component.AppSortBy
import com.topjohnwu.magisk.ui.whitelist.HwWhitelist
import com.topjohnwu.superuser.Shell
import kotlinx.coroutines.CancellationException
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
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import timber.log.Timber

/**
 * Unified access list: one row per installed app, one toggle that controls both
 * root visibility (allowlist) and su authorization (policies). The native gate
 * in su/daemon.rs enforces the allowlist as a hard requirement, so an app that
 * is not on this list can neither see root nor obtain a root shell.
 */
@Immutable
data class AccessAppState(
    val uid: Int,
    val packageName: String,
    val label: String,
    val isSystemApp: Boolean,
    val isApp: Boolean,
    val firstInstallTime: Long,
    val lastUpdateTime: Long,
    /** Whole-package rule: every process of the app may see root. */
    val isAllowed: Boolean,
    /** Process-specific rules. Only meaningful while [isAllowed] is false. */
    val allowedProcesses: Set<String> = emptySet(),
    /**
     * Raw uid rule: everything running under this uid may see root. The
     * strongest rule -- while set, package/process rules are redundant and
     * hidden from the UI.
     */
    val uidAllowed: Boolean = false,
    /** The manager is force-allowed natively; the UI must not offer to remove it. */
    val isLocked: Boolean = packageName == HwWhitelist.MANAGER_PACKAGE,
) : Comparable<AccessAppState> {
    /** True when the app has any rule: whole package, a process, or its uid. */
    val hasAnyRule: Boolean get() = isAllowed || allowedProcesses.isNotEmpty() || uidAllowed

    override fun compareTo(other: AccessAppState) = comparator.compare(this, other)

    companion object {
        private val comparator = compareBy<AccessAppState>(
            { !it.hasAnyRule },
            { it.label.lowercase() },
            { it.packageName }
        )
    }
}

/**
 * One row of the UID section. Every running uid of the device, plus any uid
 * rule that exists without a currently running process -- both shown so a rule
 * can always be found and removed.
 */
@Immutable
data class UidState(
    val uid: Int,
    /** Process names currently running under this uid, sorted. */
    val processes: List<String>,
    /** Package labels sharing this uid, for context. */
    val packages: List<String>,
    val isAllowed: Boolean,
)

class UnifiedAccessViewModel(
    private val db: PolicyDao
) : AsyncLoadViewModel() {

    private val writeLock = Mutex()

    private val _loading = MutableStateFlow(true)
    val loading: StateFlow<Boolean> = _loading.asStateFlow()

    private val _allApps = MutableStateFlow<List<AccessAppState>>(emptyList())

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

    val filteredApps: StateFlow<List<AccessAppState>> = combine(
        _allApps, _query, _showSystem, _showOS, _sortBy, _sortReverse
    ) { args ->
        @Suppress("UNCHECKED_CAST")
        val apps = args[0] as List<AccessAppState>
        val q = args[1] as String
        val showSys = args[2] as Boolean
        val showOS = args[3] as Boolean
        val sort = args[4] as AppSortBy
        val reverse = args[5] as Boolean

        val filtered = apps.filter { app ->
            val passFilter = app.hasAnyRule ||
                ((showSys || !app.isSystemApp) &&
                    ((showSys && showOS) || app.isApp))
            val passQuery = q.isBlank() ||
                app.label.contains(q, true) ||
                app.packageName.contains(q, true)
            passFilter && passQuery
        }

        val secondary: Comparator<AccessAppState> = when (sort) {
            AppSortBy.NAME -> compareBy(String.CASE_INSENSITIVE_ORDER) { it.label }
            AppSortBy.PACKAGE_NAME -> compareBy(String.CASE_INSENSITIVE_ORDER) { it.packageName }
            AppSortBy.INSTALL_TIME -> compareByDescending { it.firstInstallTime }
            AppSortBy.UPDATE_TIME -> compareByDescending { it.lastUpdateTime }
        }
        val comparator = compareBy<AccessAppState> { !it.hasAnyRule }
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

    /**
     * Running process names per package, filled lazily when the process dialog
     * for an app is opened.
     */
    private val _runningProcesses = MutableStateFlow<Map<String, List<String>>>(emptyMap())
    val runningProcesses: StateFlow<Map<String, List<String>>> = _runningProcesses.asStateFlow()

    // ---------- UID section (independent of the package section) ----------

    private val _uidRows = MutableStateFlow<List<UidState>>(emptyList())

    val filteredUids: StateFlow<List<UidState>> = combine(_uidRows, _query) { rows, q ->
        rows.filter { row ->
            q.isBlank() || row.uid.toString().contains(q) ||
                row.packages.any { it.contains(q, true) } ||
                row.processes.any { it.contains(q, true) }
        }
    }.stateIn(viewModelScope, SharingStarted.WhileSubscribed(5000), emptyList())

    /**
     * UID rules are one independent OR dimension of the allowlist: a uid rule
     * and a package/process rule may coexist, and any one of them grants the
     * uid in question. Toggling here never touches the package section, and
     * vice versa -- matching the native side, where whitelist_uids and the
     * package/process caches are consulted independently.
     */
    fun toggleUid(uid: Int, allowed: Boolean) {
        val target = _uidRows.value.firstOrNull { it.uid == uid } ?: return
        if (target.isAllowed == allowed) return

        _uidRows.update { rows ->
            rows.map { if (it.uid == uid) it.copy(isAllowed = allowed) else it }
        }
        // Apps sharing this uid become covered (informational only).
        _allApps.update { apps ->
            apps.map { if (it.uid == uid) it.copy(uidAllowed = allowed) else it }
        }
        viewModelScope.launch {
            try {
                writeLock.withLock {
                    withContext(Dispatchers.IO) {
                        if (allowed) HwWhitelist.addUid(uid)
                        else HwWhitelist.removeUid(uid)
                        syncPolicy(uid, allowed)
                    }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                Timber.e(e)
                _uidRows.update { rows ->
                    rows.map { if (it.uid == uid) target else it }
                }
                _allApps.update { apps ->
                    apps.map { if (it.uid == uid) it.copy(uidAllowed = !allowed) else it }
                }
                return@launch
            }
            SuEvents.notifyPolicyChanged()
        }
    }

    /**
     * Quick toggle from the list. A package covered by a UID rule is managed
     * in the UID section -- unchecking here would be a no-op against the
     * native gate, so it is refused instead of pretending.
     */
    fun toggleApp(app: AccessAppState) {
        if (app.uidAllowed) return
        setWholePackage(app, !app.isAllowed)
    }

    /**
     * Whole-package rule. The invariant kept by the UI is that a package has
     * either one whole-package row or N process rows, never both: enabling the
     * whole package clears the process rows first.
     */
    fun setWholePackage(app: AccessAppState, allowed: Boolean) {
        if (app.isLocked) return
        val target = _allApps.value.firstOrNull { it.packageName == app.packageName } ?: return
        if (target.isAllowed == allowed) return

        _allApps.update { apps ->
            apps.map {
                if (it.packageName == app.packageName)
                    it.copy(isAllowed = allowed, allowedProcesses = emptySet())
                else it
            }
        }
        viewModelScope.launch {
            try {
                writeLock.withLock {
                    withContext(Dispatchers.IO) {
                        // A plain `rm` drops process rows too, which is exactly
                        // what we want before re-adding at either granularity.
                        HwWhitelist.remove(app.packageName)
                        if (allowed) HwWhitelist.add(app.packageName)
                        syncPolicy(app.uid, allowed)
                    }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                Timber.e(e)
                _allApps.update { apps ->
                    apps.map { if (it.packageName == app.packageName) target else it }
                }
                return@launch
            }
            SuEvents.notifyPolicyChanged()
        }
    }

    /**
     * Grant or revoke root visibility for a single process of an app, e.g.
     * `com.wps.moffice_eng:pushservice`. Checking a process while the whole
     * package is allowed downgrades the rule to that process only, preserving
     * the "whole package OR some processes" invariant.
     */
    fun setProcessAllowed(app: AccessAppState, process: String, allowed: Boolean) {
        if (app.isLocked) return
        val target = _allApps.value.firstOrNull { it.packageName == app.packageName } ?: return
        val newSet = if (allowed) target.allowedProcesses + process else target.allowedProcesses - process
        if (target.allowedProcesses == newSet && !target.isAllowed) return

        _allApps.update { apps ->
            apps.map {
                if (it.packageName == app.packageName)
                    it.copy(isAllowed = false, allowedProcesses = newSet)
                else it
            }
        }
        viewModelScope.launch {
            try {
                writeLock.withLock {
                    withContext(Dispatchers.IO) {
                        if (target.isAllowed) {
                            // Whole package -> explicit process subset.
                            HwWhitelist.remove(app.packageName)
                            newSet.forEach { HwWhitelist.add(app.packageName, it) }
                        } else {
                            if (allowed) HwWhitelist.add(app.packageName, process)
                            else HwWhitelist.remove(app.packageName, process)
                        }
                        syncPolicy(app.uid, newSet.isNotEmpty())
                    }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                Timber.e(e)
                _allApps.update { apps ->
                    apps.map { if (it.packageName == app.packageName) target else it }
                }
                return@launch
            }
            SuEvents.notifyPolicyChanged()
        }
    }

    /** Populate [runningProcesses] for the process dialog of [app]. */
    fun loadRunningProcesses(app: AccessAppState, force: Boolean = false) {
        if (!force && _runningProcesses.value.containsKey(app.packageName)) return
        viewModelScope.launch {
            val list = withContext(Dispatchers.IO) { HwWhitelist.runningProcesses(app.uid) }
            _runningProcesses.update { it + (app.packageName to list) }
        }
    }

    /**
     * Keep `policies` in sync with the allowlist. The allowlist is the hard
     * native gate, but su still needs a policy row; conversely dropping every
     * rule must revoke the grant or the app keeps a stale authorization.
     */
    private suspend fun syncPolicy(uid: Int, granted: Boolean) = withContext(Dispatchers.IO) {
        if (granted) {
            val policy = db.fetch(uid) ?: SuPolicy(uid)
            // Record the owning package so the daemon can re-bind this grant
            // if the app is reinstalled with a different uid, and so a stale
            // row cannot be inherited by whatever lands on this uid next.
            policy.packageName = runCatching {
                AppContext.packageManager.getNameForUid(uid)?.substringBefore(':')
            }.getOrNull() ?: ""
            if (policy.policy != SuPolicy.ALLOW) {
                policy.policy = SuPolicy.ALLOW
            }
            db.update(policy)
        } else {
            db.delete(uid)
        }
    }

    override suspend fun doLoadWork() {
        _loading.value = true
        // The unified semantic requires whitelist mode to be on: when it is off,
        // every app sees root regardless of the list.
        Shell.cmd("magisk --whitelist enable").exec()
        val entries = HwWhitelist.listEntries()
        val wholePackages = entries.filter { it.isWholePackage }.map { it.packageName }.toSet()
        val processRules = entries.filter { !it.isWholePackage }
            .groupBy({ it.packageName }, { it.process })
        val uidRules = HwWhitelist.listUids()
        val apps = withContext(Dispatchers.Default) {
            val pm = AppContext.packageManager
            pm.getInstalledApplications(MATCH_UNINSTALLED_PACKAGES).run {
                asFlow()
                    .filter { AppContext.packageName != it.packageName }
                    .concurrentMap { info ->
                        AccessAppState(
                            uid = info.uid,
                            packageName = info.packageName,
                            label = info.getLabel(pm),
                            isSystemApp = info.flags and FLAG_SYSTEM != 0,
                            isApp = isApplicationUid(info.uid),
                            firstInstallTime = runCatching {
                                pm.getPackageInfo(info.packageName, 0).firstInstallTime
                            }.getOrDefault(0L),
                            lastUpdateTime = runCatching {
                                pm.getPackageInfo(info.packageName, 0).lastUpdateTime
                            }.getOrDefault(0L),
                            isAllowed = info.packageName in wholePackages,
                            allowedProcesses = processRules[info.packageName]?.toSet() ?: emptySet(),
                            uidAllowed = info.uid in uidRules,
                        )
                    }
                    .toCollection(ArrayList(size + 1))
            }
        }
        _allApps.value = apps

        // UID section: every running uid of the device, plus any uid rule that
        // exists without a currently running process (kept listed so it can be
        // found and removed).
        val uidProcs = withContext(Dispatchers.IO) { HwWhitelist.runningUidProcesses() }
        val labelsByUid = apps.groupBy({ it.uid }, { it.label })
        // Native/system uids (< FIRST_APPLICATION_UID) are always exempt from
        // the hide engine (see logcat.cpp: uid < 10000 is skipped), so granting
        // them via a uid rule is a no-op. Hide them from the picker; keep only
        // historical <10000 rows that still have a rule so they can be removed.
        _uidRows.value = (uidProcs.keys + uidRules)
            .filter { it >= FIRST_APPLICATION_UID || it in uidRules }
            .map { uid ->
                UidState(
                    uid = uid,
                    processes = uidProcs[uid].orEmpty(),
                    packages = labelsByUid[uid].orEmpty().sorted(),
                    isAllowed = uid in uidRules,
                )
            }.sortedWith(compareBy({ !it.isAllowed }, { it.uid }))

        _loading.value = false
    }
}
