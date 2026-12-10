// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import org.gradle.api.DefaultTask
import org.gradle.api.file.RegularFileProperty
import org.gradle.api.tasks.CacheableTask
import org.gradle.api.tasks.InputFile
import org.gradle.api.tasks.OutputFile
import org.gradle.api.tasks.PathSensitive
import org.gradle.api.tasks.PathSensitivity
import org.gradle.api.tasks.TaskAction

/**
 * Injects Flutter's application-birth startup pre-warmer into the merged AndroidManifest for
 * Flutter application projects that use a custom `android.app.Application` subclass instead of
 * `io.flutter.app.FlutterApplication`.
 *
 * See [StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest] for the injection rules.
 */
@CacheableTask
abstract class StartupPrewarmManifestTask : DefaultTask() {
    @get:InputFile
    @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val manifestFile: RegularFileProperty

    @get:OutputFile
    abstract val updatedManifest: RegularFileProperty

    @TaskAction
    fun processManifest() {
        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(
            manifestFile = manifestFile.get().asFile,
            updatedManifest = updatedManifest.get().asFile
        )
    }
}
