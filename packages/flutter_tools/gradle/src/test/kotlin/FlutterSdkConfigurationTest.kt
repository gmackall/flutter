// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import io.mockk.every
import io.mockk.mockk
import io.mockk.spyk
import io.mockk.unmockkAll
import io.mockk.verify
import org.gradle.api.GradleException
import org.gradle.api.Project
import org.gradle.api.file.RegularFile
import org.gradle.api.initialization.Settings
import org.gradle.api.provider.ProviderFactory
import org.gradle.testfixtures.ProjectBuilder
import org.jetbrains.kotlin.gradle.plugin.extraProperties
import org.junit.jupiter.api.AfterEach
import org.junit.jupiter.api.assertThrows
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.net.URI
import java.nio.charset.StandardCharsets
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class FlutterSdkConfigurationTest {
    @AfterEach
    fun tearDown() {
        unmockkAll()
    }

    @Test
    fun `from resolves hosted SDK metadata and respects FLUTTER_STORAGE_BASE_URL and engine realm`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createFakeSdk(tempDir, "sdk", stamp = "abc123\n", realm = "flutter_infra_release\n")
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(sdkDir.absolutePath)}\nflutter.versionCode=17\nflutter.versionName=2.4.0\n",
            StandardCharsets.UTF_8
        )
        val project = createProjectSpy(androidDir, env = mapOf("FLUTTER_STORAGE_BASE_URL" to "https://my.proxy"))

        val config = FlutterSdkConfiguration.from(project, isWindows = false)

        assertEquals(sdkDir, config.flutterRoot)
        assertEquals(File(sdkDir, "bin/flutter"), config.flutterExecutable)
        assertEquals("1.0.0-abc123", config.engineVersion)
        assertEquals("flutter_infra_release", config.engineRealm)
        assertEquals(
            URI("https://my.proxy/flutter_infra_release/download.flutter.io"),
            config.engineRepositoryUri
        )
        assertNull(config.localEngine)
        assertEquals("17", config.versionCode)
        assertEquals("2.4.0", config.versionName)
        val providers = project.providers
        verify(exactly = 0) { providers.environmentVariable("FLUTTER_ROOT") }
    }

    @Test
    fun `from uses default Maven host and omits realm segment when engine realm is empty`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createFakeSdk(tempDir, "sdk", stamp = "deadbeef", realm = "   \n")
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(sdkDir.absolutePath)}\n",
            StandardCharsets.UTF_8
        )
        val project = createProjectSpy(androidDir)

        val config = FlutterSdkConfiguration.from(project, isWindows = true)

        assertEquals(File(sdkDir, "bin/flutter.bat"), config.flutterExecutable)
        assertEquals("", config.engineRealm)
        assertEquals(URI("https://storage.googleapis.com/download.flutter.io"), config.engineRepositoryUri)
        assertEquals("1", config.versionCode)
        assertEquals("1.0", config.versionName)
    }

    @Test
    fun `from enforces flutter sdk precedence extra property over gradleProperty over local properties over FLUTTER_ROOT`(
        @TempDir tempDir: Path
    ) {
        val extraSdk = createFakeSdk(tempDir, "extra-sdk")
        val gradleSdk = createFakeSdk(tempDir, "gradle-sdk")
        val localSdk = createFakeSdk(tempDir, "local-sdk-caf\u00e9")
        val envSdk = createFakeSdk(tempDir, "env-sdk")

        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(localSdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )

        val withExtra =
            createProjectSpy(
                androidDir,
                gradleProperties = mapOf("flutter.sdk" to gradleSdk.absolutePath),
                env = mapOf("FLUTTER_ROOT" to envSdk.absolutePath)
            ).also {
                it.extensions.extraProperties.set("flutter.sdk", extraSdk.absolutePath)
            }
        assertEquals(extraSdk, FlutterSdkConfiguration.from(withExtra).flutterRoot)

        val withGradleProp =
            createProjectSpy(
                androidDir,
                gradleProperties = mapOf("flutter.sdk" to gradleSdk.absolutePath),
                env = mapOf("FLUTTER_ROOT" to envSdk.absolutePath)
            )
        assertEquals(gradleSdk, FlutterSdkConfiguration.from(withGradleProp).flutterRoot)

        val withLocalProps = createProjectSpy(androidDir, env = mapOf("FLUTTER_ROOT" to envSdk.absolutePath))
        assertEquals(localSdk, FlutterSdkConfiguration.from(withLocalProps).flutterRoot)

        val emptyAndroidDir = tempDir.resolve("empty-android").toFile().apply { mkdirs() }
        val withEnvOnly = createProjectSpy(emptyAndroidDir, env = mapOf("FLUTTER_ROOT" to envSdk.absolutePath))
        assertEquals(envSdk, FlutterSdkConfiguration.from(withEnvOnly).flutterRoot)
    }

    @Test
    fun `from inherits flutter sdk from rootProject extraProperties and prefers it over local properties`(
        @TempDir tempDir: Path
    ) {
        val inheritedSdk = createFakeSdk(tempDir, "inherited-sdk")
        val localSdk = createFakeSdk(tempDir, "local-sdk")

        val emptyAndroidDir = tempDir.resolve("empty-android").toFile().apply { mkdirs() }
        val withoutLocalProps =
            createProjectSpy(emptyAndroidDir).also {
                it.rootProject.extensions.extraProperties
                    .set("flutter.sdk", inheritedSdk.absolutePath)
            }
        assertEquals(inheritedSdk, FlutterSdkConfiguration.from(withoutLocalProps).flutterRoot)

        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(localSdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )
        val withLocalProps =
            createProjectSpy(androidDir).also {
                it.rootProject.extensions.extraProperties
                    .set("flutter.sdk", inheritedSdk.absolutePath)
            }
        assertEquals(inheritedSdk, FlutterSdkConfiguration.from(withLocalProps).flutterRoot)
    }

    @Test
    fun `from throws GradleException when Flutter SDK is missing or not a directory`(
        @TempDir tempDir: Path
    ) {
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        val missingProject = createProjectSpy(androidDir)
        val missingError = assertThrows<GradleException> { FlutterSdkConfiguration.from(missingProject) }
        assertContains(missingError.message!!, "Flutter SDK not found")

        val notADir = tempDir.resolve("not-a-dir").toFile().apply { writeText("file") }
        val invalidProject =
            createProjectSpy(androidDir, gradleProperties = mapOf("flutter.sdk" to notADir.absolutePath))
        val invalidError = assertThrows<GradleException> { FlutterSdkConfiguration.from(invalidProject) }
        assertEquals("flutter.sdk must point to the Flutter SDK directory", invalidError.message)
    }

    @Test
    fun `from throws GradleException when required engine metadata file is missing for hosted engine`(
        @TempDir tempDir: Path
    ) {
        val sdkWithoutStamp =
            tempDir.resolve("sdk-no-stamp").toFile().apply {
                File(this, "bin/cache").mkdirs()
                File(this, "bin/cache/engine.realm").writeText("")
            }
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        val noStampProject =
            createProjectSpy(androidDir, gradleProperties = mapOf("flutter.sdk" to sdkWithoutStamp.absolutePath))
        val stampError = assertThrows<GradleException> { FlutterSdkConfiguration.from(noStampProject) }
        assertContains(stampError.message!!, "engine.stamp")

        val sdkWithoutRealm =
            tempDir.resolve("sdk-no-realm").toFile().apply {
                File(this, "bin/cache").mkdirs()
                File(this, "bin/cache/engine.stamp").writeText("abc")
            }
        val noRealmProject =
            createProjectSpy(androidDir, gradleProperties = mapOf("flutter.sdk" to sdkWithoutRealm.absolutePath))
        val realmError = assertThrows<GradleException> { FlutterSdkConfiguration.from(noRealmProject) }
        assertContains(realmError.message!!, "engine.realm")
    }

    @Test
    fun `from resolves local engine configuration without reading engine stamp or realm`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk-empty-cache").toFile().apply { mkdirs() }
        val localRepo = tempDir.resolve("repo with spaces").toFile().apply { mkdirs() }
        val engineSrc = tempDir.resolve("engine/src").toFile()
        val engineOut = File(engineSrc, "out/android_debug_unopt").apply { mkdirs() }
        val engineHostOut = File(engineSrc, "out/host_debug_unopt").apply { mkdirs() }
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }

        val project =
            createProjectSpy(
                androidDir,
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to sdkDir.absolutePath,
                        "local-engine-repo" to localRepo.absolutePath,
                        "local-engine-out" to engineOut.absolutePath,
                        "local-engine-host-out" to engineHostOut.absolutePath
                    )
            ).also {
                it.extensions.extraProperties.set("local-engine-repo", localRepo.absolutePath)
            }

        val config = FlutterSdkConfiguration.from(project)

        assertEquals("+", config.engineVersion)
        assertEquals("", config.engineRealm)
        assertEquals(localRepo.toURI(), config.engineRepositoryUri)
        val localEngine = assertNotNull(config.localEngine)
        assertEquals(localRepo.absolutePath, localEngine.repository)
        assertEquals("android_debug_unopt", localEngine.engine)
        assertEquals("host_debug_unopt", localEngine.engineHost)
        assertEquals(engineSrc.absolutePath, localEngine.engineSrcPath)
        val providers = project.providers
        verify(exactly = 0) { providers.environmentVariable("FLUTTER_STORAGE_BASE_URL") }
    }

    @Test
    fun `from resolves relative local-engine-repo against settingsDirectory rather than projectDir`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        val workspaceDir = tempDir.resolve("workspace").toFile().apply { mkdirs() }
        val androidDir = File(workspaceDir, "android").apply { mkdirs() }
        val appDir = File(androidDir, "app").apply { mkdirs() }
        val expectedRepo = File(workspaceDir, "local_repo").apply { mkdirs() }
        val engineSrc = tempDir.resolve("engine/src").toFile()
        val engineOut = File(engineSrc, "out/android_debug_unopt").apply { mkdirs() }
        val engineHostOut = File(engineSrc, "out/host_debug_unopt").apply { mkdirs() }

        val project =
            createProjectSpy(
                settingsDir = androidDir,
                projectDir = appDir,
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to sdkDir.absolutePath,
                        "local-engine-repo" to "../local_repo",
                        "local-engine-out" to engineOut.absolutePath,
                        "local-engine-host-out" to engineHostOut.absolutePath
                    )
            ).also {
                it.extensions.extraProperties.set("local-engine-repo", "../local_repo")
            }

        val config = FlutterSdkConfiguration.from(project)

        assertEquals(
            FlutterEngineRepository.normalizeRepositoryUri(expectedRepo.toURI()),
            FlutterEngineRepository.normalizeRepositoryUri(config.engineRepositoryUri)
        )
    }

    @Test
    fun `from validates local-engine-out and local-engine-host-out when local-engine-repo is set`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        val localRepo = tempDir.resolve("repo").toFile().apply { mkdirs() }
        val engineOut = tempDir.resolve("src/out/android_debug").toFile().apply { mkdirs() }
        val missingDir = tempDir.resolve("does-not-exist").toFile()
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }

        val missingOutProject =
            createProjectSpy(
                androidDir,
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to sdkDir.absolutePath,
                        "local-engine-repo" to localRepo.absolutePath
                    )
            ).also { it.extensions.extraProperties.set("local-engine-repo", localRepo.absolutePath) }
        assertContains(
            assertThrows<GradleException> { FlutterSdkConfiguration.from(missingOutProject) }.message!!,
            "local-engine-out"
        )

        val invalidOutProject =
            createProjectSpy(
                androidDir,
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to sdkDir.absolutePath,
                        "local-engine-repo" to localRepo.absolutePath,
                        "local-engine-out" to missingDir.absolutePath
                    )
            ).also { it.extensions.extraProperties.set("local-engine-repo", localRepo.absolutePath) }
        assertEquals(
            "local-engine-out must point to a local engine build",
            assertThrows<GradleException> { FlutterSdkConfiguration.from(invalidOutProject) }.message
        )

        val invalidHostOutProject =
            createProjectSpy(
                androidDir,
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to sdkDir.absolutePath,
                        "local-engine-repo" to localRepo.absolutePath,
                        "local-engine-out" to engineOut.absolutePath,
                        "local-engine-host-out" to missingDir.absolutePath
                    )
            ).also { it.extensions.extraProperties.set("local-engine-repo", localRepo.absolutePath) }
        assertEquals(
            "local-engine-host-out must point to a local engine host build",
            assertThrows<GradleException> { FlutterSdkConfiguration.from(invalidHostOutProject) }.message
        )
    }

    @Test
    fun `from reads local properties once when parent matches settings directory`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createFakeSdk(tempDir, "sdk")
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        val localPropsFile = File(androidDir, "local.properties")
        localPropsFile.writeText(
            "flutter.sdk=${escapePropertiesPath(sdkDir.absolutePath)}\nflutter.versionCode=9\n",
            StandardCharsets.UTF_8
        )
        val project = createProjectSpy(androidDir)

        val config = FlutterSdkConfiguration.from(project)

        assertEquals(sdkDir, config.flutterRoot)
        assertEquals("9", config.versionCode)
        val providers = project.providers
        verify(exactly = 1) {
            providers.fileContents(match<RegularFile> { it.asFile == localPropsFile.absoluteFile })
        }
    }

    @Test
    fun `from keeps parent and settings local properties distinct when they refer to different files`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createFakeSdk(tempDir, "module-sdk")
        val hostDir = tempDir.resolve("host-android").toFile().apply { mkdirs() }
        val moduleAndroidDir = tempDir.resolve("my-module/.android").toFile().apply { mkdirs() }
        val moduleFlutterDir = File(moduleAndroidDir, "Flutter").apply { mkdirs() }
        File(moduleAndroidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(sdkDir.absolutePath)}\nflutter.versionCode=99\nflutter.versionName=9.9.9\n",
            StandardCharsets.UTF_8
        )
        File(hostDir, "local.properties").writeText(
            "flutter.versionCode=5\nflutter.versionName=1.2.3\n"
        )

        val project = createProjectSpy(settingsDir = hostDir, projectDir = moduleFlutterDir, name = "flutter")
        val config = FlutterSdkConfiguration.from(project)

        assertEquals(sdkDir, config.flutterRoot)
        assertEquals("5", config.versionCode)
        assertEquals("1.2.3", config.versionName)
    }

    @Test
    fun `resolveRepositoryUri keeps URI schemes and resolves relative or single-letter-prefixed paths as files`(
        @TempDir tempDir: Path
    ) {
        val baseDir = tempDir.toFile()
        assertEquals(
            URI("https://example.com/download.flutter.io"),
            FlutterSdkConfiguration.resolveRepositoryUri("https://example.com/download.flutter.io", baseDir)
        )
        assertEquals(
            File(baseDir, "local/repo").toURI(),
            FlutterSdkConfiguration.resolveRepositoryUri("local/repo", baseDir)
        )
        val windowsLike = FlutterSdkConfiguration.resolveRepositoryUri("C:\\flutter\\repo", baseDir)
        assertEquals("file", windowsLike.scheme)
        assertTrue(windowsLike.toString().contains("C:"))
    }

    @Test
    fun `from and resolveFlutterSdkPath resolve relative flutter sdk consistently across settings and project`(
        @TempDir tempDir: Path
    ) {
        val workspaceDir = tempDir.resolve("workspace").toFile().apply { mkdirs() }
        val settingsSdk = createFakeSdk(workspaceDir.toPath(), "sdk")
        val fallbackSdk = createFakeSdk(workspaceDir.toPath(), "fallback-sdk")
        val androidDir = File(workspaceDir, "android").apply { mkdirs() }
        val appDir = File(androidDir, "app").apply { mkdirs() }
        File(androidDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(fallbackSdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )

        // Settings-relative `-Pflutter.sdk=../sdk` resolves identically in settings and `:app`.
        val settingsRealProject = ProjectBuilder.builder().withProjectDir(androidDir).build()
        val settings =
            createMockSettings(
                androidDir,
                settingsRealProject,
                gradleProperties = mapOf("flutter.sdk" to "../sdk")
            )
        val settingsRaw = FlutterSdkConfiguration.resolveFlutterSdkPath(settings)
        assertEquals(
            settingsSdk,
            FlutterSdkConfiguration.resolveFile(androidDir, settingsRaw).absoluteFile.normalize()
        )
        val appProject =
            createProjectSpy(
                settingsDir = androidDir,
                projectDir = appDir,
                gradleProperties = mapOf("flutter.sdk" to "../sdk")
            ).also {
                // Mirror Gradle's `ProjectPropertySettingBuildLoader`, which also mirrors `-P`
                // properties into `project.extensions.extraProperties`.
                it.extensions.extraProperties.set("flutter.sdk", "../sdk")
            }
        assertEquals(settingsSdk, FlutterSdkConfiguration.from(appProject).flutterRoot)

        // Legacy app-relative `-Pflutter.sdk=../../sdk` falls back to local.properties in settings
        // when absent under settingsDir, and resolves against `:app`'s projectDir in project phase.
        val legacySettings =
            createMockSettings(
                androidDir,
                settingsRealProject,
                gradleProperties = mapOf("flutter.sdk" to "../../sdk")
            )
        val legacySettingsRaw = FlutterSdkConfiguration.resolveFlutterSdkPath(legacySettings)
        assertEquals(
            fallbackSdk,
            FlutterSdkConfiguration.resolveFile(androidDir, legacySettingsRaw).absoluteFile.normalize()
        )
        val legacyAppProject =
            createProjectSpy(
                settingsDir = androidDir,
                projectDir = appDir,
                gradleProperties = mapOf("flutter.sdk" to "../../sdk")
            )
        assertEquals(settingsSdk, FlutterSdkConfiguration.from(legacyAppProject).flutterRoot)

        // Module-local `local.properties` relative paths resolve against that file's parent dir.
        val moduleAndroidDir = File(workspaceDir, "my-module/.android").apply { mkdirs() }
        val moduleFlutterDir = File(moduleAndroidDir, "Flutter").apply { mkdirs() }
        val hostDir = File(workspaceDir, "host-android").apply { mkdirs() }
        File(moduleAndroidDir, "local.properties").writeText("flutter.sdk=../../sdk\n", StandardCharsets.UTF_8)
        val moduleProject = createProjectSpy(settingsDir = hostDir, projectDir = moduleFlutterDir, name = "flutter")
        assertEquals(settingsSdk, FlutterSdkConfiguration.from(moduleProject).flutterRoot)
    }

    @Test
    fun `from and resolveRepositoryUri trim whitespace and reject empty or blank local-engine-repo`(
        @TempDir tempDir: Path
    ) {
        val baseDir = tempDir.toFile()
        assertEquals(
            URI("https://example.com/download.flutter.io"),
            FlutterSdkConfiguration.resolveRepositoryUri(" \thttps://example.com/download.flutter.io\n ", baseDir)
        )
        assertEquals(
            File(baseDir, "local/repo").toURI(),
            FlutterSdkConfiguration.resolveRepositoryUri("  local/repo  ", baseDir)
        )
        val trimmedRepo = tempDir.resolve("trimmed-repo").toFile().apply { mkdirs() }
        val engineOut = tempDir.resolve("trim-src/out/android_debug").toFile().apply { mkdirs() }
        val engineHostOut = tempDir.resolve("trim-src/out/host_debug").toFile().apply { mkdirs() }
        val trimProject =
            createProjectSpy(
                tempDir.resolve("trim-android").toFile().apply { mkdirs() },
                gradleProperties =
                    mapOf(
                        "flutter.sdk" to
                            tempDir
                                .resolve("trim-sdk")
                                .toFile()
                                .apply { mkdirs() }
                                .absolutePath,
                        "local-engine-repo" to "  ${trimmedRepo.absolutePath}  ",
                        "local-engine-out" to engineOut.absolutePath,
                        "local-engine-host-out" to engineHostOut.absolutePath
                    )
            ).also {
                it.extensions.extraProperties.set("local-engine-repo", "  ${trimmedRepo.absolutePath}  ")
            }
        assertEquals(trimmedRepo.absolutePath, FlutterSdkConfiguration.from(trimProject).localEngine?.repository)
        assertThrows<IllegalArgumentException> { FlutterSdkConfiguration.resolveRepositoryUri("", baseDir) }
        assertThrows<IllegalArgumentException> { FlutterSdkConfiguration.resolveRepositoryUri("   ", baseDir) }
        assertThrows<IllegalArgumentException> { FlutterSdkConfiguration.resolveRepositoryUri("\u2003\t", baseDir) }

        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        val androidDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        listOf("", "   ").forEach { blankRepo ->
            val project =
                createProjectSpy(
                    androidDir,
                    gradleProperties =
                        mapOf(
                            "flutter.sdk" to sdkDir.absolutePath,
                            "local-engine-repo" to blankRepo
                        )
                ).also {
                    it.extensions.extraProperties.set("local-engine-repo", blankRepo)
                }
            val error = assertThrows<IllegalArgumentException> { FlutterSdkConfiguration.from(project) }
            assertContains(error.message!!, "Cannot convert")
        }
    }

    @Test
    fun `resolveFlutterSdkPath for settings honors precedence, decodes UTF-8, and caches extra property`(
        @TempDir tempDir: Path
    ) {
        val rootDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        val realProject = ProjectBuilder.builder().withProjectDir(rootDir).build()
        val utf8Sdk = tempDir.resolve("sdk-caf\u00e9").toFile().apply { mkdirs() }
        File(rootDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(utf8Sdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )

        val settingsWithExisting = createMockSettings(rootDir, realProject)
        settingsWithExisting.extraProperties.set("flutterSdkPath", "/preset/sdk")
        assertEquals("/preset/sdk", FlutterSdkConfiguration.resolveFlutterSdkPath(settingsWithExisting))

        val settingsWithGradleProp =
            createMockSettings(rootDir, realProject, gradleProperties = mapOf("flutter.sdk" to "/prop/sdk"))
        assertEquals("/prop/sdk", FlutterSdkConfiguration.resolveFlutterSdkPath(settingsWithGradleProp))
        assertEquals("/prop/sdk", settingsWithGradleProp.extraProperties.get("flutterSdkPath"))

        val settingsWithLocalProps = createMockSettings(rootDir, realProject)
        assertEquals(utf8Sdk.absolutePath, FlutterSdkConfiguration.resolveFlutterSdkPath(settingsWithLocalProps))
        assertEquals(utf8Sdk.absolutePath, settingsWithLocalProps.extraProperties.get("flutterSdkPath"))

        val emptyRootDir = tempDir.resolve("empty").toFile().apply { mkdirs() }
        val emptyRealProject = ProjectBuilder.builder().withProjectDir(emptyRootDir).build()
        val settingsWithEnv =
            createMockSettings(emptyRootDir, emptyRealProject, env = mapOf("FLUTTER_ROOT" to "/env/sdk"))
        assertEquals("/env/sdk", FlutterSdkConfiguration.resolveFlutterSdkPath(settingsWithEnv))

        val settingsMissing = createMockSettings(emptyRootDir, emptyRealProject)
        assertContains(
            assertThrows<GradleException> { FlutterSdkConfiguration.resolveFlutterSdkPath(settingsMissing) }.message!!,
            "Flutter SDK not found"
        )
    }

    @Test
    fun `resolveFlutterSdkPath reads local properties from settingsDir when rootProject projectDir differs`(
        @TempDir tempDir: Path
    ) {
        val settingsDir = tempDir.resolve("android").toFile().apply { mkdirs() }
        val customRootDir = File(settingsDir, "custom_root").apply { mkdirs() }
        val settingsSdk = tempDir.resolve("settings-sdk").toFile().apply { mkdirs() }
        val customRootSdk = tempDir.resolve("custom-root-sdk").toFile().apply { mkdirs() }
        File(settingsDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(settingsSdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )
        File(customRootDir, "local.properties").writeText(
            "flutter.sdk=${escapePropertiesPath(customRootSdk.absolutePath)}\n",
            StandardCharsets.UTF_8
        )
        val realProject = ProjectBuilder.builder().withProjectDir(settingsDir).build()
        val settings = createMockSettings(settingsDir, realProject, projectRootDir = customRootDir)

        assertEquals(settingsSdk.absolutePath, FlutterSdkConfiguration.resolveFlutterSdkPath(settings))
    }

    private fun escapePropertiesPath(path: String): String = path.replace("\\", "\\\\")

    private fun createFakeSdk(
        tempDir: Path,
        name: String,
        stamp: String = "0123456789abcdef",
        realm: String = ""
    ): File =
        tempDir.resolve(name).toFile().apply {
            File(this, "bin/cache").mkdirs()
            File(this, "bin/cache/engine.stamp").writeText(stamp, StandardCharsets.UTF_8)
            File(this, "bin/cache/engine.realm").writeText(realm, StandardCharsets.UTF_8)
        }

    private fun createProjectSpy(
        settingsDir: File,
        projectDir: File = File(settingsDir, "app").apply { mkdirs() },
        name: String = "app",
        gradleProperties: Map<String, String> = emptyMap(),
        env: Map<String, String> = emptyMap()
    ): Project {
        val rootProject = ProjectBuilder.builder().withProjectDir(settingsDir).build()
        val realProject =
            ProjectBuilder
                .builder()
                .withName(name)
                .withProjectDir(projectDir)
                .withParent(rootProject)
                .build()
        val providers = createMockProviders(realProject, gradleProperties, env)
        val projectSpy = spyk(realProject)
        every { projectSpy.providers } returns providers
        return projectSpy
    }

    private fun createMockProviders(
        realProject: Project,
        gradleProperties: Map<String, String>,
        env: Map<String, String>
    ): ProviderFactory =
        mockk {
            every { fileContents(any<RegularFile>()) } answers {
                realProject.providers.fileContents(firstArg<RegularFile>())
            }
            every { environmentVariable(any<String>()) } answers {
                val key = firstArg<String>()
                realProject.objects.property(String::class.java).apply { set(env[key]) }
            }
            every { gradleProperty(any<String>()) } answers {
                val key = firstArg<String>()
                realProject.objects.property(String::class.java).apply { set(gradleProperties[key]) }
            }
        }

    private fun createMockSettings(
        settingsDir: File,
        realProject: Project,
        gradleProperties: Map<String, String> = emptyMap(),
        env: Map<String, String> = emptyMap(),
        projectRootDir: File = settingsDir
    ): Settings {
        val extraHolder =
            ProjectBuilder
                .builder()
                .withProjectDir(settingsDir)
                .build()
                .extensions.extraProperties
        return mockk(relaxed = true) {
            every { this@mockk.settingsDir } returns settingsDir
            every { rootProject.projectDir } returns projectRootDir
            every { layout.settingsDirectory } returns realProject.layout.projectDirectory
            every { providers } returns createMockProviders(realProject, gradleProperties, env)
            every { extensions.extraProperties } returns extraHolder
        }
    }
}
