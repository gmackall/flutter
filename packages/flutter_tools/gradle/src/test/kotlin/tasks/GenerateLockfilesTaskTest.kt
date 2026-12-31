// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import com.flutter.gradle.FlutterPlugin
import io.mockk.every
import io.mockk.mockk
import io.mockk.slot
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.GradleException
import org.gradle.api.tasks.Internal
import org.gradle.api.tasks.UntrackedTask
import org.gradle.process.ExecOperations
import org.gradle.process.ExecResult
import org.gradle.process.ExecSpec
import org.gradle.testfixtures.ProjectBuilder
import org.gradle.workers.WorkQueue
import org.gradle.workers.WorkerExecutor
import org.junit.jupiter.api.assertThrows
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class GenerateLockfilesTaskTest {
    private val isWindows: Boolean =
        System.getProperty("os.name").lowercase().contains("win")

    private data class RecordedExec(
        val workingDir: Any?,
        val executable: Any?,
        val args: List<Any?>
    )

    private fun recordingExecOperations(
        recorded: MutableList<RecordedExec>,
        onExec: ((Int) -> Unit)? = null
    ): ExecOperations {
        val execOperations = mockk<ExecOperations>()
        val execResult = mockk<ExecResult>(relaxed = true)
        every { execOperations.exec(any<Action<in ExecSpec>>()) } answers {
            val action = firstArg<Action<in ExecSpec>>()
            var capturedWorkingDir: Any? = null
            var capturedExecutable: Any? = null
            val capturedArgs = mutableListOf<Any?>()

            val spec = mockk<ExecSpec>(relaxed = true)
            every { spec.workingDir(any()) } answers {
                capturedWorkingDir = firstArg()
                spec
            }
            every { spec.executable(any()) } answers {
                capturedExecutable = firstArg()
                spec
            }
            every { spec.args(*anyVararg()) } answers {
                capturedArgs.addAll(firstArg<Array<*>>().toList())
                spec
            }

            action.execute(spec)
            verify(exactly = 0) { spec.isIgnoreExitValue = true }
            recorded.add(RecordedExec(capturedWorkingDir, capturedExecutable, capturedArgs))
            onExec?.invoke(recorded.size)
            execResult
        }
        return execOperations
    }

    @Test
    fun `dependenciesTaskPath normalizes top-level, nested, and root project paths`() {
        assertEquals(":app:dependencies", GenerateLockfilesTask.dependenciesTaskPath(":app"))
        assertEquals(
            ":path_provider_android:dependencies",
            GenerateLockfilesTask.dependenciesTaskPath(":path_provider_android")
        )
        assertEquals(
            ":features:login:dependencies",
            GenerateLockfilesTask.dependenciesTaskPath(":features:login")
        )
        assertEquals(":dependencies", GenerateLockfilesTask.dependenciesTaskPath(":"))
        assertEquals(":dependencies", GenerateLockfilesTask.dependenciesTaskPath(""))
        assertEquals(":app:dependencies", GenerateLockfilesTask.dependenciesTaskPath("app"))
        assertEquals(":app:dependencies", GenerateLockfilesTask.dependenciesTaskPath(":app:"))
    }

    @Test
    fun `generateLockfiles invokes gradlew dependencies --write-locks for each subproject in order`(
        @TempDir tempDir: Path
    ) {
        val rootDir = tempDir.toFile()
        val recorded = mutableListOf<RecordedExec>()
        val execOperations = recordingExecOperations(recorded)

        GenerateLockfilesTask.generateLockfiles(
            execOperations = execOperations,
            rootProjectDir = rootDir,
            gradlewExecutableName = "gradlew",
            subprojectPaths = listOf(":app", ":features:login", ":path_provider_android")
        )

        val expectedGradlew = File(rootDir, "gradlew").absolutePath
        assertEquals(
            listOf(
                RecordedExec(rootDir, expectedGradlew, listOf(":app:dependencies", "--write-locks")),
                RecordedExec(rootDir, expectedGradlew, listOf(":features:login:dependencies", "--write-locks")),
                RecordedExec(rootDir, expectedGradlew, listOf(":path_provider_android:dependencies", "--write-locks"))
            ),
            recorded
        )
    }

    @Test
    fun `generateLockfiles resolves platform-specific gradlew executable name`(
        @TempDir tempDir: Path
    ) {
        val rootDir = tempDir.toFile()
        val recorded = mutableListOf<RecordedExec>()
        val execOperations = recordingExecOperations(recorded)

        GenerateLockfilesTask.generateLockfiles(
            execOperations = execOperations,
            rootProjectDir = rootDir,
            gradlewExecutableName = "gradlew.bat",
            subprojectPaths = listOf(":app")
        )

        assertEquals(
            listOf(
                RecordedExec(
                    rootDir,
                    File(rootDir, "gradlew.bat").absolutePath,
                    listOf(":app:dependencies", "--write-locks")
                )
            ),
            recorded
        )
    }

    @Test
    fun `generateLockfiles does not invoke execOperations when subprojectPaths is empty`(
        @TempDir tempDir: Path
    ) {
        val execOperations = mockk<ExecOperations>()

        GenerateLockfilesTask.generateLockfiles(
            execOperations = execOperations,
            rootProjectDir = tempDir.toFile(),
            gradlewExecutableName = "gradlew",
            subprojectPaths = emptyList()
        )

        verify(exactly = 0) { execOperations.exec(any()) }
    }

    @Test
    fun `generateLockfiles propagates exec failure without running remaining subprojects`(
        @TempDir tempDir: Path
    ) {
        val recorded = mutableListOf<RecordedExec>()
        val execOperations =
            recordingExecOperations(recorded) { invocationIndex ->
                if (invocationIndex == 1) {
                    throw GradleException("gradlew failed")
                }
            }

        assertThrows<GradleException> {
            GenerateLockfilesTask.generateLockfiles(
                execOperations = execOperations,
                rootProjectDir = tempDir.toFile(),
                gradlewExecutableName = "gradlew",
                subprojectPaths = listOf(":app", ":plugin_a")
            )
        }

        assertEquals(1, recorded.size)
        assertEquals(listOf(":app:dependencies", "--write-locks"), recorded.single().args)
    }

    @Test
    fun `submitWork submits a single noIsolation work item whose WorkAction executes subprojects sequentially`(
        @TempDir tempDir: Path
    ) {
        val rootDir = tempDir.toFile()
        val project = ProjectBuilder.builder().withProjectDir(rootDir).build()
        val workerExecutor = mockk<WorkerExecutor>()
        val workQueue = mockk<WorkQueue>()
        val paramsAction = slot<Action<in GenerateLockfilesWorkParameters>>()

        every { workerExecutor.noIsolation() } returns workQueue
        every {
            workQueue.submit(GenerateLockfilesWorkAction::class.java, capture(paramsAction))
        } returns Unit

        GenerateLockfilesTask.submitWork(
            workerExecutor = workerExecutor,
            rootDir = project.layout.projectDirectory,
            executableName = "gradlew",
            paths = listOf(":app", ":features:login", ":plugin_a")
        )

        verify(exactly = 1) { workerExecutor.noIsolation() }
        verify(exactly = 1) {
            workQueue.submit(GenerateLockfilesWorkAction::class.java, any())
        }

        val workParameters = project.objects.newInstance(GenerateLockfilesWorkParameters::class.java)
        paramsAction.captured.execute(workParameters)
        assertEquals(rootDir, workParameters.rootProjectDir.get().asFile)
        assertEquals("gradlew", workParameters.gradlewExecutableName.get())
        assertEquals(listOf(":app", ":features:login", ":plugin_a"), workParameters.subprojectPaths.get())

        val recorded = mutableListOf<RecordedExec>()
        val execOperations = recordingExecOperations(recorded)
        val workAction =
            object : GenerateLockfilesWorkAction(execOperations) {
                override fun getParameters(): GenerateLockfilesWorkParameters = workParameters
            }

        workAction.execute()

        val expectedGradlew = File(rootDir, "gradlew").absolutePath
        assertEquals(
            listOf(
                RecordedExec(rootDir, expectedGradlew, listOf(":app:dependencies", "--write-locks")),
                RecordedExec(rootDir, expectedGradlew, listOf(":features:login:dependencies", "--write-locks")),
                RecordedExec(rootDir, expectedGradlew, listOf(":plugin_a:dependencies", "--write-locks"))
            ),
            recorded
        )
    }

    @Test
    fun `submitWork skips worker submission when subprojectPaths is empty`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val workerExecutor = mockk<WorkerExecutor>()

        GenerateLockfilesTask.submitWork(
            workerExecutor = workerExecutor,
            rootDir = project.layout.projectDirectory,
            executableName = "gradlew",
            paths = emptyList()
        )

        verify(exactly = 0) { workerExecutor.noIsolation() }
    }

    abstract class TestGenerateLockfilesTask : GenerateLockfilesTask() {
        @get:Internal
        lateinit var testWorkerExecutor: WorkerExecutor

        override val workerExecutor: WorkerExecutor
            get() = testWorkerExecutor
    }

    @Test
    fun `task is untracked, injects WorkerExecutor, and delegates generate() through WorkerExecutor`(
        @TempDir tempDir: Path
    ) {
        assertTrue(
            GenerateLockfilesTask::class.java.isAnnotationPresent(UntrackedTask::class.java),
            "GenerateLockfilesTask must be annotated with @UntrackedTask"
        )

        val rootDir = tempDir.toFile()
        val project = ProjectBuilder.builder().withProjectDir(rootDir).build()
        val realTask =
            project.tasks
                .register(GenerateLockfilesTask.TASK_NAME, GenerateLockfilesTask::class.java)
                .get()
        assertNotNull(realTask.workerExecutor)

        val workerExecutor = mockk<WorkerExecutor>()
        val workQueue = mockk<WorkQueue>()
        val paramsAction = slot<Action<in GenerateLockfilesWorkParameters>>()
        every { workerExecutor.noIsolation() } returns workQueue
        every {
            workQueue.submit(GenerateLockfilesWorkAction::class.java, capture(paramsAction))
        } returns Unit

        val task =
            project.tasks
                .register("testGenerateLockfiles", TestGenerateLockfilesTask::class.java)
                .get()
        task.testWorkerExecutor = workerExecutor
        task.rootProjectDir.set(rootDir)
        task.gradlewExecutableName.set("gradlew")

        // Empty subproject list skips worker submission.
        task.subprojectPaths.set(emptyList())
        task.generate()
        verify(exactly = 0) { workerExecutor.noIsolation() }

        // Non-empty list submits a single sequential work item with the task's configured inputs.
        task.subprojectPaths.set(listOf(":app", ":features:login"))
        task.generate()
        verify(exactly = 1) { workerExecutor.noIsolation() }
        verify(exactly = 1) {
            workQueue.submit(GenerateLockfilesWorkAction::class.java, any())
        }

        val workParameters = project.objects.newInstance(GenerateLockfilesWorkParameters::class.java)
        paramsAction.captured.execute(workParameters)
        assertEquals(rootDir, workParameters.rootProjectDir.get().asFile)
        assertEquals("gradlew", workParameters.gradlewExecutableName.get())
        assertEquals(listOf(":app", ":features:login"), workParameters.subprojectPaths.get())
    }

    @Test
    fun `addTaskForLockfileGeneration registers lazy task across nested subprojects and skips duplicates`(
        @TempDir tempDir: Path
    ) {
        val rootProject =
            ProjectBuilder
                .builder()
                .withName("android")
                .withProjectDir(tempDir.toFile())
                .build()
        ProjectBuilder
            .builder()
            .withName("app")
            .withParent(rootProject)
            .build()
        ProjectBuilder
            .builder()
            .withName("path_provider_android")
            .withParent(rootProject)
            .build()
        val featuresProject =
            ProjectBuilder
                .builder()
                .withName("features")
                .withParent(rootProject)
                .build()
        ProjectBuilder
            .builder()
            .withName("login")
            .withParent(featuresProject)
            .build()

        var unrelatedLazyTaskConfigured = false
        rootProject.tasks.register("unrelatedLazyTask") {
            unrelatedLazyTaskConfigured = true
        }

        val plugin = FlutterPlugin()
        plugin.addTaskForLockfileGeneration(rootProject)
        // Re-registering when a second app subproject applies the plugin must be a safe no-op.
        plugin.addTaskForLockfileGeneration(rootProject)

        assertFalse(
            unrelatedLazyTaskConfigured,
            "Checking existing task names must not realize unrelated lazy tasks"
        )
        assertTrue(GenerateLockfilesTask.TASK_NAME in rootProject.tasks.names)

        val task =
            rootProject.tasks
                .named(GenerateLockfilesTask.TASK_NAME, GenerateLockfilesTask::class.java)
                .get()
        assertEquals("Generates Gradle dependency lockfiles for all subprojects.", task.description)
        assertEquals(rootProject.projectDir, task.rootProjectDir.get().asFile)
        val expectedGradlew = if (isWindows) "gradlew.bat" else "gradlew"
        assertEquals(expectedGradlew, task.gradlewExecutableName.get())
        assertEquals(
            listOf(":app", ":features", ":features:login", ":path_provider_android"),
            task.subprojectPaths.get()
        )
    }
}
