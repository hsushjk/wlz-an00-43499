package com.topjohnwu.magisk.core

import android.content.Context

/**
 * Live state reported by the home screen status cards: SELinux mode, installed module
 * count, and whether a Zygisk implementation is actually injecting.
 *
 * On this device Zygisk comes from a user-installed module rather than magiskinit (there
 * is no boot ramdisk), and it may be either Zygisk Next (zn-daemon) or NeoZygisk
 * (zygisk-ptrace64). The process table is the source of truth. Zygisk is only reported
 * as up when a live daemon exists *and* its loader is mapped into a zygote.
 */
object Layers {

    // Both Zygisk implementations are supported: Zygisk Next runs zn-daemon,
    // NeoZygisk runs zygisk-ptrace64 (and a zygiskd64 worker). pidof accepts
    // several names and returns the union, so one probe covers either one.
    const val ZYGISK_DAEMONS = "zn-daemon zygisk-ptrace64"

    private const val ZYGISK_DIR = "/data/adb/modules/zygisksu"
    private const val ZYGISK_INFO = "/data/adb/zygisksu/modules_info"

    @Volatile @JvmStatic var zygisk = false
        private set

    @Volatile @JvmStatic var selinux = ""
        private set

    // "enabled/total" installed module counts, e.g. "10/11"
    @Volatile @JvmStatic var modules = ""
        private set

    private var suPath: String? = null

    /**
     * Runs one command through `su` in a one-shot child process and returns its output.
     *
     * This deliberately bypasses libsu: its root state is cached at startup, and on this
     * build the cached shell could report success while every job returned an empty stream.
     * A short-lived `su -c` child is predictable and cheap enough for a poll that runs
     * every few seconds.
     */
    private fun probe(cmd: String): String {
        val su = suPath ?: run {
            val candidate = listOf(
                "/vendor/bin/su",
                "/data/local/mg7/.magisk/alt/su",
                "su"
            ).firstOrNull { it == "su" || java.io.File(it).canExecute() }
            candidate?.also { suPath = it } ?: return ""
        }
        return runCatching {
            val proc = ProcessBuilder(su, "-c", cmd)
                .redirectErrorStream(true)
                .start()
            val text = proc.inputStream.bufferedReader().use { it.readText() }
            if (!proc.waitFor(8, java.util.concurrent.TimeUnit.SECONDS)) proc.destroy()
            text.trim()
        }.getOrDefault("")
    }

    fun refresh() {
        val raw = probe(
            "echo Z:\$(pidof $ZYGISK_DAEMONS); " +
                "echo L:\$(for p in \$(pidof zygote64 zygote); do " +
                "grep -qa libzygisk /proc/\$p/maps 2>/dev/null && echo y; done); " +
                "echo S:\$(getenforce); " +
                "echo T:\$(find /data/adb/modules -mindepth 1 -maxdepth 1 -type d 2>/dev/null | wc -l); " +
                "echo D:\$(find /data/adb/modules -mindepth 2 -maxdepth 2 -name disable -type f 2>/dev/null | wc -l)"
        )
        fun field(key: String) = raw.lineSequence()
            .firstOrNull { it.startsWith("$key:") }
            ?.removePrefix("$key:").orEmpty().trim().orEmpty()

        // `pidof` prints every pid on one line ("6225 6853"), so split before testing.
        fun pids(value: String) =
            value.split(' ', '\n', '\t', '\r').any { it.toIntOrNull() != null }

        zygisk = pids(field("Z")) && field("L").contains('y')
        selinux = field("S").lineSequence().firstOrNull().orEmpty().trim()
        val total = field("T").toIntOrNull() ?: -1
        val disabled = field("D").toIntOrNull() ?: -1
        modules = if (total >= 0 && disabled >= 0) "${total - disabled}/$total" else ""
    }

    /** Text shown when the Zygisk cell is tapped: version, daemon, loaded modules. */
    fun zygiskDetails(context: Context): String {
        // One su round trip: four separate spawns take seconds and the dialog would look
        // stuck on its spinner.
        val raw = probe(
            "echo V:\$(sed -n 's/^version=//p' $ZYGISK_DIR/module.prop); " +
                "echo P:\$(pidof $ZYGISK_DAEMONS); " +
                "echo M:\$(cat $ZYGISK_INFO | tr '\\n' '|')"
        )
        val ver = raw.lineSequence().firstOrNull { it.startsWith("V:") }
            ?.removePrefix("V:").orEmpty().trim()
        val pid = raw.lineSequence().firstOrNull { it.startsWith("P:") }
            ?.removePrefix("P:").orEmpty().trim()
        val mods = raw.lineSequence().firstOrNull { it.startsWith("M:") }
            ?.removePrefix("M:").orEmpty().replace('|', '\n').trim()
        return buildString {
            append(context.getString(R.string.layers_version, ver.ifEmpty { context.getString(R.string.layers_unknown) }))
                .append('\n')
            append(
                if (pid.isNotEmpty()) context.getString(R.string.layers_daemon_running, pid)
                else context.getString(R.string.layers_daemon_stopped)
            ).append('\n')
            append(context.getString(R.string.layers_modules, mods.ifEmpty { context.getString(R.string.layers_modules_none) }))
        }
    }
}