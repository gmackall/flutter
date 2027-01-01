// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import org.gradle.api.Plugin
import org.gradle.api.initialization.Settings
import org.jetbrains.kotlin.gradle.plugin.extraProperties
import java.io.File
import java.nio.file.Paths

// Integration tests that cover this class include
// - packages/flutter_tools/test/integration.shard/android_gradle_daemon_cache_test.dart
// - packages/flutter_tools/test/integration.shard/android_plugin_compilesdkversion_mismatch_test.dart
// And can be run by following the README in  packages/flutter_tools/.

/**
 * This plugin applies the native plugin loader plugin (../scripts/native_plugin_loader.gradle.kts),
 * configures the Flutter engine Maven repository on `dependencyResolutionManagement` (and, under
 * `PREFER_PROJECT`, registers a project-local `gradle.lifecycle.afterProject` hook for projects
 * declaring their own repositories), and configures the main project to `include` each loaded
 * Flutter plugin.
 */
@Suppress("unused") // This class is used by packages/flutter_tools/gradle/build.gradle.kts.
class FlutterAppPluginLoaderPlugin : Plugin<Settings> {
    override fun apply(settings: Settings) {
        val flutterProjectRoot: File = settings.settingsDir.parentFile
        val flutterSdkPath: String = FlutterSdkConfiguration.resolveFlutterSdkPath(settings)
        val flutterRoot: File =
            FlutterSdkConfiguration
                .resolveFile(settings.settingsDir, flutterSdkPath)
                .absoluteFile
                .normalize()

        settings.gradle.settingsEvaluated {
            val evaluatedSettings = this
            FlutterEngineRepository.configureSettings(evaluatedSettings) {
                FlutterSdkConfiguration.resolveEngineRepositoryUri(
                    providers = evaluatedSettings.providers,
                    baseDirectory = evaluatedSettings.layout.settingsDirectory,
                    baseDir = evaluatedSettings.settingsDir,
                    flutterRoot = flutterRoot,
                    localEngineRepo =
                        evaluatedSettings.providers
                            .gradleProperty(FlutterSdkConfiguration.PROP_LOCAL_ENGINE_REPO)
                            .orNull
                )
            }
        }

        settings.apply {
            from(
                Paths.get(
                    flutterRoot.absolutePath,
                    "packages",
                    "flutter_tools",
                    "gradle",
                    "src",
                    "main",
                    "scripts",
                    "native_plugin_loader.gradle.kts"
                )
            )
        }

        NativePluginLoaderReflectionBridge
            .getPlugins(settings.extraProperties, flutterProjectRoot)
            .forEach { androidPlugin ->
                val pluginDirectory = File(androidPlugin["path"] as String, "android")
                check(
                    pluginDirectory.exists()
                ) { "Plugin directory does not exist: ${pluginDirectory.absolutePath}" }
                val pluginName = androidPlugin["name"] as String
                settings.include(":$pluginName")
                settings.project(":$pluginName").projectDir = pluginDirectory
            }
    }
}
