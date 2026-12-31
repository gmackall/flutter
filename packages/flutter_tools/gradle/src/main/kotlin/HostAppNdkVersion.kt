// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import com.android.build.api.variant.AndroidComponentsExtension
import org.gradle.api.Project
import org.gradle.api.artifacts.ProjectDependency
import java.io.File
import java.io.IOException
import java.util.Properties

/**
 * Keeps the apps that host an add-to-app Flutter module able to strip `libflutter.so`.
 *
 * `libflutter.so` ships with its debug symbols, and the Android Gradle Plugin strips them when it
 * packages an app. AGP strips with the NDK of the application project. It does not download an
 * NDK for that, and when the NDK is missing it may package the libraries as they are, which makes
 * the app much larger.
 *
 * [FlutterPluginUtils.forceNdkDownload] makes sure that an NDK is installed, but only the one
 * configured for the project that applies the Flutter Gradle Plugin. In add-to-app that project
 * is the Flutter module, an Android library, while the host app has an `ndkVersion` of its own:
 * either one from its build file or the default of its AGP version. Nothing installs that NDK.
 */
internal object HostAppNdkVersion {
    private const val ANDROID_APPLICATION_PLUGIN_ID = "com.android.application"
    private const val FLUTTER_GRADLE_PLUGIN_ID = "dev.flutter.flutter-gradle-plugin"
    private const val EPHEMERAL_MODULE_DIR_NAME = ".android"

    /** The key in `local.properties` of the directory of the Android SDK. */
    private const val PROP_SDK_DIR = "sdk.dir"

    /** The key in `local.properties` of the deprecated way to choose an NDK. */
    private const val PROP_NDK_DIR = "ndk.dir"

    /** The AGP Gradle property that controls whether AGP may download missing SDK packages. */
    private const val PROP_ENABLE_SDK_DOWNLOAD = "android.builder.sdkDownload"

    /** The key in the `source.properties` of an NDK of the version of that NDK. */
    private const val PROP_NDK_REVISION = "Pkg.Revision"

    /**
     * Matches an Android NDK revision with at least three numeric components and captures the
     * `major.minor.micro` prefix without any preview suffix, following AGP's `NdkLocator` format.
     */
    private val NDK_VERSION_REGEX =
        Regex("""^\s*([0-9]+\.[0-9]+\.[0-9]+)(?:[\s-]*(?:rc|alpha|beta|\.)[0-9]+)?\s*$""")

    private val UNQUALIFIED_RUNTIME_CONFIGURATIONS = setOf("implementation", "api", "runtimeOnly")

    private val PRODUCTION_RUNTIME_CONFIGURATION_REGEX =
        Regex("""^(?:implementation|api|runtimeOnly|.+(?:Implementation|Api|RuntimeOnly))$""")

    /** Matches `test` as a standalone segment so flavors such as `latest` are not excluded. */
    private val TEST_CONFIGURATION_REGEX =
        Regex("""(?:(?:^|_)test|Test)(?=[A-Z0-9_]|$)""")

    private enum class NdkInstallStatus {
        INSTALLED,
        NOT_INSTALLED,
        UNKNOWN
    }

    /**
     * Makes the apps that host [flutterModuleProject] use its NDK when theirs is not installed.
     *
     * A host app is an Android application project of the build that declares a production runtime
     * dependency on [flutterModuleProject], directly or transitively through other projects. It
     * keeps its `ndkVersion` when that NDK is installed, when it has a native build (AGP then
     * downloads the NDK itself), and when it chooses an NDK by path.
     *
     * The `ndkVersion` of a project is only changed when AGP has not been applied to that project
     * yet, by registering a `finalizeDsl` callback from an `afterEvaluate` callback added before
     * AGP's own. That ensures our callback runs after the `finalizeDsl` callbacks of the build
     * file and plugins of the host app.
     *
     * A host app whose NDK is still missing once Gradle has evaluated every project gets a
     * warning instead. That covers host apps that were evaluated or had already applied AGP before
     * [flutterModuleProject] was configured, host apps that depend on it through a project
     * evaluated after the host app, and builds where the module's NDK is unavailable.
     */
    fun alignWithFlutterModule(flutterModuleProject: Project) {
        flutterModuleProject.rootProject.allprojects {
            val project = this
            if (project.state.executed || project.pluginManager.hasPlugin(ANDROID_APPLICATION_PLUGIN_ID)) {
                // Once a project has been evaluated or has already applied AGP, we cannot register
                // a finalizeDsl callback guaranteed to run after the project's own (or AGP would
                // reject it). warnAboutMissingNdk checks it after evaluation.
                return@allprojects
            }
            // AGP finalizes the DSL in an afterEvaluate callback that it registers when it is
            // applied. This callback is registered before that one, so Gradle runs it first,
            // and AGP runs the finalizeDsl callback that it registers after the ones of the
            // build file and of the plugins of the project. Those set what that callback reads.
            project.afterEvaluate {
                val isAndroidApp = project.pluginManager.hasPlugin(ANDROID_APPLICATION_PLUGIN_ID)
                if (project.state.failure == null && isAndroidApp) {
                    alignWhenDslIsFinalized(project, flutterModuleProject)
                }
            }
        }

        // Every project has declared its dependencies and AGP has finalized every DSL.
        flutterModuleProject.gradle.projectsEvaluated {
            flutterModuleProject.rootProject.allprojects {
                warnAboutMissingNdk(hostAppProject = this, flutterModuleProject = flutterModuleProject)
            }
        }
    }

    private fun alignWhenDslIsFinalized(
        hostAppProject: Project,
        flutterModuleProject: Project
    ) {
        // AGP registers this extension when it is applied.
        val androidComponents =
            hostAppProject.extensions.getByType(AndroidComponentsExtension::class.java)
        // Gradle has evaluated the Flutter module by the time that AGP runs this callback.
        androidComponents.finalizeDsl { _ ->
            // The DSL can only change now, so the installed NDKs have to be found now rather
            // than in a task.
            val missingNdk =
                findMissingNdk(hostAppProject, flutterModuleProject) ?: return@finalizeDsl
            if (!missingNdk.willHaveFlutterModuleNdk) {
                // The other NDK is not known to be available either. warnAboutMissingNdk reports
                // the host app.
                return@finalizeDsl
            }
            FlutterPluginUtils.getAndroidExtension(hostAppProject).ndkVersion =
                missingNdk.flutterModuleNdkVersion
            hostAppProject.logger.lifecycle(
                alignedNdkVersionMessage(hostAppProject, flutterModuleProject, missingNdk)
            )
        }
    }

    private fun warnAboutMissingNdk(
        hostAppProject: Project,
        flutterModuleProject: Project
    ) {
        if (
            !hostAppProject.pluginManager.hasPlugin(ANDROID_APPLICATION_PLUGIN_ID) ||
            hostAppProject.state.failure != null
        ) {
            return
        }
        val missingNdk = findMissingNdk(hostAppProject, flutterModuleProject) ?: return
        // Logged as an error to be visible in the quiet mode that the Flutter tool uses.
        hostAppProject.logger.error(
            unstrippedLibrariesWarning(hostAppProject, flutterModuleProject, missingNdk)
        )
    }

    /**
     * The NDK that [hostAppProject] is configured to strip the libraries of [flutterModuleProject]
     * with, if that NDK is not installed and is not the one of [flutterModuleProject]. Null
     * otherwise, and when the Android SDK or host NDK status cannot be determined.
     */
    private fun findMissingNdk(
        hostAppProject: Project,
        flutterModuleProject: Project
    ): MissingNdk? {
        // A Flutter app makes sure that its own NDK is installed.
        if (hostAppProject.pluginManager.hasPlugin(FLUTTER_GRADLE_PLUGIN_ID)) {
            return null
        }

        val hostAppAndroidExtension = FlutterPluginUtils.getAndroidExtension(hostAppProject)
        val flutterModuleAndroidExtension = FlutterPluginUtils.getAndroidExtension(flutterModuleProject)
        val hostAppNdkVersion = hostAppAndroidExtension.ndkVersion.trim()
        val flutterModuleNdkVersion = flutterModuleAndroidExtension.ndkVersion.trim()
        val hostAppBaseNdkVersion = parseBaseNdkVersion(hostAppNdkVersion) ?: return null
        val flutterModuleBaseNdkVersion = parseBaseNdkVersion(flutterModuleNdkVersion) ?: return null
        // FlutterPluginUtils.forceNdkDownload installs the NDK of the Flutter module.
        if (hostAppBaseNdkVersion == flutterModuleBaseNdkVersion) {
            return null
        }

        // AGP downloads the NDK of a project that has a native build.
        if (hasExternalNativeBuild(hostAppAndroidExtension)) {
            return null
        }

        // An NDK that is chosen by path has to match ndkVersion, so leave both alone. When the
        // Flutter module chooses its NDK by path, that NDK might not be in the Android SDK.
        if (
            !hostAppAndroidExtension.ndkPath.isNullOrBlank() ||
            !flutterModuleAndroidExtension.ndkPath.isNullOrBlank()
        ) {
            return null
        }

        // Check dependencies before reading the filesystem or providers so unrelated apps add no
        // configuration-cache inputs.
        if (!declaresDependencyOn(hostAppProject, flutterModuleProject)) {
            return null
        }

        val localProperties =
            FlutterPluginUtils.readPropertiesIfExist(hostAppProject.rootProject.file("local.properties"))
        if (!localProperties.getProperty(PROP_NDK_DIR).isNullOrBlank()) {
            return null
        }

        val sdkDirectory = findSdkDirectory(hostAppProject, localProperties) ?: return null
        if (checkNdkInstallation(sdkDirectory, hostAppBaseNdkVersion) != NdkInstallStatus.NOT_INSTALLED) {
            return null
        }

        val flutterModuleNdkStatus = checkNdkInstallation(sdkDirectory, flutterModuleBaseNdkVersion)
        val willHaveFlutterModuleNdk =
            flutterModuleNdkStatus == NdkInstallStatus.INSTALLED ||
                (
                    flutterModuleNdkStatus == NdkInstallStatus.NOT_INSTALLED &&
                        hasExternalNativeBuild(flutterModuleAndroidExtension) &&
                        !hostAppProject.gradle.startParameter.isOffline &&
                        isSdkDownloadEnabled(hostAppProject)
                )

        return MissingNdk(
            hostAppNdkVersion = hostAppNdkVersion,
            flutterModuleNdkVersion = flutterModuleNdkVersion,
            willHaveFlutterModuleNdk = willHaveFlutterModuleNdk
        )
    }

    private fun hasExternalNativeBuild(androidExtension: AgpCommonExtensionWrapper): Boolean {
        val externalNativeBuild = androidExtension.externalNativeBuild
        return externalNativeBuild.cmake.path != null || externalNativeBuild.ndkBuild.path != null
    }

    private fun isSdkDownloadEnabled(project: Project): Boolean =
        project.providers
            .gradleProperty(PROP_ENABLE_SDK_DOWNLOAD)
            .orNull
            ?.equals("false", ignoreCase = true) != true

    private fun parseBaseNdkVersion(version: String): String? = NDK_VERSION_REGEX.matchEntire(version)?.groupValues?.get(1)

    /**
     * The directory of the Android SDK of [hostAppProject], found in the places where AGP looks
     * for it. Null if none of them has it.
     *
     * AGP has the directory in `androidComponents.sdkComponents.sdkDirectory`, but fails the build
     * when that is read and there is no Android SDK. A project can otherwise be configured
     * without one. Sources are read lazily so later environment/system providers are not recorded
     * as configuration-cache inputs when an earlier source already resolves to a directory.
     */
    private fun findSdkDirectory(
        hostAppProject: Project,
        localProperties: Properties
    ): File? =
        sequenceOf(
            { localProperties.getProperty(PROP_SDK_DIR) },
            { hostAppProject.providers.environmentVariable("ANDROID_HOME").orNull },
            { hostAppProject.providers.environmentVariable("ANDROID_SDK_ROOT").orNull },
            { hostAppProject.providers.systemProperty("android.home").orNull }
        ).mapNotNull { it() }
            .filter { it.isNotBlank() }
            // Like AGP, resolve a relative path from the directory of the root project.
            .map { hostAppProject.rootProject.file(it) }
            .firstOrNull { it.isDirectory }

    /**
     * Probes the two canonical locations where AGP looks for [baseVersion]:
     * `<sdk>/ndk/<baseVersion>/source.properties` and `<sdk>/ndk-bundle/source.properties`.
     *
     * A mismatched revision inside the versioned `ndk/<baseVersion>` directory is treated
     * conservatively as [NdkInstallStatus.UNKNOWN], while a mismatched revision in legacy
     * `ndk-bundle` is [NdkInstallStatus.NOT_INSTALLED].
     */
    private fun checkNdkInstallation(
        sdkDirectory: File,
        baseVersion: String
    ): NdkInstallStatus {
        val versionedStatus =
            checkNdkDirectory(
                ndkDirectory = File(File(sdkDirectory, "ndk"), baseVersion),
                expectedBaseVersion = baseVersion,
                mismatchStatus = NdkInstallStatus.UNKNOWN
            )
        if (versionedStatus != NdkInstallStatus.NOT_INSTALLED) {
            return versionedStatus
        }
        return checkNdkDirectory(
            ndkDirectory = File(sdkDirectory, "ndk-bundle"),
            expectedBaseVersion = baseVersion,
            mismatchStatus = NdkInstallStatus.NOT_INSTALLED
        )
    }

    private fun checkNdkDirectory(
        ndkDirectory: File,
        expectedBaseVersion: String,
        mismatchStatus: NdkInstallStatus
    ): NdkInstallStatus {
        val sourceProperties = File(ndkDirectory, "source.properties")
        if (!sourceProperties.exists()) {
            return NdkInstallStatus.NOT_INSTALLED
        }
        if (!sourceProperties.isFile) {
            return NdkInstallStatus.UNKNOWN
        }
        val revision =
            try {
                FlutterPluginUtils
                    .readPropertiesIfExist(sourceProperties)
                    .getProperty(PROP_NDK_REVISION)
            } catch (_: IOException) {
                return NdkInstallStatus.UNKNOWN
            } catch (_: IllegalArgumentException) {
                return NdkInstallStatus.UNKNOWN
            } ?: return NdkInstallStatus.UNKNOWN
        val revisionBaseVersion = parseBaseNdkVersion(revision) ?: return NdkInstallStatus.UNKNOWN
        return if (revisionBaseVersion == expectedBaseVersion) {
            NdkInstallStatus.INSTALLED
        } else {
            mismatchStatus
        }
    }

    /**
     * Whether [project] declares a production runtime dependency on [target], directly or
     * transitively through other projects of the build.
     *
     * This reads direct declarations on standard production runtime configuration names without
     * resolving any configuration (custom configurations extended by `implementation` are not
     * followed). Direct dependencies on [target] count even when `isTransitive` is false;
     * intermediate projects are only traversed when `isTransitive` is true and only through
     * unqualified `implementation`, `api`, or `runtimeOnly` configurations so variant-specific
     * edges (such as `releaseImplementation` -> `debugImplementation`) cannot be joined.
     */
    internal fun declaresDependencyOn(
        project: Project,
        target: Project,
        allowVariantConfigurations: Boolean = true,
        visitedProjectPaths: MutableSet<String> = mutableSetOf()
    ): Boolean {
        if (!visitedProjectPaths.add(project.path)) {
            return false
        }
        return project.configurations.any { configuration ->
            val matchesConfiguration =
                if (allowVariantConfigurations) {
                    isProductionRuntimeConfiguration(configuration.name)
                } else {
                    configuration.name in UNQUALIFIED_RUNTIME_CONFIGURATIONS
                }
            matchesConfiguration &&
                configuration.dependencies.withType(ProjectDependency::class.java).any { dependency ->
                    dependency.path == target.path ||
                        (
                            dependency.isTransitive &&
                                project.findProject(dependency.path)?.let { dependencyProject ->
                                    declaresDependencyOn(
                                        project = dependencyProject,
                                        target = target,
                                        allowVariantConfigurations = false,
                                        visitedProjectPaths = visitedProjectPaths
                                    )
                                } == true
                        )
                }
        }
    }

    private fun isProductionRuntimeConfiguration(configurationName: String): Boolean {
        if (
            !PRODUCTION_RUNTIME_CONFIGURATION_REGEX.matches(configurationName) ||
            configurationName.endsWith("compileOnlyApi", ignoreCase = true)
        ) {
            return false
        }
        return !TEST_CONFIGURATION_REGEX.containsMatchIn(configurationName)
    }

    private fun alignedNdkVersionMessage(
        hostAppProject: Project,
        flutterModuleProject: Project,
        missingNdk: MissingNdk
    ): String =
        "Flutter: Android NDK ${missingNdk.hostAppNdkVersion}, which project " +
            "'${hostAppProject.path}' is configured to use, is not installed. Using Android NDK " +
            "${missingNdk.flutterModuleNdkVersion} of the Flutter module instead, so that the " +
            "debug symbols of native libraries such as libflutter.so are stripped. To remove " +
            "this message, " + howToUseAnInstalledNdk(hostAppProject, flutterModuleProject, missingNdk)

    private fun unstrippedLibrariesWarning(
        hostAppProject: Project,
        flutterModuleProject: Project,
        missingNdk: MissingNdk
    ): String =
        "Warning: Android NDK ${missingNdk.hostAppNdkVersion}, which project " +
            "'${hostAppProject.path}' is configured to use, is not installed. The Android Gradle " +
            "Plugin needs it to strip the debug symbols of native libraries, so it may package " +
            "libflutter.so with them, which makes the app much larger. To fix this, " +
            howToUseAnInstalledNdk(hostAppProject, flutterModuleProject, missingNdk)

    private fun howToUseAnInstalledNdk(
        hostAppProject: Project,
        flutterModuleProject: Project,
        missingNdk: MissingNdk
    ): String {
        val installHostNdk = "install Android NDK ${missingNdk.hostAppNdkVersion}"
        // The Flutter tool generates an ephemeral host app under `.android/` next to the Flutter
        // module and overwrites it, whereas an editable `android/` host app is owned by the user.
        val hostAppParent = hostAppProject.projectDir.parentFile
        val isGeneratedHostApp =
            hostAppParent != null &&
                hostAppParent.name == EPHEMERAL_MODULE_DIR_NAME &&
                hostAppParent == flutterModuleProject.projectDir.parentFile
        if (isGeneratedHostApp) {
            return "$installHostNdk."
        }
        val setModuleNdk =
            "set `ndkVersion = \"${missingNdk.flutterModuleNdkVersion}\"` in the android " +
                "block of ${hostAppProject.buildFile.path}"
        if (!missingNdk.willHaveFlutterModuleNdk) {
            return "$installHostNdk, or install Android NDK ${missingNdk.flutterModuleNdkVersion} and $setModuleNdk."
        }
        return "$setModuleNdk, or $installHostNdk."
    }

    private data class MissingNdk(
        val hostAppNdkVersion: String,
        val flutterModuleNdkVersion: String,
        val willHaveFlutterModuleNdk: Boolean
    )
}
