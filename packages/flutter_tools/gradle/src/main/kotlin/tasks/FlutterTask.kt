// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import org.gradle.api.file.CopySpec
import org.gradle.api.file.FileCollection
import org.gradle.api.tasks.InputFiles
import org.gradle.api.tasks.Internal
import org.gradle.api.tasks.OutputDirectory
import org.gradle.api.tasks.OutputFiles
import org.gradle.api.tasks.PathSensitive
import org.gradle.api.tasks.PathSensitivity
import org.gradle.api.tasks.TaskAction
import org.gradle.work.DisableCachingByDefault
import java.io.File

// IMPORTANT: Do not add logic to the methods in this class directly,
// instead add logic to [FlutterTaskHelper].

/**
 * Flutter's implementation of a Gradle task. Gradle tasks can not be instantiated for testing,
 * so this class delegates all logic to [FlutterTaskHelper].
 */
@DisableCachingByDefault(because = "Flutter assemble manages its own incremental cache and depends on host SDK paths")
abstract class FlutterTask : BaseFlutterTask() {
    @get:OutputDirectory
    val outputDirectory: File?
        get() = FlutterTaskHelper.getOutputDirectory(flutterTask = this)

    // Warning assetsDirectory assets appear to return different contents.
    @get:Internal
    val assetsDirectory: String
        get() = FlutterTaskHelper.getAssetsDirectory(flutterTask = this)

    // Warning assetsDirectory assets appear to return different contents.
    @get:Internal
    val assets: CopySpec
        get() = FlutterTaskHelper.getAssets(project, flutterTask = this)

    @get:Internal
    val snapshots: CopySpec
        get() = FlutterTaskHelper.getSnapshots(project, flutterTask = this)

    // sourceFiles is a flat FileCollection of individual file roots parsed from flutter_build.d
    // plus pubspec.yaml. PathSensitivity.RELATIVE normalizes root regular files to filename-only,
    // which can collide when same-named assets (e.g. 2.0x/icon.png vs 3.0x/icon.png) swap
    // contents. Because FlutterTask is @DisableCachingByDefault, ABSOLUTE preserves exact local
    // up-to-date tracking while satisfying strict plugin validation.
    @get:InputFiles
    @get:PathSensitive(PathSensitivity.ABSOLUTE)
    val sourceFiles: FileCollection
        get() = FlutterTaskHelper.getSourceFiles(project, flutterTask = this)

    @get:OutputFiles
    val outputFiles: FileCollection
        get() = FlutterTaskHelper.getOutputFiles(project, flutterTask = this)

    @TaskAction
    fun build() = FlutterTaskHelper.build(flutterTask = this)
}
