package com.topjohnwu.magisk.ui.component

import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember

/**
 * Biometric/device-credential gating for sensitive actions.
 *
 * This fork authorizes access exclusively through the unified allowlist
 * ("访问权限"): a root grant is decided by an explicit allowlist rule, not by
 * unlocking the device. Prompting for a PIN here neither grants nor revokes
 * anything, so it has been intentionally reduced to a no-op. Keeping the type
 * and call sites avoids churn in the upstream superuser screens while making
 * sure no biometric dialog can appear.
 */
class BiometricAuth internal constructor() : ((() -> Unit) -> Unit) {
    override fun invoke(action: () -> Unit) = action()
}

/**
 * Returns a lifecycle-safe authenticator. In this fork it executes the action
 * immediately — see [BiometricAuth] for why the prompt was removed.
 */
@Composable
fun rememberBiometricAuth(): BiometricAuth = remember { BiometricAuth() }
