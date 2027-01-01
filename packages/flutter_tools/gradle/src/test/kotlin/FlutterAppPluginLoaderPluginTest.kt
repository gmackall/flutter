// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import io.mockk.every
import io.mockk.mockk
import io.mockk.mockkObject
import io.mockk.slot
import io.mockk.unmockkAll
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.artifacts.repositories.MavenArtifactRepository
import org.gradle.api.file.RegularFile
import org.gradle.api.initialization.ProjectDescriptor
import org.gradle.api.initialization.Settings
import org.gradle.api.initialization.resolve.RepositoriesMode
import org.gradle.api.plugins.ObjectConfigurationAction
import org.gradle.api.provider.ProviderFactory
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.AfterEach
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.net.URI
import java.nio.charset.StandardCharsets
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertEquals

class FlutterAppPluginLoaderPluginTest {
    @AfterEach
    fun tearDown() {
        unmockkAll()
    }

    @Test
    fun `apply resolves SDK path, includes Android plugins, and configures settings repository on settingsEvaluated`(
        @TempDir tempDir: Path
    ) {
        val projectRoot = tempDir.resolve("my_app").toFile().apply { mkdirs() }
        val androidDir = File(projectRoot, "android").apply { mkdirs() }
        val sdkDir =
            tempDir.resolve("flutter-sdk").toFile().apply {
                File(this, "bin/cache").mkdirs()
                File(this, "bin/cache/engine.realm").writeText("custom_realm\n", StandardCharsets.UTF_8)
            }
        val pluginRoot = tempDir.resolve("sample_plugin").toFile()
        val pluginAndroidDir = File(pluginRoot, "android").apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${sdkDir.absolutePath.replace("\\", "\\\\")}\n",
            StandardCharsets.UTF_8
        )

        val realProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val modeProperty =
            realProject.objects.property(RepositoriesMode::class.java).apply {
                set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
            }
        val settingsExtra =
            ProjectBuilder
                .builder()
                .withProjectDir(androidDir)
                .build()
                .extensions.extraProperties
        val gradleExtra = realProject.gradle.extensions.extraProperties
        val providers =
            mockk<ProviderFactory> {
                every { fileContents(any<RegularFile>()) } answers {
                    realProject.providers.fileContents(firstArg<RegularFile>())
                }
                every { environmentVariable(FlutterPluginConstants.FLUTTER_STORAGE_BASE_URL) } returns
                    realProject.provider { "https://mirror.example" }
                every { environmentVariable(FlutterSdkConfiguration.ENV_FLUTTER_ROOT) } returns
                    realProject.objects.property(String::class.java)
                every { gradleProperty(any<String>()) } returns
                    realProject.objects.property(String::class.java)
            }
        val settingsEvaluatedSlot = slot<Action<in Settings>>()
        val pluginDescriptor = mockk<ProjectDescriptor>(relaxed = true)
        val settings =
            mockk<Settings>(relaxed = true) {
                every { settingsDir } returns androidDir
                every { rootProject.projectDir } returns androidDir
                every { layout.settingsDirectory } returns realProject.layout.projectDirectory
                every { this@mockk.providers } returns providers
                every { extensions.extraProperties } returns settingsExtra
                every { dependencyResolutionManagement.repositoriesMode } returns modeProperty
                every { dependencyResolutionManagement.repositories } returns realProject.repositories
                every { gradle.extensions.extraProperties } returns gradleExtra
                every { gradle.settingsEvaluated(capture(settingsEvaluatedSlot)) } returns Unit
                every { project(":sample_plugin") } returns pluginDescriptor
            }

        mockkObject(NativePluginLoaderReflectionBridge)
        every { NativePluginLoaderReflectionBridge.getPlugins(settingsExtra, projectRoot) } returns
            listOf(mapOf("name" to "sample_plugin", "path" to pluginRoot.absolutePath))

        FlutterAppPluginLoaderPlugin().apply(settings)

        assertEquals(sdkDir.absolutePath, settingsExtra.get("flutterSdkPath"))
        verify { settings.include(":sample_plugin") }
        verify { pluginDescriptor.projectDir = pluginAndroidDir }

        // User adds google()/mavenCentral() after the plugins {} block in settings.gradle.kts.
        realProject.repositories.mavenCentral()
        settingsEvaluatedSlot.captured.execute(settings)

        val mavenUrls = realProject.repositories.filterIsInstance<MavenArtifactRepository>().map { it.url }
        assertEquals(URI("https://mirror.example/custom_realm/download.flutter.io"), mavenUrls.last())
        assertEquals(RepositoriesMode.FAIL_ON_PROJECT_REPOS.name, gradleExtra.get(FlutterEngineRepository.PROP_REPOSITORIES_MODE))
        assertEquals(
            "https://mirror.example/custom_realm/download.flutter.io",
            gradleExtra.get(FlutterEngineRepository.PROP_SETTINGS_REPOSITORY_URI)
        )
    }

    @Test
    fun `apply configures settings repository from local-engine-repo when provided`(
        @TempDir tempDir: Path
    ) {
        val projectRoot = tempDir.resolve("my_app").toFile().apply { mkdirs() }
        val androidDir = File(projectRoot, "android").apply { mkdirs() }
        val sdkDir = tempDir.resolve("flutter-sdk").toFile().apply { mkdirs() }
        val localRepo = tempDir.resolve("local-repo").toFile().apply { mkdirs() }

        val realProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val modeProperty =
            realProject.objects.property(RepositoriesMode::class.java).apply {
                set(RepositoriesMode.PREFER_SETTINGS)
            }
        val settingsExtra =
            ProjectBuilder
                .builder()
                .withProjectDir(androidDir)
                .build()
                .extensions.extraProperties
        val gradleExtra = realProject.gradle.extensions.extraProperties
        val providers =
            mockk<ProviderFactory> {
                every { fileContents(any<RegularFile>()) } answers {
                    realProject.providers.fileContents(firstArg<RegularFile>())
                }
                every { environmentVariable(any<String>()) } returns
                    realProject.objects.property(String::class.java)
                every { gradleProperty(any<String>()) } returns
                    realProject.objects.property(String::class.java)
                every { gradleProperty(FlutterSdkConfiguration.PROP_FLUTTER_SDK) } returns
                    realProject.provider { sdkDir.absolutePath }
                every { gradleProperty(FlutterSdkConfiguration.PROP_LOCAL_ENGINE_REPO) } returns
                    realProject.provider { localRepo.absolutePath }
            }
        val settingsEvaluatedSlot = slot<Action<in Settings>>()
        val settings =
            mockk<Settings>(relaxed = true) {
                every { settingsDir } returns androidDir
                every { rootProject.projectDir } returns androidDir
                every { layout.settingsDirectory } returns realProject.layout.projectDirectory
                every { this@mockk.providers } returns providers
                every { extensions.extraProperties } returns settingsExtra
                every { dependencyResolutionManagement.repositoriesMode } returns modeProperty
                every { dependencyResolutionManagement.repositories } returns realProject.repositories
                every { gradle.extensions.extraProperties } returns gradleExtra
                every { gradle.settingsEvaluated(capture(settingsEvaluatedSlot)) } returns Unit
            }

        mockkObject(NativePluginLoaderReflectionBridge)
        every { NativePluginLoaderReflectionBridge.getPlugins(settingsExtra, projectRoot) } returns emptyList()

        FlutterAppPluginLoaderPlugin().apply(settings)
        settingsEvaluatedSlot.captured.execute(settings)

        val mavenRepo = realProject.repositories.filterIsInstance<MavenArtifactRepository>().single()
        assertEquals(
            FlutterEngineRepository.normalizeRepositoryUri(localRepo.toURI()),
            FlutterEngineRepository.normalizeRepositoryUri(mavenRepo.url)
        )
    }

    @Test
    fun `apply resolves relative flutter sdk and local-engine-repo against settingsDir when rootProject projectDir differs`(
        @TempDir tempDir: Path
    ) {
        val projectRoot = tempDir.resolve("workspace").toFile().apply { mkdirs() }
        val androidDir = File(projectRoot, "android").apply { mkdirs() }
        val customRootDir = File(androidDir, "custom_root").apply { mkdirs() }
        val sdkDir =
            File(projectRoot, "flutter-sdk").apply {
                File(this, "bin/cache").mkdirs()
            }
        val expectedRepo = File(projectRoot, "local_repo").apply { mkdirs() }

        val realProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val modeProperty =
            realProject.objects.property(RepositoriesMode::class.java).apply {
                set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
            }
        val settingsExtra =
            ProjectBuilder
                .builder()
                .withProjectDir(androidDir)
                .build()
                .extensions.extraProperties
        val gradleExtra = realProject.gradle.extensions.extraProperties
        val providers =
            mockk<ProviderFactory> {
                every { fileContents(any<RegularFile>()) } answers {
                    realProject.providers.fileContents(firstArg<RegularFile>())
                }
                every { environmentVariable(any<String>()) } returns
                    realProject.objects.property(String::class.java)
                every { gradleProperty(any<String>()) } returns
                    realProject.objects.property(String::class.java)
                every { gradleProperty(FlutterSdkConfiguration.PROP_FLUTTER_SDK) } returns
                    realProject.provider { "../flutter-sdk" }
                every { gradleProperty(FlutterSdkConfiguration.PROP_LOCAL_ENGINE_REPO) } returns
                    realProject.provider { "../local_repo" }
            }
        val applyActionSlot = slot<Action<in ObjectConfigurationAction>>()
        val settingsEvaluatedSlot = slot<Action<in Settings>>()
        val settings =
            mockk<Settings>(relaxed = true) {
                every { settingsDir } returns androidDir
                every { rootProject.projectDir } returns customRootDir
                every { layout.settingsDirectory } returns realProject.layout.projectDirectory
                every { this@mockk.providers } returns providers
                every { extensions.extraProperties } returns settingsExtra
                every { dependencyResolutionManagement.repositoriesMode } returns modeProperty
                every { dependencyResolutionManagement.repositories } returns realProject.repositories
                every { gradle.extensions.extraProperties } returns gradleExtra
                every { gradle.settingsEvaluated(capture(settingsEvaluatedSlot)) } returns Unit
                every { apply(capture(applyActionSlot)) } returns Unit
            }

        mockkObject(NativePluginLoaderReflectionBridge)
        every { NativePluginLoaderReflectionBridge.getPlugins(settingsExtra, projectRoot) } returns emptyList()

        FlutterAppPluginLoaderPlugin().apply(settings)
        val applyAction = mockk<ObjectConfigurationAction>(relaxed = true)
        applyActionSlot.captured.execute(applyAction)
        verify {
            applyAction.from(
                match<Path> {
                    it.normalize() ==
                        sdkDir
                            .toPath()
                            .resolve(
                                "packages/flutter_tools/gradle/src/main/scripts/native_plugin_loader.gradle.kts"
                            ).normalize()
                }
            )
        }
        settingsEvaluatedSlot.captured.execute(settings)

        val mavenRepo = realProject.repositories.filterIsInstance<MavenArtifactRepository>().single()
        assertEquals(
            FlutterEngineRepository.normalizeRepositoryUri(expectedRepo.toURI()),
            FlutterEngineRepository.normalizeRepositoryUri(mavenRepo.url)
        )
    }
}
