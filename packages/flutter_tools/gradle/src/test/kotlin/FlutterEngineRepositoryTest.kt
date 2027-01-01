// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import io.mockk.every
import io.mockk.mockk
import io.mockk.spyk
import io.mockk.unmockkAll
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.GradleException
import org.gradle.api.InvalidUserCodeException
import org.gradle.api.IsolatedAction
import org.gradle.api.Project
import org.gradle.api.artifacts.ResolveException
import org.gradle.api.artifacts.dsl.RepositoryHandler
import org.gradle.api.artifacts.repositories.MavenArtifactRepository
import org.gradle.api.initialization.Settings
import org.gradle.api.initialization.resolve.RepositoriesMode
import org.gradle.api.plugins.ExtensionAware
import org.gradle.api.plugins.ExtraPropertiesExtension
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.AfterEach
import org.junit.jupiter.api.assertThrows
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.net.URI
import java.nio.file.Path
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class FlutterEngineRepositoryTest {
    @AfterEach
    fun tearDown() {
        unmockkAll()
    }

    @Test
    fun `configureSettings always registers repository under PREFER_PROJECT and installs one afterProject hook`(
        @TempDir tempDir: Path
    ) {
        val harness = createSettingsHarness(tempDir, RepositoriesMode.PREFER_PROJECT)

        FlutterEngineRepository.configureSettings(harness.settings) { ENGINE_URI }
        FlutterEngineRepository.configureSettings(harness.settings) {
            URI("https://storage.googleapis.com/download.flutter.io/")
        }

        val mavenRepos = harness.repositories.filterIsInstance<MavenArtifactRepository>()
        assertEquals(1, mavenRepos.size)
        assertEquals("maven", mavenRepos.single().name)
        assertEquals(ENGINE_URI, mavenRepos.single().url)
        assertEquals(RepositoriesMode.PREFER_PROJECT.name, harness.extra.get(FlutterEngineRepository.PROP_REPOSITORIES_MODE))
        assertEquals(ENGINE_URI.toString(), harness.extra.get(FlutterEngineRepository.PROP_SETTINGS_REPOSITORY_URI))
        assertEquals(1, harness.afterProjectActions.size)
    }

    @Test
    fun `configureSettings registers normalized URI without afterProject hook under PREFER_SETTINGS and FAIL_ON_PROJECT_REPOS`(
        @TempDir tempDir: Path
    ) {
        listOf(RepositoriesMode.PREFER_SETTINGS, RepositoriesMode.FAIL_ON_PROJECT_REPOS).forEach { mode ->
            val modeDir = tempDir.resolve(mode.name).apply { toFile().mkdirs() }
            val harness = createSettingsHarness(modeDir, mode)

            FlutterEngineRepository.configureSettings(harness.settings) {
                URI("https://storage.googleapis.com/download.flutter.io/")
            }
            FlutterEngineRepository.configureSettings(harness.settings) { ENGINE_URI }

            val mavenRepos = harness.repositories.filterIsInstance<MavenArtifactRepository>()
            assertEquals(1, mavenRepos.size, "Expected single repository under $mode")
            assertEquals("maven", mavenRepos.single().name)
            assertEquals(mode.name, harness.extra.get(FlutterEngineRepository.PROP_REPOSITORIES_MODE))
            assertEquals(ENGINE_URI.toString(), harness.extra.get(FlutterEngineRepository.PROP_SETTINGS_REPOSITORY_URI))
            assertTrue(harness.afterProjectActions.isEmpty(), "Expected no afterProject hook under $mode")
        }
    }

    @Test
    fun `afterProject hook appends only when project declares repositories and never reads configurations or dependencies`(
        @TempDir tempDir: Path
    ) {
        val harness = createSettingsHarness(tempDir.resolve("settings").apply { toFile().mkdirs() }, RepositoriesMode.PREFER_PROJECT)
        FlutterEngineRepository.configureSettings(harness.settings) { ENGINE_URI }
        val hook = harness.afterProjectActions.single()

        val withRepos = ProjectBuilder.builder().withProjectDir(tempDir.resolve("with-repos").toFile()).build()
        withRepos.repositories.mavenCentral()
        val withReposSpy = spyk(withRepos)
        hook.execute(withReposSpy)
        hook.execute(withReposSpy)
        val mavenRepos = withRepos.repositories.filterIsInstance<MavenArtifactRepository>()
        assertEquals(2, mavenRepos.size)
        assertEquals("maven", mavenRepos.last().name)
        assertEquals(ENGINE_URI, mavenRepos.last().url)
        verify(exactly = 0) { withReposSpy.configurations }
        verify(exactly = 0) { withReposSpy.dependencies }

        val emptyProject = ProjectBuilder.builder().withProjectDir(tempDir.resolve("empty").toFile()).build()
        val emptySpy = spyk(emptyProject)
        hook.execute(emptySpy)
        assertTrue(emptyProject.repositories.isEmpty())
        verify(exactly = 0) { emptySpy.afterEvaluate(any<Action<in Project>>()) }

        // A repository added later (e.g., after evaluation by a sibling plugin's allprojects block)
        // triggers the live `whenObjectAdded` listener without recursing or duplicating, even if
        // the repository container is later cleared and repopulated.
        val lateRepos = ProjectBuilder.builder().withProjectDir(tempDir.resolve("late").toFile()).build()
        hook.execute(lateRepos)
        assertTrue(lateRepos.repositories.isEmpty())
        lateRepos.repositories.google()
        lateRepos.repositories.mavenCentral()
        val lateFlutterRepos =
            lateRepos.repositories
                .filterIsInstance<MavenArtifactRepository>()
                .filter { it.url == ENGINE_URI }
        assertEquals(1, lateFlutterRepos.size)
        assertEquals("maven", lateFlutterRepos.single().name)
        assertEquals(3, lateRepos.repositories.size)

        lateRepos.repositories.clear()
        lateRepos.repositories.mavenCentral()
        assertEquals(
            1,
            lateRepos.repositories
                .filterIsInstance<MavenArtifactRepository>()
                .count { it.url == ENGINE_URI }
        )

        val failed = ProjectBuilder.builder().withProjectDir(tempDir.resolve("failed").toFile()).build()
        failed.repositories.mavenCentral()
        val failedSpy = spyk(failed)
        val failedState =
            spyk(failed.state) {
                every { failure } returns RuntimeException("boom")
            }
        every { failedSpy.state } returns failedState
        hook.execute(failedSpy)
        assertEquals(1, failed.repositories.size)
    }

    @Test
    fun `addMavenRepositoryIfAbsent deduplicates trailing slashes and file URI forms for Flutter-owned entries`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val localRepo = tempDir.resolve("repo").toFile().apply { mkdirs() }
        val fileSingleSlash = localRepo.toURI()
        val fileTripleSlash = localRepo.toPath().toUri()

        val observedOwnedDuringAdd = mutableListOf<Boolean>()
        project.repositories.whenObjectAdded {
            val extra = (this as? ExtensionAware)?.extensions?.extraProperties
            observedOwnedDuringAdd.add(
                extra != null &&
                    extra.has(FlutterEngineRepository.PROP_OWNED_REPOSITORY) &&
                    extra.get(FlutterEngineRepository.PROP_OWNED_REPOSITORY) == true
            )
        }

        assertTrue(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, fileSingleSlash))
        assertEquals(listOf(true), observedOwnedDuringAdd)
        assertFalse(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, fileTripleSlash))
        val added = project.repositories.single()
        assertEquals("maven", added.name)
        assertTrue(added is ExtensionAware)
        assertEquals(true, added.extensions.extraProperties.get(FlutterEngineRepository.PROP_OWNED_REPOSITORY))
    }

    @Test
    fun `addMavenRepositoryIfAbsent does not skip user-declared same-URL repository restricted to another group`(
        @TempDir tempDir: Path
    ) {
        val repoDir = tempDir.resolve("shared-maven").toFile()
        writeMinimalMavenArtifact(repoDir, "io.flutter", "test_embed", "1.0.0")
        writeMinimalMavenArtifact(repoDir, "com.other", "test_other", "1.0.0")
        writeMinimalMavenArtifact(repoDir, "com.third", "test_third", "1.0.0")

        val project = ProjectBuilder.builder().withProjectDir(tempDir.resolve("project").toFile()).build()
        project.repositories.maven {
            url = repoDir.toURI()
            content {
                includeGroup("com.other")
            }
        }

        assertTrue(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, repoDir.toURI()))
        assertFalse(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, repoDir.toPath().toUri()))
        assertEquals(2, project.repositories.size)

        val otherConfig =
            project.configurations.create("resolveOther") {
                isCanBeConsumed = false
                isCanBeResolved = true
            }
        project.dependencies.add("resolveOther", "com.other:test_other:1.0.0")
        assertEquals(listOf("test_other-1.0.0.jar"), otherConfig.resolve().map { it.name })

        val flutterConfig =
            project.configurations.create("resolveFlutter") {
                isCanBeConsumed = false
                isCanBeResolved = true
            }
        project.dependencies.add("resolveFlutter", "io.flutter:test_embed:1.0.0")
        assertEquals(listOf("test_embed-1.0.0.jar"), flutterConfig.resolve().map { it.name })

        // User's com.other filter must remain intact; com.third resolves from neither repo.
        val thirdConfig =
            project.configurations.create("resolveThird") {
                isCanBeConsumed = false
                isCanBeResolved = true
            }
        project.dependencies.add("resolveThird", "com.third:test_third:1.0.0")
        assertThrows<ResolveException> { thirdConfig.resolve() }
    }

    @Test
    fun `addMavenRepositoryIfAbsent ignores existing MavenArtifactRepository with null url`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        project.repositories.maven {
            name = "noUrlRepo"
        }

        assertTrue(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, ENGINE_URI))
        assertEquals(2, project.repositories.size)
        val added = project.repositories.getByName("maven") as MavenArtifactRepository
        assertEquals(ENGINE_URI, added.url)
    }

    @Test
    fun `addMavenRepositoryIfAbsent scopes repository content to io flutter`(
        @TempDir tempDir: Path
    ) {
        val repoDir = tempDir.resolve("maven-repo").toFile()
        writeMinimalMavenArtifact(repoDir, "io.flutter", "test_embed", "1.0.0")
        writeMinimalMavenArtifact(repoDir, "com.other", "test_other", "1.0.0")

        val project = ProjectBuilder.builder().withProjectDir(tempDir.resolve("project").toFile()).build()
        assertTrue(FlutterEngineRepository.addMavenRepositoryIfAbsent(project.repositories, repoDir.toURI()))

        val flutterConfig =
            project.configurations.create("resolveFlutter") {
                isCanBeConsumed = false
                isCanBeResolved = true
            }
        project.dependencies.add("resolveFlutter", "io.flutter:test_embed:1.0.0")
        assertEquals(listOf("test_embed-1.0.0.jar"), flutterConfig.resolve().map { it.name })

        val otherConfig =
            project.configurations.create("resolveOther") {
                isCanBeConsumed = false
                isCanBeResolved = true
            }
        project.dependencies.add("resolveOther", "com.other:test_other:1.0.0")
        assertThrows<ResolveException> { otherConfig.resolve() }
    }

    @Test
    fun `configureProject standalone touches only the target project`(
        @TempDir tempDir: Path
    ) {
        val root = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val app =
            ProjectBuilder
                .builder()
                .withName("app")
                .withParent(root)
                .build()
        val wear =
            ProjectBuilder
                .builder()
                .withName("wear")
                .withParent(root)
                .build()
        app.repositories.mavenCentral()
        wear.repositories.mavenCentral()

        FlutterEngineRepository.configureProject(app, ENGINE_URI)

        assertTrue(root.repositories.isEmpty())
        assertEquals(1, wear.repositories.size)
        val appMavenRepos = app.repositories.filterIsInstance<MavenArtifactRepository>()
        assertEquals(2, appMavenRepos.size)
        assertEquals("maven", appMavenRepos.last().name)
        assertEquals(ENGINE_URI, appMavenRepos.last().url)
    }

    @Test
    fun `configureProject under PREFER_PROJECT with matching settings URI appends only when repositories are non-empty`(
        @TempDir tempDir: Path
    ) {
        val empty = ProjectBuilder.builder().withProjectDir(tempDir.resolve("empty").toFile()).build()
        recordSettingsState(empty, RepositoriesMode.PREFER_PROJECT, ENGINE_URI.toString())
        FlutterEngineRepository.configureProject(empty, ENGINE_URI)
        assertTrue(empty.repositories.isEmpty())

        val nonEmpty = ProjectBuilder.builder().withProjectDir(tempDir.resolve("non-empty").toFile()).build()
        nonEmpty.repositories.mavenCentral()
        recordSettingsState(nonEmpty, RepositoriesMode.PREFER_PROJECT, ENGINE_URI.toString())
        FlutterEngineRepository.configureProject(nonEmpty, URI("https://storage.googleapis.com/download.flutter.io/"))
        val mavenRepos = nonEmpty.repositories.filterIsInstance<MavenArtifactRepository>()
        assertEquals(2, mavenRepos.size)
        assertEquals("maven", mavenRepos.last().name)
    }

    @Test
    fun `configureProject and configureEvaluatedProject always fail fast on URI mismatch across all modes`(
        @TempDir tempDir: Path
    ) {
        val localUri =
            tempDir
                .resolve("local-repo")
                .toFile()
                .apply { mkdirs() }
                .toURI()
        val normalizedLocal = FlutterEngineRepository.normalizeRepositoryUri(localUri)

        RepositoriesMode.entries.forEach { mode ->
            listOf(false, true).forEach { hasProjectRepos ->
                val dir = tempDir.resolve("${mode.name}-$hasProjectRepos").toFile()
                val project = ProjectBuilder.builder().withProjectDir(dir).build()
                if (hasProjectRepos) {
                    project.repositories.mavenCentral()
                }
                val initialSize = project.repositories.size
                recordSettingsState(project, mode, ENGINE_URI.toString())

                val error = assertThrows<GradleException> { FlutterEngineRepository.configureProject(project, localUri) }
                assertContains(error.message!!, ENGINE_URI.toString())
                assertContains(error.message!!, normalizedLocal)
                assertContains(error.message!!, "-P")
                assertContains(error.message!!, "gradle.properties")
                assertEquals(initialSize, project.repositories.size)

                val evalError =
                    assertThrows<GradleException> {
                        FlutterEngineRepository.configureEvaluatedProject(project, localUri)
                    }
                assertContains(evalError.message!!, ENGINE_URI.toString())
                assertContains(evalError.message!!, normalizedLocal)
                assertEquals(initialSize, project.repositories.size)
            }
        }
    }

    @Test
    fun `configureProject does not touch repositories under PREFER_SETTINGS or FAIL_ON_PROJECT_REPOS when URI matches`(
        @TempDir tempDir: Path
    ) {
        listOf(RepositoriesMode.PREFER_SETTINGS, RepositoriesMode.FAIL_ON_PROJECT_REPOS).forEach { mode ->
            val project = ProjectBuilder.builder().withProjectDir(tempDir.resolve(mode.name).toFile()).build()
            recordSettingsState(project, mode, ENGINE_URI.toString())

            FlutterEngineRepository.configureProject(project, ENGINE_URI)
            assertTrue(project.repositories.isEmpty())
        }
    }

    @Test
    fun `configureProject adds actionable hint when FAIL_ON_PROJECT_REPOS triggers without settings plugin`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        project.repositories.whenObjectAdded {
            throw InvalidUserCodeException("Build was configured to prefer settings repositories over project repositories")
        }

        val error = assertThrows<InvalidUserCodeException> { FlutterEngineRepository.configureProject(project, ENGINE_URI) }
        assertContains(error.message!!, "prefer settings repositories")
        assertContains(error.message!!, "dev.flutter.flutter-plugin-loader")
        assertContains(error.message!!, "include_flutter.groovy")
    }

    @Test
    fun `normalizeRepositoryUri strips trailing slashes and ignores file URIs with query or fragment`() {
        assertEquals(
            "https://storage.googleapis.com/download.flutter.io",
            FlutterEngineRepository.normalizeRepositoryUri(URI("https://storage.googleapis.com/download.flutter.io/"))
        )
        assertEquals(
            "file:///tmp/repo?foo=1",
            FlutterEngineRepository.normalizeRepositoryUri(URI("file:///tmp/repo?foo=1"))
        )
        assertEquals(
            "file://server/share/repo",
            FlutterEngineRepository.normalizeRepositoryUri(URI("file://server/share/repo/"))
        )
        val fileUri = File("/tmp/a/../b").toURI()
        assertEquals(
            FlutterEngineRepository.normalizeRepositoryUri(File("/tmp/b").toURI()),
            FlutterEngineRepository.normalizeRepositoryUri(fileUri)
        )
    }

    private fun recordSettingsState(
        project: Project,
        mode: RepositoriesMode,
        settingsRepositoryUri: String
    ) {
        val extra = project.gradle.extensions.extraProperties
        extra.set(FlutterEngineRepository.PROP_REPOSITORIES_MODE, mode.name)
        extra.set(FlutterEngineRepository.PROP_SETTINGS_REPOSITORY_URI, settingsRepositoryUri)
    }

    private data class SettingsHarness(
        val settings: Settings,
        val repositories: RepositoryHandler,
        val extra: ExtraPropertiesExtension,
        val afterProjectActions: MutableList<IsolatedAction<in Project>>
    )

    private fun createSettingsHarness(
        tempDir: Path,
        mode: RepositoriesMode
    ): SettingsHarness {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val modeProperty = project.objects.property(RepositoriesMode::class.java).apply { set(mode) }
        val extra = project.gradle.extensions.extraProperties
        val repositories = project.repositories
        val afterProjectActions = mutableListOf<IsolatedAction<in Project>>()
        val settings =
            mockk<Settings>(relaxed = true) {
                every { dependencyResolutionManagement.repositoriesMode } returns modeProperty
                every { dependencyResolutionManagement.repositories } returns repositories
                every { gradle.extensions.extraProperties } returns extra
                every { gradle.lifecycle.afterProject(capture(afterProjectActions)) } returns Unit
            }
        return SettingsHarness(settings, repositories, extra, afterProjectActions)
    }

    private fun writeMinimalMavenArtifact(
        repoDir: File,
        group: String,
        artifact: String,
        version: String
    ) {
        val artifactDir = File(repoDir, "${group.replace('.', '/')}/$artifact/$version").apply { mkdirs() }
        File(artifactDir, "$artifact-$version.pom").writeText(
            """
            <project xmlns="http://maven.apache.org/POM/4.0.0">
              <modelVersion>4.0.0</modelVersion>
              <groupId>$group</groupId>
              <artifactId>$artifact</artifactId>
              <version>$version</version>
            </project>
            """.trimIndent()
        )
        ZipOutputStream(File(artifactDir, "$artifact-$version.jar").outputStream()).use { zos ->
            zos.putNextEntry(ZipEntry("META-INF/MANIFEST.MF"))
            zos.write("Manifest-Version: 1.0\n".toByteArray())
            zos.closeEntry()
        }
    }

    companion object {
        private val ENGINE_URI = URI("https://storage.googleapis.com/download.flutter.io")
    }
}
