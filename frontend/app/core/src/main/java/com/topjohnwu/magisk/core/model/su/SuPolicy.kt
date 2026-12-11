package com.topjohnwu.magisk.core.model.su

class SuPolicy(
    var uid: Int,
    var policy: Int = DENY,
    var logging: Boolean = true,
    var notification: Boolean = true,
    /**
     * Package that owns [uid] at the time the grant was made. The daemon uses
     * it to re-bind the grant if the app is reinstalled under a different uid,
     * and to drop it if the uid is recycled by another app. Empty for legacy
     * rows and for uids that own no package (root, shell).
     */
    var packageName: String = "",
) {
    companion object {
        const val QUERY = 0
        const val DENY = 1
        const val ALLOW = 2
        const val RESTRICT = 3
    }

    fun toMap(): MutableMap<String, Any> {
        return mutableMapOf(
            "uid" to uid,
            "policy" to policy,
            // Timed grants are no longer supported; all policies are permanent
            "until" to 0,
            "logging" to logging,
            "notification" to notification,
            "package_name" to packageName
        )
    }
}
