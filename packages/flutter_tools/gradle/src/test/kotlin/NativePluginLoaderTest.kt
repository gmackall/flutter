// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import io.mockk.every
import io.mockk.mockk
import io.mockk.verify
import kotlinx.serialization.SerializationException
import org.gradle.api.GradleException
import org.gradle.api.file.FileContents
import org.gradle.api.file.RegularFile
import org.gradle.api.provider.Provider
import org.gradle.api.provider.ProviderFactory
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.assertThrows
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.nio.charset.StandardCharsets
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class NativePluginLoaderTest {
    @Test
    fun `getPlugins returns empty list when dependencies file is missing`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()

        val plugins = NativePluginLoader.getPlugins(project.providers, project.objects, tempDir.toFile())

        assertEquals(emptyList(), plugins)
    }

    @Test
    fun `getPlugins throws GradleException when dependencies path is a directory`(
        @TempDir tempDir: Path
    ) {
        val dependenciesDir =
            File(tempDir.toFile(), NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE).apply {
                mkdirs()
            }
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()

        val error =
            assertThrows<GradleException> {
                NativePluginLoader.getPlugins(project.providers, project.objects, tempDir.toFile())
            }
        assertContains(error.message.orEmpty(), dependenciesDir.path)
        assertContains(error.message.orEmpty(), "regular file")
        assertContains(error.message.orEmpty(), "directory")
    }

    @Test
    fun `getPlugins parses valid android plugins and filters dart-only plugins`(
        @TempDir tempDir: Path
    ) {
        writeDependenciesFile(
            tempDir,
            """
            {
              "info": "This is a generated file; do not edit or check into version control.",
              "plugins": {
                "ios": [
                  {
                    "name": "ios_only_plugin",
                    "path": "/tmp/ios_only_plugin/",
                    "shared_darwin_source": true,
                    "native_build": true,
                    "dependencies": [],
                    "dev_dependency": false
                  }
                ],
                "android": [
                  {
                    "name": "plugin_a",
                    "path": "/tmp/plugin_a/",
                    "dependencies": ["plugin_b"],
                    "native_build": true,
                    "dev_dependency": false
                  },
                  {
                    "name": "plugin_b",
                    "path": "/tmp/plugin_b/",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": true
                  },
                  {
                    "name": "dart_only",
                    "path": "/tmp/dart_only/",
                    "dependencies": [],
                    "native_build": false,
                    "dev_dependency": false
                  },
                  {
                    "name": "omitted_native_build",
                    "path": "/tmp/omitted_native_build/",
                    "dependencies": [],
                    "dev_dependency": false
                  },
                  {
                    "name": "null_native_build",
                    "path": "/tmp/null_native_build/",
                    "dependencies": [],
                    "native_build": null,
                    "dev_dependency": false
                  }
                ],
                "web": []
              },
              "dependencyGraph": [],
              "date_created": "1970-01-01 00:00:00.000",
              "version": "0.0.0-unknown",
              "swift_package_manager_enabled": { "ios": false, "macos": false }
            }
            """.trimIndent()
        )
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()

        val plugins = NativePluginLoader.getPlugins(project.providers, project.objects, tempDir.toFile())

        assertEquals(
            listOf(
                AndroidPluginMetadata(
                    name = "plugin_a",
                    path = "/tmp/plugin_a/",
                    dependencies = listOf("plugin_b"),
                    devDependency = false,
                    nativeBuild = true
                ),
                AndroidPluginMetadata(
                    name = "plugin_b",
                    path = "/tmp/plugin_b/",
                    dependencies = emptyList(),
                    devDependency = true,
                    nativeBuild = true
                ),
                AndroidPluginMetadata(
                    name = "omitted_native_build",
                    path = "/tmp/omitted_native_build/",
                    dependencies = emptyList(),
                    devDependency = false,
                    nativeBuild = true
                ),
                AndroidPluginMetadata(
                    name = "null_native_build",
                    path = "/tmp/null_native_build/",
                    dependencies = emptyList(),
                    devDependency = false,
                    nativeBuild = true
                )
            ),
            plugins
        )
    }

    @Test
    fun `parsePlugins returns empty list when android section is missing null or empty`() {
        assertEquals(emptyList(), NativePluginLoader.parsePlugins("""{"plugins": {}}"""))
        assertEquals(emptyList(), NativePluginLoader.parsePlugins("""{"plugins": {"android": null}}"""))
        assertEquals(emptyList(), NativePluginLoader.parsePlugins("""{"plugins": {"android": []}}"""))
    }

    @Test
    fun `getPlugins reads raw UTF-8 bytes via ProviderFactory fileContents and not asText`(
        @TempDir tempDir: Path
    ) {
        val utf8Path = "/Users/josé/café/日本語/plugin_a/"
        val jsonBytes =
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "utf8_plugin",
                    "path": "$utf8Path",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent().toByteArray(StandardCharsets.UTF_8)

        val realProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val fileContents = mockk<FileContents>()
        val bytesProvider = realProject.providers.provider { jsonBytes }
        every { fileContents.asBytes } returns bytesProvider

        val capturedFiles = mutableListOf<Provider<RegularFile>>()
        val providers = mockk<ProviderFactory>()
        every { providers.fileContents(capture(capturedFiles)) } returns fileContents

        val plugins = NativePluginLoader.getPlugins(providers, realProject.objects, tempDir.toFile())

        assertEquals(1, capturedFiles.size)
        assertEquals(
            File(tempDir.toFile(), NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE)
                .toPath()
                .toAbsolutePath()
                .normalize()
                .toFile(),
            capturedFiles.single().get().asFile
        )
        assertEquals(utf8Path, plugins.single().path)
        verify(exactly = 1) { providers.fileContents(any<Provider<RegularFile>>()) }
        verify(exactly = 1) { fileContents.asBytes }
        verify(exactly = 0) { fileContents.asText }
    }

    @Test
    fun `getPlugins preserves UTF-8 paths and Windows backslash paths`(
        @TempDir tempDir: Path
    ) {
        val utf8Path = "/home/müller/проекты/プラグイン/"
        writeDependenciesFile(
            tempDir,
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "utf8_plugin",
                    "path": "$utf8Path",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  },
                  {
                    "name": "win_single",
                    "path": "C:\\Users\\dev\\AppData\\Local\\Pub\\Cache\\win_single-1.0.0\\",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  },
                  {
                    "name": "win_escaped",
                    "path": "C:\\\\Users\\\\dev\\\\win_escaped\\\\",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent()
        )
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()

        val plugins = NativePluginLoader.getPlugins(project.providers, project.objects, tempDir.toFile())

        assertEquals(utf8Path, plugins[0].path)
        assertEquals("""C:\Users\dev\AppData\Local\Pub\Cache\win_single-1.0.0\""", plugins[1].path)
        assertEquals("""C:\\Users\\dev\\win_escaped\\""", plugins[2].path)
    }

    @Test
    fun `getPlugins does not statically cache results across separate builds`(
        @TempDir tempDir: Path
    ) {
        val firstProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        assertEquals(
            emptyList(),
            NativePluginLoader.getPlugins(firstProject.providers, firstProject.objects, tempDir.toFile())
        )

        writeDependenciesFile(
            tempDir,
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "added_plugin",
                    "path": "/tmp/added_plugin",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent()
        )
        val secondProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        assertEquals(
            listOf("added_plugin"),
            NativePluginLoader.getPlugins(secondProject.providers, secondProject.objects, tempDir.toFile()).map { it.name }
        )

        writeDependenciesFile(
            tempDir,
            """
            {
              "plugins": {
                "android": [
                  {
                    "name": "replaced_plugin",
                    "path": "/tmp/replaced_plugin",
                    "dependencies": [],
                    "native_build": true,
                    "dev_dependency": false
                  }
                ]
              }
            }
            """.trimIndent()
        )
        val thirdProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        assertEquals(
            listOf("replaced_plugin"),
            NativePluginLoader.getPlugins(thirdProject.providers, thirdProject.objects, tempDir.toFile()).map { it.name }
        )

        assertTrue(File(tempDir.toFile(), NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE).delete())
        val fourthProject = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        assertEquals(
            emptyList(),
            NativePluginLoader.getPlugins(fourthProject.providers, fourthProject.objects, tempDir.toFile())
        )
    }

    @Test
    fun `parsePlugins throws SerializationException on malformed JSON`() {
        assertThrows<SerializationException> { NativePluginLoader.parsePlugins("") }
        assertThrows<SerializationException> { NativePluginLoader.parsePlugins("{not json") }
        assertThrows<SerializationException> { NativePluginLoader.parsePlugins("""{"plugins": {},}""") }
    }

    @Test
    fun `parsePlugins rejects invalid top-level and plugins schema`() {
        val invalidRoots = listOf("[]", "\"text\"", "null", "42")
        invalidRoots.forEach { json ->
            val error = assertThrows<IllegalStateException> { NativePluginLoader.parsePlugins(json) }
            assertContains(error.message.orEmpty(), "Parsed JSON is not a Map")
        }

        val invalidPlugins = listOf("{}", """{"plugins": null}""", """{"plugins": []}""")
        invalidPlugins.forEach { json ->
            val error = assertThrows<IllegalStateException> { NativePluginLoader.parsePlugins(json) }
            assertContains(error.message.orEmpty(), "Metadata 'plugins' is not a Map")
        }

        val invalidAndroid =
            assertThrows<IllegalStateException> {
                NativePluginLoader.parsePlugins("""{"plugins": {"android": {}}}""")
            }
        assertContains(invalidAndroid.message.orEmpty(), "Metadata 'plugins.android' is not a List")
    }

    @Test
    fun `parsePlugins rejects invalid android plugin fields including stringified and non-lowercase booleans`() {
        val cases =
            listOf(
                """"not_an_object"""" to "androidPlugin is not a Map",
                """{"path": "/p", "dependencies": [], "dev_dependency": false}""" to "androidPlugin 'name' is not a String",
                """{"name": null, "path": "/p", "dependencies": [], "dev_dependency": false}""" to "androidPlugin 'name' is not a String",
                """{"name": 123, "path": "/p", "dependencies": [], "dev_dependency": false}""" to "androidPlugin 'name' is not a String",
                """{"name": "a", "dependencies": [], "dev_dependency": false}""" to "androidPlugin 'path' is not a String",
                """{"name": "a", "path": true, "dependencies": [], "dev_dependency": false}""" to "androidPlugin 'path' is not a String",
                """{"name": "a", "path": "/p", "dev_dependency": false}""" to "androidPlugin 'dependencies' is not a List",
                """{"name": "a", "path": "/p", "dependencies": null, "dev_dependency": false}""" to
                    "androidPlugin 'dependencies' is not a List",
                """{"name": "a", "path": "/p", "dependencies": [123], "dev_dependency": false}""" to
                    "androidPlugin 'dependencies' entry is not a String",
                """{"name": "a", "path": "/p", "dependencies": []}""" to "androidPlugin 'dev_dependency' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": "true"}""" to
                    "androidPlugin 'dev_dependency' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": True}""" to
                    "androidPlugin 'dev_dependency' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": null}""" to
                    "androidPlugin 'dev_dependency' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": false, "native_build": "false"}""" to
                    "androidPlugin 'native_build' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": false, "native_build": FALSE}""" to
                    "androidPlugin 'native_build' is not a Boolean",
                """{"name": "a", "path": "/p", "dependencies": [], "dev_dependency": false, "native_build": 0}""" to
                    "androidPlugin 'native_build' is not a Boolean",
                """{"path": "/p", "dependencies": [], "dev_dependency": false, "native_build": false}""" to
                    "androidPlugin 'name' is not a String"
            )

        cases.forEach { (entryJson, expectedMessage) ->
            val error =
                assertThrows<IllegalStateException>("Expected failure for entry: $entryJson") {
                    NativePluginLoader.parsePlugins("""{"plugins": {"android": [$entryJson]}}""")
                }
            assertContains(error.message.orEmpty(), expectedMessage)
        }
    }

    @Test
    fun `compiled plugin loader bytecode uses no reflection bridge or script path`() {
        val mainClassesDir =
            File(
                NativePluginLoader::class.java
                    .protectionDomain
                    .codeSource
                    .location
                    .toURI()
            )
        assertTrue(mainClassesDir.isDirectory, "Main classes directory missing: ${mainClassesDir.absolutePath}")

        val bridgeClass = File(mainClassesDir, "com/flutter/gradle/NativePluginLoaderReflectionBridge.class")
        assertFalse(bridgeClass.exists(), "NativePluginLoaderReflectionBridge.class should be removed")

        val loaderAndCallerClasses =
            listOf(
                File(mainClassesDir, "com/flutter/gradle/NativePluginLoader.class"),
                File(mainClassesDir, "com/flutter/gradle/AndroidPluginMetadata.class"),
                File(mainClassesDir, "com/flutter/gradle/FlutterAppPluginLoaderPlugin.class"),
                File(mainClassesDir, "com/flutter/gradle/plugins/PluginHandler.class"),
                File(mainClassesDir, "com/flutter/gradle/plugins/PluginHandler\$Companion.class")
            )
        val forbiddenTokens =
            listOf(
                "kotlin/reflect/",
                "java/lang/reflect/",
                "native_plugin_loader.gradle.kts",
                "NativePluginLoaderReflectionBridge",
                "getExtraProperties"
            )
        loaderAndCallerClasses.forEach { classFile ->
            assertTrue(classFile.exists(), "Expected compiled class: ${classFile.absolutePath}")
            val text = classFile.readBytes().toString(StandardCharsets.ISO_8859_1)
            forbiddenTokens.forEach { token ->
                assertFalse(
                    text.contains(token),
                    "${classFile.name} must not reference '$token'"
                )
            }
        }

        val scriptOrBridgeOffenders =
            mainClassesDir
                .walkTopDown()
                .filter { it.isFile && it.extension == "class" }
                .filter { classFile ->
                    val text = classFile.readBytes().toString(StandardCharsets.ISO_8859_1)
                    text.contains("native_plugin_loader.gradle.kts") ||
                        text.contains("NativePluginLoaderReflectionBridge")
                }.map { it.relativeTo(mainClassesDir).path }
                .toList()
        assertEquals(
            emptyList(),
            scriptOrBridgeOffenders,
            "No compiled main class should reference native_plugin_loader.gradle.kts or NativePluginLoaderReflectionBridge"
        )
    }

    private fun writeDependenciesFile(
        dir: Path,
        content: String
    ) {
        File(dir.toFile(), NativePluginLoader.FLUTTER_PLUGINS_DEPENDENCIES_FILE)
            .writeText(content, StandardCharsets.UTF_8)
    }
}
