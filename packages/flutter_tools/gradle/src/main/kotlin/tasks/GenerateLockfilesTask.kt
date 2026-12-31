// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import org.gradle.api.DefaultTask
import org.gradle.api.file.Directory
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.provider.ListProperty
import org.gradle.api.provider.Property
import org.gradle.api.tasks.Input
import org.gradle.api.tasks.Internal
import org.gradle.api.tasks.TaskAction
import org.gradle.api.tasks.UntrackedTask
import org.gradle.process.ExecOperations
import org.gradle.workers.WorkAction
import org.gradle.workers.WorkParameters
import org.gradle.workers.WorkerExecutor
import java.io.File
import javax.inject.Inject

/** Parameters passed to [GenerateLockfilesWorkAction]. */
interface GenerateLockfilesWorkParameters : WorkParameters {
    /** Root Android project directory used as the working directory for `gradlew`. */
    val rootProjectDir: DirectoryProperty

    /** Platform-specific Gradle wrapper executable name (e.g. `gradlew` or `gradlew.bat`). */
    val gradlewExecutableName: Property<String>

    /** Gradle project paths (e.g. `:app`, `:features:login`) whose lockfiles should be written. */
    val subprojectPaths: ListProperty<String>
}

/**
 * Worker action that sequentially invokes `gradlew <subproject>:dependencies --write-locks`
 * for each configured subproject.
 */
abstract class GenerateLockfilesWorkAction
    @Inject
    constructor(
        private val execOperations: ExecOperations
    ) : WorkAction<GenerateLockfilesWorkParameters> {
        override fun execute() {
            GenerateLockfilesTask.generateLockfiles(
                execOperations = execOperations,
                rootProjectDir = parameters.rootProjectDir.get().asFile,
                gradlewExecutableName = parameters.gradlewExecutableName.get(),
                subprojectPaths = parameters.subprojectPaths.get()
            )
        }
    }

/**
 * Generates Gradle dependency lockfiles for each configured subproject by invoking the Gradle
 * wrapper's `dependencies --write-locks` task via Gradle's Worker API.
 */
@UntrackedTask(because = "Generates Gradle dependency lockfiles in place via nested Gradle invocations")
abstract class GenerateLockfilesTask : DefaultTask() {
    @get:Inject
    abstract val workerExecutor: WorkerExecutor

    /** Root Android project directory used as the working directory for `gradlew`. */
    @get:Internal
    abstract val rootProjectDir: DirectoryProperty

    /** Platform-specific Gradle wrapper executable name (e.g. `gradlew` or `gradlew.bat`). */
    @get:Input
    abstract val gradlewExecutableName: Property<String>

    /** Gradle project paths (e.g. `:app`, `:features:login`) whose lockfiles should be written. */
    @get:Input
    abstract val subprojectPaths: ListProperty<String>

    @TaskAction
    fun generate() {
        submitWork(
            workerExecutor = workerExecutor,
            rootDir = rootProjectDir.get(),
            executableName = gradlewExecutableName.get(),
            paths = subprojectPaths.get()
        )
    }

    companion object {
        internal const val TASK_NAME: String = "generateLockfiles"

        internal fun dependenciesTaskPath(subprojectPath: String): String {
            val normalized = subprojectPath.trim(':')
            return if (normalized.isEmpty()) ":dependencies" else ":$normalized:dependencies"
        }

        internal fun submitWork(
            workerExecutor: WorkerExecutor,
            rootDir: Directory,
            executableName: String,
            paths: List<String>
        ) {
            if (paths.isEmpty()) {
                return
            }
            // Submit a single sequential work item because nested gradlew calls share the checkout
            // and root buildscript-gradle.lockfile, and must fail fast on the first non-zero exit.
            workerExecutor.noIsolation().submit(GenerateLockfilesWorkAction::class.java) {
                rootProjectDir.set(rootDir)
                gradlewExecutableName.set(executableName)
                subprojectPaths.set(paths)
            }
        }

        internal fun generateLockfiles(
            execOperations: ExecOperations,
            rootProjectDir: File,
            gradlewExecutableName: String,
            subprojectPaths: List<String>
        ) {
            val gradlew = File(rootProjectDir, gradlewExecutableName).absolutePath
            subprojectPaths.forEach { subprojectPath ->
                execOperations.exec {
                    workingDir(rootProjectDir)
                    executable(gradlew)
                    args(dependenciesTaskPath(subprojectPath), "--write-locks")
                }
            }
        }
    }
}
