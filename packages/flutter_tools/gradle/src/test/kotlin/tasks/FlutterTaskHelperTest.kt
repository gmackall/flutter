// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import com.flutter.gradle.FlutterPluginConstants
import io.mockk.every
import io.mockk.mockk
import io.mockk.slot
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.Project
import org.gradle.api.file.CopySpec
import org.gradle.api.file.FileContents
import org.gradle.api.file.RegularFile
import org.gradle.api.provider.Provider
import org.gradle.api.provider.ProviderFactory
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class FlutterTaskHelperTest {
    @Test
    fun `getAssetsDirectory returns correct path`() {
        val flutterTask = mockk<FlutterTask>()
        val mockFile = mockk<File>()
        val flutterTaskOutputDirectory = "${File.separator}path${File.separator}to${File.separator}assets"
        val expectedPath = "$flutterTaskOutputDirectory${File.separator}flutter_assets"

        every { flutterTask.outputDirectory } returns mockFile
        every { mockFile.toString() } returns flutterTaskOutputDirectory
        val result = FlutterTaskHelper.getAssetsDirectory(flutterTask)
        assert(result == expectedPath)
    }

    @Test
    fun `getAssets returns correct CopySpec`() {
        val project = mockk<Project>()
        val flutterTask = mockk<FlutterTask>()
        val mockFile = mockk<File>()
        val mockCopySpec = mockk<CopySpec>()
        val copySpecActionSlot = slot<Action<in CopySpec>>()
        val fakeFromPath = "${File.separator}path${File.separator}to${File.separator}intermediate"

        every { flutterTask.intermediateDir } returns mockFile
        every { mockFile.toString() } returns fakeFromPath
        every { project.copySpec(capture(copySpecActionSlot)) } returns mockk()

        FlutterTaskHelper.getAssets(project, flutterTask)
        every { mockCopySpec.from(fakeFromPath) } returns mockCopySpec
        every { mockCopySpec.include(FlutterTaskHelper.FLUTTER_ASSETS_INCLUDE_DIRECTORY) } returns mockCopySpec
        copySpecActionSlot.captured.execute(mockCopySpec)
        verify { mockCopySpec.from(fakeFromPath) }
        verify { mockCopySpec.include(FlutterTaskHelper.FLUTTER_ASSETS_INCLUDE_DIRECTORY) }
    }

    @Test
    fun `getSnapshots returns correct CopySpec for release build`() {
        val project = mockk<Project>()
        val flutterTask = mockk<FlutterTask>()
        val mockCopySpec = mockk<CopySpec>()
        val copySpecActionSlot = slot<Action<in CopySpec>>()
        val fakeIntermediateDirectory = mockk<File>()
        val fakeIntermediateDirectoryPath = "${File.separator}path${File.separator}to${File.separator}intermediate"

        every { flutterTask.intermediateDir } returns fakeIntermediateDirectory
        every { flutterTask.buildMode } returns "release"
        every { flutterTask.targetPlatformValues } returns listOf("arm64-v8a", "x64")
        every { fakeIntermediateDirectory.toString() } returns fakeIntermediateDirectoryPath
        every { project.copySpec(capture(copySpecActionSlot)) } returns mockk()

        FlutterTaskHelper.getSnapshots(project, flutterTask)
        every { mockCopySpec.from(fakeIntermediateDirectoryPath) } returns mockCopySpec
        every { mockCopySpec.include(any<String>()) } returns mockCopySpec
        copySpecActionSlot.captured.execute(mockCopySpec)

        verify { mockCopySpec.from(fakeIntermediateDirectoryPath) }
        verify { mockCopySpec.include("${FlutterPluginConstants.PLATFORM_ARCH_MAP["arm64-v8a"]}${File.separator}app.so") }
        verify { mockCopySpec.include("${FlutterPluginConstants.PLATFORM_ARCH_MAP["x64"]}${File.separator}app.so") }
    }

    @Test
    fun `getSnapshots returns correct CopySpec for debug build`() {
        val project = mockk<Project>()
        val flutterTask = mockk<FlutterTask>()
        val mockCopySpec = mockk<CopySpec>()
        val copySpecActionSlot = slot<Action<in CopySpec>>()
        val fakeIntermediateDirectory = mockk<File>()
        val fakeIntermediateDirectoryPath = "${File.separator}path${File.separator}to${File.separator}intermediate"

        every { flutterTask.intermediateDir } returns fakeIntermediateDirectory
        every { flutterTask.buildMode } returns "debug"
        every { flutterTask.targetPlatformValues } returns listOf("arm64-v8a", "x64")
        every { fakeIntermediateDirectory.toString() } returns fakeIntermediateDirectoryPath
        every { project.copySpec(capture(copySpecActionSlot)) } returns mockk()

        FlutterTaskHelper.getSnapshots(project, flutterTask)
        every { mockCopySpec.from(fakeIntermediateDirectoryPath) } returns mockCopySpec
        every { mockCopySpec.include(any<String>()) } returns mockCopySpec
        copySpecActionSlot.captured.execute(mockCopySpec)

        verify { mockCopySpec.from(fakeIntermediateDirectoryPath) }
        verify(exactly = 0) { mockCopySpec.include(any<String>()) }
    }

    private fun escapeDepfilePath(path: String): String = path.replace(" ", "\\ ")

    @Test
    fun `getSourceFiles returns files when dependenciesFile exists`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val dependenciesFile = File(intermediateDir, "flutter_build.d")
        val preOne = tempDir.resolve("pre/delimiter/one").toFile()
        val preTwo = tempDir.resolve("pre/delimiter/two").toFile()
        val postOne = tempDir.resolve("post/delimiter/one").toFile()
        val postTwo = tempDir.resolve("post/delimiter/two").toFile()
        dependenciesFile.writeText(
            " ${escapeDepfilePath(preOne.path)} ${escapeDepfilePath(preTwo.path)}: " +
                "${escapeDepfilePath(postOne.path)} ${escapeDepfilePath(postTwo.path)}"
        )

        val mockFlutterTask = mockk<FlutterTask>()
        every { mockFlutterTask.objectFactory } returns project.objects
        every { mockFlutterTask.providers } returns project.providers
        every { mockFlutterTask.projectLayout } returns project.layout
        every { mockFlutterTask.getDependenciesFiles() } returns project.objects.fileCollection().from(dependenciesFile)

        val sources = FlutterTaskHelper.getSourceFiles(mockFlutterTask).files

        assertEquals(
            setOf(postOne, postTwo, File(project.projectDir, "pubspec.yaml")),
            sources
        )
        verify(exactly = 0) { mockFlutterTask.project }
    }

    @Test
    fun `getSourceFiles correctly replaces escaped spaces`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val dependenciesFile = File(intermediateDir, "flutter_build.d")
        val preFile = tempDir.resolve("pre/delimiter space/one").toFile()
        val postFile = tempDir.resolve("post/delimiter space/one").toFile()
        dependenciesFile.writeText(" ${escapeDepfilePath(preFile.path)}: ${escapeDepfilePath(postFile.path)}")

        val mockFlutterTask = mockk<FlutterTask>()
        every { mockFlutterTask.objectFactory } returns project.objects
        every { mockFlutterTask.providers } returns project.providers
        every { mockFlutterTask.projectLayout } returns project.layout
        every { mockFlutterTask.getDependenciesFiles() } returns project.objects.fileCollection().from(dependenciesFile)

        val sources = FlutterTaskHelper.getSourceFiles(mockFlutterTask).files

        assertEquals(
            setOf(postFile, File(project.projectDir, "pubspec.yaml")),
            sources
        )
        verify(exactly = 0) { mockFlutterTask.project }
    }

    @Test
    fun `getOutputFiles returns files when dependenciesFile exists`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val dependenciesFile = File(intermediateDir, "flutter_build.d")
        val preOne = tempDir.resolve("pre/delimiter/one").toFile()
        val preTwo = tempDir.resolve("pre/delimiter/two").toFile()
        val postOne = tempDir.resolve("post/delimiter/one").toFile()
        val postTwo = tempDir.resolve("post/delimiter/two").toFile()
        dependenciesFile.writeText(
            " ${escapeDepfilePath(preOne.path)} ${escapeDepfilePath(preTwo.path)}: " +
                "${escapeDepfilePath(postOne.path)} ${escapeDepfilePath(postTwo.path)}"
        )

        val mockFlutterTask = mockk<FlutterTask>()
        every { mockFlutterTask.objectFactory } returns project.objects
        every { mockFlutterTask.providers } returns project.providers
        every { mockFlutterTask.projectLayout } returns project.layout
        every { mockFlutterTask.getDependenciesFiles() } returns project.objects.fileCollection().from(dependenciesFile)

        val outputs = FlutterTaskHelper.getOutputFiles(mockFlutterTask).files

        assertEquals(setOf(preOne, preTwo), outputs)
        verify(exactly = 0) { mockFlutterTask.project }
    }

    @Test
    fun `sourceFiles and outputFiles read depfile lazily when written after property access`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val task = project.tasks.register("compileFlutterBuildDebug", FlutterTask::class.java).get()
        task.intermediateDir = intermediateDir

        // Access properties before flutter_build.d exists (mirrors configuration-time wiring).
        val sources = task.sourceFiles
        val outputs = task.outputFiles

        val outputAsset = tempDir.resolve("out/app.txt").toFile()
        val inputDart = tempDir.resolve("lib/main.dart").toFile()
        File(intermediateDir, "flutter_build.d").writeText(
            "${escapeDepfilePath(outputAsset.path)}: ${escapeDepfilePath(inputDart.path)}\n"
        )

        assertEquals(
            setOf(inputDart, File(project.projectDir, "pubspec.yaml")),
            sources.files
        )
        assertEquals(setOf(outputAsset), outputs.files)
    }

    @Test
    fun `sourceFiles and outputFiles decode UTF-8 non-ASCII paths from depfile`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val outputAsset = File(tempDir.toFile(), "résumé/app.txt")
        val inputDart = File(tempDir.toFile(), "café/main.dart")
        val depContents = "${escapeDepfilePath(outputAsset.path)}: ${escapeDepfilePath(inputDart.path)}\n"
        File(intermediateDir, "flutter_build.d").writeBytes(depContents.toByteArray(Charsets.UTF_8))

        val task = project.tasks.register("compileFlutterBuildDebug", FlutterTask::class.java).get()
        task.intermediateDir = intermediateDir

        assertEquals(
            setOf(inputDart, File(project.projectDir, "pubspec.yaml")),
            task.sourceFiles.files
        )
        assertEquals(setOf(outputAsset), task.outputFiles.files)
    }

    @Test
    fun `getSourceFiles and getOutputFiles read depfile bytes as UTF-8 instead of FileContents asText`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile().apply { mkdirs() }
        val dependenciesFile = File(intermediateDir, "flutter_build.d")
        val outputAsset = File(tempDir.toFile(), "résumé/app.txt")
        val inputDart = File(tempDir.toFile(), "café/main.dart")
        val utf8Bytes =
            "${escapeDepfilePath(outputAsset.path)}: ${escapeDepfilePath(inputDart.path)}\n"
                .toByteArray(Charsets.UTF_8)

        val mockFileContents = mockk<FileContents>()
        every { mockFileContents.asBytes } returns project.providers.provider { utf8Bytes }

        val mockProviders = mockk<ProviderFactory>()
        every { mockProviders.provider(any<java.util.concurrent.Callable<File>>()) } answers {
            project.providers.provider(firstArg<java.util.concurrent.Callable<File>>())
        }
        every { mockProviders.fileContents(any<Provider<RegularFile>>()) } returns mockFileContents

        val mockFlutterTask = mockk<FlutterTask>()
        every { mockFlutterTask.objectFactory } returns project.objects
        every { mockFlutterTask.providers } returns mockProviders
        every { mockFlutterTask.projectLayout } returns project.layout
        every { mockFlutterTask.getDependenciesFiles() } returns project.objects.fileCollection().from(dependenciesFile)

        assertEquals(
            setOf(inputDart, File(project.projectDir, "pubspec.yaml")),
            FlutterTaskHelper.getSourceFiles(mockFlutterTask).files
        )
        assertEquals(
            setOf(outputAsset),
            FlutterTaskHelper.getOutputFiles(mockFlutterTask).files
        )
        verify(exactly = 0) { mockFileContents.asText }
        verify(exactly = 0) { mockFlutterTask.project }
    }

    @Test
    fun `sourceFiles and outputFiles handle missing depfile without failing`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val intermediateDir = tempDir.resolve("intermediate").toFile()
        val task = project.tasks.register("compileFlutterBuildDebug", FlutterTask::class.java).get()
        task.intermediateDir = intermediateDir

        assertEquals(setOf(File(project.projectDir, "pubspec.yaml")), task.sourceFiles.files)
        assertTrue(task.outputFiles.files.isEmpty())
    }

    @Test
    fun `sourceFiles and outputFiles handle null intermediateDir without failing`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val task = project.tasks.register("compileFlutterBuildDebug", FlutterTask::class.java).get()
        task.intermediateDir = null

        assertEquals(setOf(File(project.projectDir, "pubspec.yaml")), task.sourceFiles.files)
        assertTrue(task.outputFiles.files.isEmpty())
    }

    @Test
    fun `getSourceFiles and getOutputFiles aggregate multiple dependency files`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val dep1 = tempDir.resolve("dep1.d").toFile()
        val dep2 = tempDir.resolve("dep2.d").toFile()
        val out1 = tempDir.resolve("out/one").toFile()
        val out2 = tempDir.resolve("out/two").toFile()
        val in1 = tempDir.resolve("in/one.dart").toFile()
        val in2 = tempDir.resolve("in/two.dart").toFile()
        dep1.writeText("${escapeDepfilePath(out1.path)}: ${escapeDepfilePath(in1.path)}\n")
        dep2.writeText("${escapeDepfilePath(out2.path)}: ${escapeDepfilePath(in2.path)}\n")

        val mockFlutterTask = mockk<FlutterTask>()
        every { mockFlutterTask.objectFactory } returns project.objects
        every { mockFlutterTask.providers } returns project.providers
        every { mockFlutterTask.projectLayout } returns project.layout
        every { mockFlutterTask.getDependenciesFiles() } returns project.objects.fileCollection().from(dep1, dep2)

        assertEquals(
            setOf(in1, in2, File(project.projectDir, "pubspec.yaml")),
            FlutterTaskHelper.getSourceFiles(mockFlutterTask).files
        )
        assertEquals(
            setOf(out1, out2),
            FlutterTaskHelper.getOutputFiles(mockFlutterTask).files
        )
        verify(exactly = 0) { mockFlutterTask.project }
    }

    @Test
    fun `parseDependencies handles empty and malformed depfiles`() {
        assertEquals(emptyList(), FlutterTaskHelper.parseDependencies("", inputs = true))
        assertEquals(emptyList(), FlutterTaskHelper.parseDependencies("", inputs = false))
        assertEquals(emptyList(), FlutterTaskHelper.parseDependencies("no-delimiter-here", inputs = true))
        assertEquals(emptyList(), FlutterTaskHelper.parseDependencies("no-delimiter-here", inputs = false))
        assertEquals(listOf("out1"), FlutterTaskHelper.parseDependencies("out1: \n", inputs = false))
        assertEquals(emptyList(), FlutterTaskHelper.parseDependencies("out1: \n", inputs = true))
    }

    @Test
    fun `parseDependencies preserves colons in Windows drive letters and escaped spaces`() {
        val depText = "C:\\out\\my\\ app.so: C:\\src\\my\\ app\\main.dart /tmp/dir:name/a.dart\n"
        assertEquals(listOf("C:\\out\\my app.so"), FlutterTaskHelper.parseDependencies(depText, inputs = false))
        assertEquals(
            listOf("C:\\src\\my app\\main.dart", "/tmp/dir:name/a.dart"),
            FlutterTaskHelper.parseDependencies(depText, inputs = true)
        )
    }
}
