// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import androidx.annotation.VisibleForTesting
import com.flutter.gradle.FlutterPluginConstants
import org.gradle.api.Project
import org.gradle.api.file.CopySpec
import org.gradle.api.file.FileCollection
import org.gradle.api.provider.Provider
import java.io.File

/**
 * Stateless object to contain the logic used in [FlutterTask]. Any required state should be stored
 * on [FlutterTask] instead, while any logic needed by [FlutterTask] should be added here.
 */
object FlutterTaskHelper {
    const val FLUTTER_ASSETS_INCLUDE_DIRECTORY = "flutter_assets/**"

    private val DEPENDENCY_TOKEN_REGEX = Regex("""(\\ |\S)+""")

    internal fun getOutputDirectory(flutterTask: FlutterTask): File? = flutterTask.intermediateDir

    internal fun getAssetsDirectory(flutterTask: FlutterTask): String = "${flutterTask.outputDirectory}${File.separator}flutter_assets"

    internal fun getAssets(
        project: Project,
        flutterTask: FlutterTask
    ): CopySpec =
        project.copySpec {
            from("${flutterTask.intermediateDir}")
            include(FLUTTER_ASSETS_INCLUDE_DIRECTORY) // the working dir and its files
        }

    internal fun getSnapshots(
        project: Project,
        flutterTask: FlutterTask
    ): CopySpec =
        project.copySpec {
            from("${flutterTask.intermediateDir}")
            if (flutterTask.buildMode == "release" || flutterTask.buildMode == "profile") {
                flutterTask.targetPlatformValues!!.forEach { targetArch ->
                    include("${FlutterPluginConstants.PLATFORM_ARCH_MAP[targetArch]}${File.separator}app.so")
                }
            }
        }

    @VisibleForTesting
    internal fun parseDependencies(
        depText: String,
        inputs: Boolean
    ): List<String> {
        // Dependencies file has Makefile syntax:
        //   <target> <files>: <source> <files> <separated> <by> <non-escaped space>
        val parts = depText.split(": ", limit = 2)
        if (parts.size < 2) {
            // Ignore empty or truncated depfiles lacking the Makefile ": " delimiter.
            return emptyList()
        }
        val fileString = parts[if (inputs) 1 else 0]
        // Split list of files by non-escaped (by backslash) space,
        // then replace all escaped spaces with regular spaces.
        return DEPENDENCY_TOKEN_REGEX
            .findAll(fileString)
            .map { it.value.replace("\\ ", " ") }
            .toList()
    }

    private fun readDependencies(
        flutterTask: FlutterTask,
        dependenciesFile: File,
        inputs: Boolean
    ): Provider<List<String>> {
        val regularFile = flutterTask.projectLayout.file(flutterTask.providers.provider { dependenciesFile })
        return flutterTask.providers
            .fileContents(regularFile)
            .asBytes // Not asText, which decodes with the JVM default charset; depfiles are UTF-8.
            .map { bytes -> parseDependencies(bytes.toString(Charsets.UTF_8), inputs) }
            .orElse(emptyList())
    }

    internal fun getSourceFiles(flutterTask: FlutterTask): FileCollection {
        val sources = flutterTask.objectFactory.fileCollection()
        flutterTask.getDependenciesFiles().forEach { dependenciesFile ->
            sources.from(readDependencies(flutterTask, dependenciesFile, inputs = true))
        }
        sources.from(flutterTask.projectLayout.projectDirectory.file("pubspec.yaml"))
        return sources
    }

    internal fun getOutputFiles(flutterTask: FlutterTask): FileCollection {
        val outputs = flutterTask.objectFactory.fileCollection()
        flutterTask.getDependenciesFiles().forEach { dependenciesFile ->
            outputs.from(readDependencies(flutterTask, dependenciesFile, inputs = false))
        }
        return outputs
    }

    internal fun build(flutterTask: FlutterTask) {
        flutterTask.buildBundle()
    }
}
