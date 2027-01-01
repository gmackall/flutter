// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import io.mockk.Runs
import io.mockk.every
import io.mockk.just
import io.mockk.mockk
import io.mockk.verify
import kotlinx.serialization.SerializationException
import org.gradle.api.Action
import org.gradle.api.initialization.ProjectDescriptor
import org.gradle.api.initialization.Settings
import org.gradle.api.plugins.ObjectConfigurationAction
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.assertThrows
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.nio.charset.StandardCharsets
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertContains

class FlutterAppPluginLoaderPluginTest {
    @Test
    fun `apply includes native and dev plugins skips dart-only and never applies loader script`(
        @TempDir tempDir: Path
    ) {
        val flutterRoot = tempDir.resolve("app").toFile()
        val androidDir = File(flutterRoot, "android").apply { mkdirs() }
        val nativePluginDir = tempDir.resolve("native_plugin").toFile()
        val nativePluginAndroidDir = File(nativePluginDir, "android").apply { mkdirs() }
        val devPluginDir = tempDir.resolve("café_dev_plugin").toFile()
        val devPluginAndroidDir = File(devPluginDir, "android").apply { mkdirs() }
        val dartOnlyPluginDir = tempDir.resolve("dart_only_plugin").toFile().apply { mkdirs() }

        File(flutterRoot, NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE).writeText(
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "native_plugin",
                    "path": ${quoteJson(nativePluginDir.absolutePath)},
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  },
                  {
                    "name": "dev_plugin",
                    "path": ${quoteJson(devPluginDir.absolutePath)},
                    "dependencies": ["native_plugin"],
                    "native_build": true,
                    "dev_dependency": true
                  },
                  {
                    "name": "dart_only_plugin",
                    "path": ${quoteJson(dartOnlyPluginDir.absolutePath)},
                    "dependencies": [],
                    "native_build": false,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent(),
            StandardCharsets.UTF_8
        )

        val helperProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val nativeDescriptor = mockk<ProjectDescriptor>(relaxed = true)
        val devDescriptor = mockk<ProjectDescriptor>(relaxed = true)
        // Intentionally strict mock (not relaxed): any unexpected settings.apply or
        // settings.extensions / extraProperties access or local.properties lookup fails the test.
        val settings =
            mockk<Settings> {
                every { settingsDir } returns androidDir
                every { providers } returns helperProject.providers
                every { include(":native_plugin") } just Runs
                every { include(":dev_plugin") } just Runs
                every { project(":native_plugin") } returns nativeDescriptor
                every { project(":dev_plugin") } returns devDescriptor
            }

        FlutterAppPluginLoaderPlugin(helperProject.objects).apply(settings)

        verify(exactly = 1) { settings.include(":native_plugin") }
        verify(exactly = 1) { nativeDescriptor.projectDir = nativePluginAndroidDir }
        verify(exactly = 1) { settings.include(":dev_plugin") }
        verify(exactly = 1) { devDescriptor.projectDir = devPluginAndroidDir }
        verify(exactly = 0) { settings.include(":dart_only_plugin") }
        verify(exactly = 0) { settings.apply(any<Action<in ObjectConfigurationAction>>()) }
        verify(exactly = 0) { settings.apply(any<Map<String, *>>()) }
    }

    @Test
    fun `apply does nothing when dependencies file is absent`(
        @TempDir tempDir: Path
    ) {
        val androidDir = File(tempDir.toFile(), "app/android").apply { mkdirs() }
        val helperProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val settings =
            mockk<Settings> {
                every { settingsDir } returns androidDir
                every { providers } returns helperProject.providers
            }

        FlutterAppPluginLoaderPlugin(helperProject.objects).apply(settings)

        verify(exactly = 0) { settings.include(*anyVararg()) }
    }

    @Test
    fun `apply throws when native plugin android directory does not exist`(
        @TempDir tempDir: Path
    ) {
        val flutterRoot = tempDir.resolve("app").toFile()
        val androidDir = File(flutterRoot, "android").apply { mkdirs() }
        val missingPluginDir = tempDir.resolve("missing_plugin").toFile()

        File(flutterRoot, NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE).writeText(
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "missing_plugin",
                    "path": ${quoteJson(missingPluginDir.absolutePath)},
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent(),
            StandardCharsets.UTF_8
        )

        val helperProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val settings =
            mockk<Settings> {
                every { settingsDir } returns androidDir
                every { providers } returns helperProject.providers
            }

        val error =
            assertThrows<IllegalStateException> {
                FlutterAppPluginLoaderPlugin(helperProject.objects).apply(settings)
            }
        assertContains(error.message.orEmpty(), "Plugin directory does not exist")
        assertContains(error.message.orEmpty(), File(missingPluginDir, "android").absolutePath)
    }

    @Test
    fun `apply throws when settings directory has no parent`(
        @TempDir tempDir: Path
    ) {
        val helperProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val rootFile =
            mockk<File> {
                every { parentFile } returns null
                every { absolutePath } returns "/"
            }
        val settings =
            mockk<Settings> {
                every { settingsDir } returns rootFile
            }

        val error =
            assertThrows<IllegalStateException> {
                FlutterAppPluginLoaderPlugin(helperProject.objects).apply(settings)
            }
        assertContains(error.message.orEmpty(), "Settings directory has no parent directory")
    }

    @Test
    fun `apply propagates parse errors from malformed dependencies file`(
        @TempDir tempDir: Path
    ) {
        val flutterRoot = tempDir.resolve("app").toFile()
        val androidDir = File(flutterRoot, "android").apply { mkdirs() }
        File(flutterRoot, NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE).writeText("{broken")

        val helperProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val settings =
            mockk<Settings> {
                every { settingsDir } returns androidDir
                every { providers } returns helperProject.providers
            }

        assertThrows<SerializationException> {
            FlutterAppPluginLoaderPlugin(helperProject.objects).apply(settings)
        }
    }

    private fun quoteJson(value: String): String =
        kotlinx.serialization.json
            .JsonPrimitive(value)
            .toString()
}
