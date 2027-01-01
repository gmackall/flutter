// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import org.gradle.api.Plugin
import org.gradle.api.initialization.Settings
import org.gradle.api.model.ObjectFactory
import java.io.File
import javax.inject.Inject

// Integration tests that cover this class include
// - packages/flutter_tools/test/integration.shard/android_gradle_daemon_cache_test.dart
// - packages/flutter_tools/test/integration.shard/android_plugin_compilesdkversion_mismatch_test.dart
// And can be run by following the README in  packages/flutter_tools/.

/**
 * Loads Android plugin metadata from the Flutter project's `.flutter-plugins-dependencies` file via
 * [NativePluginLoader] and configures [Settings] to `include` each native Flutter plugin.
 *
 * This must execute as a [Plugin] of [Settings] during Gradle's initialization phase rather than as
 * a custom Gradle task because `settings.include` mutates the set of included projects before any
 * `Project` or `Task` objects exist (https://github.com/flutter/flutter/issues/184419).
 */
@Suppress("unused") // This class is used by packages/flutter_tools/gradle/build.gradle.kts.
class FlutterAppPluginLoaderPlugin
    @Inject
    constructor(
        private val objects: ObjectFactory
    ) : Plugin<Settings> {
        override fun apply(settings: Settings) {
            val flutterProjectRoot: File =
                checkNotNull(settings.settingsDir.parentFile) {
                    "Settings directory has no parent directory: ${settings.settingsDir.absolutePath}"
                }

            NativePluginLoader
                .getPlugins(settings.providers, objects, flutterProjectRoot)
                .forEach { androidPlugin ->
                    val pluginDirectory = File(androidPlugin.path, "android")
                    check(
                        pluginDirectory.exists()
                    ) { "Plugin directory does not exist: ${pluginDirectory.absolutePath}" }
                    settings.include(":${androidPlugin.name}")
                    settings.project(":${androidPlugin.name}").projectDir = pluginDirectory
                }
        }
    }
