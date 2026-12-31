// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.validation

import com.flutter.gradle.tasks.BaseFlutterTask
import com.flutter.gradle.tasks.CopyFlutterJniLibsTask
import com.flutter.gradle.tasks.FlutterTask
import com.flutter.gradle.tasks.GenerateEngineFlagsManifestTask
import com.flutter.gradle.tasks.PrintTask
import com.flutter.gradle.tasks.ValidateCompileSdkVersionTask
import org.gradle.api.DefaultTask
import org.gradle.api.Task
import org.gradle.api.file.ConfigurableFileCollection
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.file.RegularFileProperty
import org.gradle.api.tasks.CacheableTask
import org.gradle.api.tasks.Classpath
import org.gradle.api.tasks.CompileClasspath
import org.gradle.api.tasks.InputDirectory
import org.gradle.api.tasks.InputFile
import org.gradle.api.tasks.InputFiles
import org.gradle.api.tasks.PathSensitive
import org.gradle.api.tasks.PathSensitivity
import org.gradle.api.tasks.SourceTask
import org.gradle.api.tasks.TaskAction
import org.gradle.api.tasks.UntrackedTask
import org.gradle.testfixtures.ProjectBuilder
import org.gradle.work.DisableCachingByDefault
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.lang.reflect.AnnotatedElement
import java.nio.file.Path
import java.util.Base64
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * Validates that every production Gradle [Task] subclass in the Flutter Gradle Plugin complies
 * with Gradle's strict `validatePlugins` requirements:
 *
 * 1. Declares an explicit caching strategy directly on the task class (`@CacheableTask`,
 *    `@DisableCachingByDefault(because = ...)`, or `@UntrackedTask(because = ...)`) with a
 *    non-blank `because` rationale when disabling caching or tracking.
 * 2. Declares a path normalization strategy (`@PathSensitive`, `@Classpath`, or
 *    `@CompileClasspath`) on every `@InputFile`, `@InputFiles`, and `@InputDirectory` property,
 *    and forbids `PathSensitivity.ABSOLUTE` on `@CacheableTask` classes so build cache keys
 *    remain relocatable across machines.
 */
class TaskValidationTest {
    private val fileInputAnnotations: List<Class<out Annotation>> =
        listOf(
            InputFile::class.java,
            InputFiles::class.java,
            InputDirectory::class.java
        )

    private val normalizationAnnotations: List<Class<out Annotation>> =
        listOf(
            PathSensitive::class.java,
            Classpath::class.java,
            CompileClasspath::class.java
        )

    /** Discovers all compiled non-interface, non-synthetic [Task] classes under [mainClassesDir]. */
    private fun discoverTaskClasses(mainClassesDir: File): List<Class<*>> {
        val classLoader = TaskValidationTest::class.java.classLoader
        return mainClassesDir
            .walkTopDown()
            .filter { it.isFile && it.extension == "class" }
            .mapNotNull { classFile ->
                val relativePath = classFile.relativeTo(mainClassesDir).path
                if (relativePath == "module-info.class" || relativePath.endsWith("package-info.class")) {
                    return@mapNotNull null
                }
                val className =
                    relativePath
                        .removeSuffix(".class")
                        .replace(File.separatorChar, '.')
                val clazz = Class.forName(className, false, classLoader)
                if (
                    Task::class.java.isAssignableFrom(clazz) &&
                    !clazz.isInterface &&
                    !clazz.isSynthetic &&
                    !clazz.isAnonymousClass &&
                    !clazz.isLocalClass
                ) {
                    clazz
                } else {
                    null
                }
            }.sortedBy { it.name }
            .toList()
    }

    /** Validates caching and input-file normalization annotations on [taskClass]. */
    private fun validateTaskClass(taskClass: Class<*>): List<String> {
        val violations = mutableListOf<String>()
        violations.addAll(validateCachingAnnotation(taskClass))
        violations.addAll(validateInputFileNormalization(taskClass))
        return violations
    }

    private fun validateCachingAnnotation(taskClass: Class<*>): List<String> {
        val violations = mutableListOf<String>()
        // Gradle does not inherit caching annotations from superclasses; inspect declared
        // annotations only so subclasses like FlutterTask must declare their own strategy.
        val cacheable = taskClass.getDeclaredAnnotation(CacheableTask::class.java)
        val disableCaching = taskClass.getDeclaredAnnotation(DisableCachingByDefault::class.java)
        val untracked = taskClass.getDeclaredAnnotation(UntrackedTask::class.java)

        val declaredStrategies =
            listOfNotNull(
                cacheable?.let { "@CacheableTask" },
                disableCaching?.let { "@DisableCachingByDefault" },
                untracked?.let { "@UntrackedTask" }
            )

        if (declaredStrategies.isEmpty()) {
            violations.add(
                "${taskClass.name}: must declare @CacheableTask, @DisableCachingByDefault, or @UntrackedTask"
            )
        } else if (declaredStrategies.size > 1) {
            violations.add(
                "${taskClass.name}: declares conflicting caching annotations: ${declaredStrategies.joinToString(", ")}"
            )
        }

        if (disableCaching != null && disableCaching.because.isBlank()) {
            violations.add("${taskClass.name}: @DisableCachingByDefault must specify a non-blank 'because' reason")
        }
        if (untracked != null && untracked.because.isBlank()) {
            violations.add("${taskClass.name}: @UntrackedTask must specify a non-blank 'because' reason")
        }

        return violations
    }

    private fun validateInputFileNormalization(taskClass: Class<*>): List<String> {
        val violations = mutableListOf<String>()
        val isCacheable = taskClass.getDeclaredAnnotation(CacheableTask::class.java) != null
        // Collect annotated getters and backing fields by logical property name across the task
        // class and any non-Gradle superclasses.
        val elementsByProperty = linkedMapOf<String, MutableList<AnnotatedElement>>()
        var current: Class<*>? = taskClass
        while (current != null && !current.name.startsWith("org.gradle.") && current != Any::class.java) {
            for (method in current.declaredMethods) {
                if (method.isSynthetic || method.parameterCount != 0) {
                    continue
                }
                val propName = propertyNameFromGetter(method.name) ?: continue
                elementsByProperty.getOrPut(propName) { mutableListOf() }.add(method)
            }
            for (field in current.declaredFields) {
                if (field.isSynthetic) {
                    continue
                }
                elementsByProperty.getOrPut(field.name) { mutableListOf() }.add(field)
            }
            current = current.superclass
        }

        for ((propertyName, elements) in elementsByProperty) {
            val fileInputAnnotation =
                fileInputAnnotations.firstOrNull { ann ->
                    elements.any { it.isAnnotationPresent(ann) }
                } ?: continue

            val hasNormalization =
                normalizationAnnotations.any { norm ->
                    elements.any { it.isAnnotationPresent(norm) }
                }
            if (!hasNormalization) {
                violations.add(
                    "${taskClass.name}.$propertyName: annotated with @${fileInputAnnotation.simpleName} " +
                        "but missing @PathSensitive, @Classpath, or @CompileClasspath"
                )
            } else if (isCacheable) {
                val pathSensitive =
                    elements
                        .mapNotNull { it.getAnnotation(PathSensitive::class.java) }
                        .firstOrNull()
                if (pathSensitive?.value == PathSensitivity.ABSOLUTE) {
                    violations.add(
                        "${taskClass.name}.$propertyName: @CacheableTask must not use " +
                            "PathSensitivity.ABSOLUTE (use RELATIVE, NAME_ONLY, or NONE)"
                    )
                }
            }
        }

        return violations
    }

    private fun propertyNameFromGetter(methodName: String): String? =
        when {
            methodName.startsWith("get") && methodName.length > 3 && methodName[3].isUpperCase() ->
                methodName.substring(3).replaceFirstChar { it.lowercase() }
            methodName.startsWith("is") && methodName.length > 2 && methodName[2].isUpperCase() ->
                methodName.substring(2).replaceFirstChar { it.lowercase() }
            else -> null
        }

    @Test
    fun `all compiled FGP task classes satisfy strict caching and path normalization rules`() {
        val testClassesUri =
            TaskValidationTest::class.java
                .protectionDomain
                .codeSource
                .location
                .toURI()
        val testClassesDir = File(testClassesUri)
        val mainClassesDir = testClassesDir.parentFile.resolve("main")
        assertTrue(mainClassesDir.exists(), "Main classes directory does not exist at: ${mainClassesDir.absolutePath}")

        val taskClasses = discoverTaskClasses(mainClassesDir)
        assertTrue(taskClasses.isNotEmpty(), "Expected to discover FGP Task subclasses in ${mainClassesDir.absolutePath}")
        val expectedTasks =
            setOf(
                BaseFlutterTask::class.java,
                CopyFlutterJniLibsTask::class.java,
                FlutterTask::class.java,
                GenerateEngineFlagsManifestTask::class.java,
                PrintTask::class.java,
                ValidateCompileSdkVersionTask::class.java
            )
        assertTrue(
            taskClasses.toSet().containsAll(expectedTasks),
            "Expected all core FGP tasks to be discovered. Found: ${taskClasses.map { it.name }}"
        )

        val violations = taskClasses.flatMap { validateTaskClass(it) }
        assertTrue(
            violations.isEmpty(),
            "FGP task validation failed:\n${violations.joinToString("\n")}"
        )
    }

    @Test
    fun `updated FGP tasks declare expected caching and path sensitivity annotations and register cleanly`(
        @TempDir tempDir: Path
    ) {
        assertNotNull(
            GenerateEngineFlagsManifestTask::class.java.getDeclaredAnnotation(CacheableTask::class.java),
            "GenerateEngineFlagsManifestTask should be @CacheableTask"
        )
        assertNotNull(
            CopyFlutterJniLibsTask::class.java.getDeclaredAnnotation(DisableCachingByDefault::class.java),
            "CopyFlutterJniLibsTask should be @DisableCachingByDefault"
        )
        assertNotNull(
            BaseFlutterTask::class.java.getDeclaredAnnotation(DisableCachingByDefault::class.java),
            "BaseFlutterTask should be @DisableCachingByDefault"
        )
        assertNotNull(
            FlutterTask::class.java.getDeclaredAnnotation(DisableCachingByDefault::class.java),
            "FlutterTask should be @DisableCachingByDefault"
        )
        assertNotNull(
            PrintTask::class.java.getDeclaredAnnotation(DisableCachingByDefault::class.java),
            "PrintTask should be @DisableCachingByDefault"
        )
        assertNotNull(
            ValidateCompileSdkVersionTask::class.java.getDeclaredAnnotation(DisableCachingByDefault::class.java),
            "ValidateCompileSdkVersionTask should be @DisableCachingByDefault"
        )

        val sourceFilesGetter = FlutterTask::class.java.getDeclaredMethod("getSourceFiles")
        val pathSensitive = sourceFilesGetter.getAnnotation(PathSensitive::class.java)
        assertNotNull(pathSensitive, "FlutterTask.sourceFiles must be annotated with @PathSensitive")
        assertEquals(PathSensitivity.ABSOLUTE, pathSensitive.value)

        // Verify Gradle instantiates and wires each annotated task through ProjectBuilder.
        val project = ProjectBuilder.builder().withProjectDir(tempDir.resolve("project").toFile()).build()

        val manifestTask =
            project.tasks
                .register("testGenerateEngineFlagsManifest", GenerateEngineFlagsManifestTask::class.java)
                .get()
        val manifestOut = tempDir.resolve("out/AndroidManifest.xml").toFile()
        manifestTask.engineShellArgsJson.set(Base64.getEncoder().encodeToString("[]".toByteArray(Charsets.UTF_8)))
        manifestTask.manifestOutputFile.set(manifestOut)
        manifestTask.generateManifest()
        assertTrue(manifestOut.isFile, "GenerateEngineFlagsManifestTask should write its manifest output file")

        val jniTask =
            project.tasks
                .register("testCopyFlutterJniLibs", CopyFlutterJniLibsTask::class.java)
                .get()
        val intermediateDir = tempDir.resolve("intermediate").toFile()
        val appSo =
            intermediateDir.resolve("arm64-v8a/app.so").apply {
                parentFile.mkdirs()
                writeText("fake-so")
            }
        assertTrue(appSo.isFile)
        val jniDest = tempDir.resolve("jniLibs").toFile()
        jniTask.intermediateDir.set(intermediateDir)
        jniTask.targetPlatforms.set(listOf("android-arm64"))
        jniTask.destinationDir.set(jniDest)
        jniTask.copy()
        assertTrue(
            jniDest.resolve("arm64-v8a/libapp.so").isFile,
            "CopyFlutterJniLibsTask should stage arm64-v8a/libapp.so"
        )

        assertNotNull(project.tasks.register("testBaseFlutter", BaseFlutterTask::class.java).get())
        assertNotNull(project.tasks.register("testFlutter", FlutterTask::class.java).get())
        assertNotNull(project.tasks.register("testPrint", PrintTask::class.java).get())
        assertNotNull(project.tasks.register("testValidateSdk", ValidateCompileSdkVersionTask::class.java).get())
    }

    @Test
    fun `negative control detects task missing caching annotation`() {
        val violations = validateTaskClass(UnannotatedTask::class.java)
        assertEquals(1, violations.size, "Expected exactly one violation, got: $violations")
        assertTrue(violations.single().contains("@CacheableTask"))
    }

    @Test
    fun `negative control detects subclass missing its own caching annotation`() {
        val violations = validateTaskClass(UnannotatedSubclassTask::class.java)
        assertEquals(1, violations.size, "Expected subclass without direct annotation to fail, got: $violations")
        assertTrue(violations.single().contains("@CacheableTask"))
    }

    @Test
    fun `negative control detects blank DisableCachingByDefault reason`() {
        val violations = validateTaskClass(BlankDisableCachingReasonTask::class.java)
        assertEquals(1, violations.size, "Expected blank because reason to fail, got: $violations")
        assertTrue(violations.single().contains("non-blank 'because'"))
    }

    @Test
    fun `negative control detects blank UntrackedTask reason`() {
        val violations = validateTaskClass(BlankUntrackedReasonTask::class.java)
        assertEquals(1, violations.size, "Expected blank UntrackedTask reason to fail, got: $violations")
        assertTrue(violations.single().contains("non-blank 'because'"))
    }

    @Test
    fun `negative control detects conflicting caching annotations`() {
        val violations = validateTaskClass(ConflictingCachingTask::class.java)
        assertEquals(1, violations.size, "Expected conflicting annotations to fail, got: $violations")
        assertTrue(violations.single().contains("conflicting caching annotations"))
    }

    @Test
    fun `negative controls detect unnormalized InputFiles, InputFile, and InputDirectory`() {
        val inputFilesViolations = validateTaskClass(UnnormalizedInputFilesTask::class.java)
        assertEquals(1, inputFilesViolations.size, "Expected InputFiles violation, got: $inputFilesViolations")
        assertTrue(inputFilesViolations.single().contains("sources"))
        assertTrue(inputFilesViolations.single().contains("@InputFiles"))

        val inputFileViolations = validateTaskClass(UnnormalizedInputFileTask::class.java)
        assertEquals(1, inputFileViolations.size, "Expected InputFile violation, got: $inputFileViolations")
        assertTrue(inputFileViolations.single().contains("configFile"))
        assertTrue(inputFileViolations.single().contains("@InputFile"))

        val inputDirViolations = validateTaskClass(UnnormalizedInputDirectoryTask::class.java)
        assertEquals(1, inputDirViolations.size, "Expected InputDirectory violation, got: $inputDirViolations")
        assertTrue(inputDirViolations.single().contains("inputDir"))
        assertTrue(inputDirViolations.single().contains("@InputDirectory"))
    }

    @Test
    fun `negative control rejects PathSensitivity ABSOLUTE on CacheableTask`() {
        val violations = validateTaskClass(CacheableAbsolutePathTask::class.java)
        assertEquals(1, violations.size, "Expected PathSensitivity.ABSOLUTE on @CacheableTask to fail, got: $violations")
        assertTrue(violations.single().contains("PathSensitivity.ABSOLUTE"))
        assertTrue(violations.single().contains("inputFile"))
    }

    @Test
    fun `positive controls accept UntrackedTask, Classpath, CompileClasspath, PathSensitive, and Gradle superclasses`() {
        assertEquals(emptyList(), validateTaskClass(ValidUntrackedClasspathTask::class.java))
        assertEquals(emptyList(), validateTaskClass(ValidCompileClasspathTask::class.java))
        assertEquals(emptyList(), validateTaskClass(ValidPathSensitiveTask::class.java))
        assertEquals(emptyList(), validateTaskClass(ValidDisableCachingAbsolutePathTask::class.java))
        assertEquals(emptyList(), validateTaskClass(ValidGradleSourceTaskSubclass::class.java))
    }

    // --- Test fixture tasks for negative and positive controls ---

    private abstract class UnannotatedTask : DefaultTask() {
        @TaskAction
        fun run() = Unit
    }

    private abstract class UnannotatedSubclassTask : BaseFlutterTask() {
        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "   ")
    private abstract class BlankDisableCachingReasonTask : DefaultTask() {
        @TaskAction
        fun run() = Unit
    }

    @UntrackedTask(because = "")
    private abstract class BlankUntrackedReasonTask : DefaultTask() {
        @TaskAction
        fun run() = Unit
    }

    @CacheableTask
    @DisableCachingByDefault(because = "Conflicting test annotation")
    private abstract class ConflictingCachingTask : DefaultTask() {
        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Negative control for InputFiles normalization")
    private abstract class UnnormalizedInputFilesTask : DefaultTask() {
        @get:InputFiles
        abstract val sources: ConfigurableFileCollection

        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Negative control for InputFile normalization")
    private abstract class UnnormalizedInputFileTask : DefaultTask() {
        @get:InputFile
        abstract val configFile: RegularFileProperty

        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Negative control for InputDirectory normalization")
    private abstract class UnnormalizedInputDirectoryTask : DefaultTask() {
        @get:InputDirectory
        abstract val inputDir: DirectoryProperty

        @TaskAction
        fun run() = Unit
    }

    @UntrackedTask(because = "Positive control for UntrackedTask and Classpath")
    private abstract class ValidUntrackedClasspathTask : DefaultTask() {
        @get:InputFiles
        @get:Classpath
        abstract val runtimeClasspath: ConfigurableFileCollection

        @TaskAction
        fun run() = Unit
    }

    @CacheableTask
    private abstract class ValidCompileClasspathTask : DefaultTask() {
        @get:InputFiles
        @get:CompileClasspath
        abstract val compileClasspath: ConfigurableFileCollection

        @TaskAction
        fun run() = Unit
    }

    @CacheableTask
    private abstract class CacheableAbsolutePathTask : DefaultTask() {
        @get:InputFile
        @get:PathSensitive(PathSensitivity.ABSOLUTE)
        abstract val inputFile: RegularFileProperty

        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Positive control allowing PathSensitivity.ABSOLUTE on non-cacheable task")
    private abstract class ValidDisableCachingAbsolutePathTask : DefaultTask() {
        @get:InputFiles
        @get:PathSensitive(PathSensitivity.ABSOLUTE)
        abstract val sources: ConfigurableFileCollection

        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Positive control for stopping superclass traversal at org.gradle.*")
    private abstract class ValidGradleSourceTaskSubclass : SourceTask() {
        @TaskAction
        fun run() = Unit
    }

    @DisableCachingByDefault(because = "Positive control for PathSensitive")
    private abstract class ValidPathSensitiveTask : DefaultTask() {
        @get:InputFile
        @get:PathSensitive(PathSensitivity.RELATIVE)
        abstract val configFile: RegularFileProperty

        @TaskAction
        fun run() = Unit
    }
}
