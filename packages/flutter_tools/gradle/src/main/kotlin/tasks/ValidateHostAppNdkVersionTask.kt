// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import com.flutter.gradle.HostAppNdkVersionChecker
import org.gradle.api.DefaultTask
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.provider.ListProperty
import org.gradle.api.provider.Property
import org.gradle.api.provider.ProviderFactory
import org.gradle.api.tasks.Input
import org.gradle.api.tasks.Internal
import org.gradle.api.tasks.Optional
import org.gradle.api.tasks.TaskAction
import org.gradle.work.DisableCachingByDefault
import java.io.Serializable
import javax.inject.Inject

/**
 * Serializable snapshot of an evaluated Android application project that consumes a Flutter module
 * in a production runtime configuration and is configured with a different, valid NDK version.
 */
data class HostAppNdkCandidate(
    val projectPath: String,
    val buildFilePath: String,
    val configuredNdkVersion: String,
    val normalizedNdkVersion: String,
    val isGeneratedHostApp: Boolean
) : Serializable {
    companion object {
        private const val serialVersionUID: Long = 1L
    }
}

/**
 * Non-mutating, diagnostic-only task registered on a Flutter module project that checks whether
 * each consuming Android host application's finalized `ndkVersion` is installed in the local
 * Android SDK, logging an actionable warning at `error` level (visible in Android Studio,
 * `./gradlew`, and `flutter build -q` without failing the build) when missing.
 *
 * Probing runs at execution time (with no declared outputs) so no environment variable or SDK file
 * provider is resolved during configuration, and warnings continue to be emitted on
 * configuration-cache hits until the host NDK is installed or aligned.
 */
@DisableCachingByDefault(
    because = "Checks the local Android SDK and NDK installation at build time and only emits warnings"
)
abstract class ValidateHostAppNdkVersionTask : DefaultTask() {
    @get:Internal
    abstract val rootProjectDir: DirectoryProperty

    @get:Input
    abstract val flutterModuleProjectPath: Property<String>

    @get:Input
    @get:Optional
    abstract val normalizedFlutterModuleNdkVersion: Property<String>

    @get:Input
    abstract val candidates: ListProperty<HostAppNdkCandidate>

    @get:Inject
    abstract val providers: ProviderFactory

    @TaskAction
    fun run() {
        val currentCandidates = candidates.get()
        if (currentCandidates.isEmpty()) {
            return
        }
        try {
            HostAppNdkVersionChecker.validateCandidates(
                rootProjectDir = rootProjectDir.get().asFile,
                flutterModuleProjectPath = flutterModuleProjectPath.get(),
                normalizedFlutterModuleNdkVersion = normalizedFlutterModuleNdkVersion.orNull,
                candidates = currentCandidates,
                providers = providers,
                logger = logger
            )
        } catch (e: Exception) {
            logger.debug("Skipping host app NDK version check due to unexpected error.", e)
        }
    }
}
