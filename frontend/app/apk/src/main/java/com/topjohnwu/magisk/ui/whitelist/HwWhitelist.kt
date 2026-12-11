package com.topjohnwu.magisk.ui.whitelist

import com.topjohnwu.superuser.Shell

/**
 * Thin wrapper around the fork's `magisk --whitelist` CLI.
 *
 * Whitelist mode is the Shamiko-style inverse of the classic denylist: root is
 * hidden from every app unless it is on the allowlist. The native side keeps the
 * allowlist in its own `allowlist` SQL table, so all state is read back through
 * the CLI rather than mirrored in app preferences.
 *
 * A row is either a whole package (`process == ""`, every process of the app) or
 * one specific process (`com.pkg:remote`). The manager package is always seeded
 * into the allowlist by the native side (`enable_whitelist`); removing it would
 * make the app lose its own root view, so the UI presents that one row as locked.
 */
object HwWhitelist {

    /** The manager is force-allowed natively and must not be removable from the UI. */
    const val MANAGER_PACKAGE = "com.hw.m43499"

    private const val CLI = "magisk --whitelist"

    /** One allowlist row. */
    data class Entry(val packageName: String, val process: String) {
        val isWholePackage: Boolean get() = process.isEmpty()
    }

    /**
     * `status` exits 0 when whitelist mode is on and non-zero when off
     * (see cli.cpp: the WHITE_STATUS return code is `res != ENFORCED`).
     */
    fun isEnabled(): Boolean = runCatching {
        Shell.cmd("$CLI status").exec().isSuccess
    }.getOrDefault(false)

    fun setEnabled(enabled: Boolean) {
        val action = if (enabled) "enable" else "disable"
        Shell.cmd("$CLI $action").submit()
    }

    /**
     * Rows as printed by the CLI: bare `pkg` for a whole package, `pkg:process`
     * for a single process. Android package names cannot contain ':', so the
     * first ':' is an unambiguous separator.
     */
    fun listEntries(): List<Entry> = runCatching {
        Shell.cmd("$CLI ls").exec().out
            .map { it.trim() }
            .filter { it.isNotEmpty() }
            .map { line ->
                val sep = line.indexOf(':')
                if (sep < 0) Entry(line, "") else Entry(line.substring(0, sep), line.substring(sep + 1))
            }
    }.getOrDefault(emptyList())

    /** Packages with a whole-package rule. */
    fun listAllowed(): Set<String> =
        listEntries().filter { it.isWholePackage }.map { it.packageName }.toSet()

    /** Packages with any rule at all (whole package or a single process). */
    fun listAllowedPackages(): Set<String> =
        listEntries().map { it.packageName }.toSet()

    /**
     * Raw uid rules (`#uid` rows). A uid rule covers every package and process
     * running under that uid -- sharedUserId groups, cloned apps, everything.
     * It is the strongest rule: package/process rules become redundant while
     * one exists, and the UI keeps them mutually exclusive.
     */
    fun listUids(): Set<Int> = runCatching {
        Shell.cmd("$CLI ls").exec().out
            .mapNotNull { line ->
                line.trim().removePrefix("#").toIntOrNull()
            }
            .toSet()
    }.getOrDefault(emptySet())

    /** Process rules of one package, excluding the whole-package row. */
    fun listProcesses(packageName: String): Set<String> =
        listEntries()
            .filter { it.packageName == packageName && !it.isWholePackage }
            .map { it.process }
            .toSet()

    fun add(packageName: String, process: String = "") {
        if (packageName == MANAGER_PACKAGE) return
        Shell.cmd(if (process.isEmpty()) "$CLI add $packageName" else "$CLI add $packageName $process").submit()
    }

    fun remove(packageName: String, process: String = "") {
        if (packageName == MANAGER_PACKAGE) return
        // An empty process drops every row of the package, including the
        // process-specific ones.
        Shell.cmd(if (process.isEmpty()) "$CLI rm $packageName" else "$CLI rm $packageName $process").submit()
    }

    fun addUid(uid: Int) {
        Shell.cmd("$CLI adduid $uid").submit()
    }

    fun removeUid(uid: Int) {
        Shell.cmd("$CLI rmduid $uid").submit()
    }

    /**
     * Running process names of [uid], discovered through toybox `ps`. Offering
     * the real names beats making the user type `com.pkg:remote` by hand.
     */
    fun runningProcesses(uid: Int): List<String> = runCatching {
        // Absolute path on purpose: libsu's root shell does not resolve `ps`
        // through PATH reliably (bare `ps` exited 1 without output here).
        runningUidProcesses()[uid].orEmpty()
    }.getOrDefault(emptyList())

    /**
     * Every uid seen running on the device with its process names, from one
     * `ps` pass. This is the data source of the UID section: it includes
     * system daemons and other no-package entities (uid 1001+ system AIDs,
     * isolated uids) that a package query can never show. uid 0 (root is the
     * holder of the mechanism) and shell (2000) are excluded: rules for them
     * are natively rejected and they stay out of the UI.
     */
    fun runningUidProcesses(): Map<Int, List<String>> = runCatching {
        // Absolute path on purpose: libsu's root shell does not resolve `ps`
        // through PATH reliably (bare `ps` exited 1 without output here).
        Shell.cmd("/system/bin/ps -A -o UID,NAME").exec().out
            .mapNotNull { line ->
                val parts = line.trim().split(WHITESPACE, limit = 2)
                val uid = parts.getOrNull(0)?.toIntOrNull() ?: return@mapNotNull null
                if (parts.size == 2 && uid >= 1000 && uid != 2000 && parts[1].isNotEmpty())
                    uid to parts[1]
                else null
            }
            .groupBy({ it.first }, { it.second })
            .mapValues { (_, procs) -> procs.distinct().sorted() }
    }.getOrDefault(emptyMap())

    private val WHITESPACE = Regex("\\s+")
}
