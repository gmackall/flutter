// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import com.android.build.api.dsl.ApplicationExtension
import com.android.build.api.dsl.LibraryExtension
import com.android.build.api.variant.AndroidComponentsExtension
import com.android.build.api.variant.Variant
import com.android.build.api.variant.VariantBuilder
import io.mockk.every
import io.mockk.just
import io.mockk.mockk
import io.mockk.runs
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.DomainObjectSet
import org.gradle.api.Project
import org.gradle.api.artifacts.Configuration
import org.gradle.api.artifacts.ProjectDependency
import org.gradle.api.invocation.Gradle
import org.gradle.api.logging.Logger
import org.gradle.api.provider.Provider
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.Nested
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.nio.file.Path
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class HostAppNdkVersionTest {
    @TempDir
    lateinit var tempDir: Path

    @Test
    fun `uses the NDK of the Flutter module for a host app whose NDK is not installed`() {
        val build = TestBuild(tempDir)
        val hostApp = build.addHostApp()

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        hostApp.evaluate()
        build.finishEvaluation()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) {
            hostApp.logger.lifecycle(
                "Flutter: Android NDK $HOST_APP_NDK_VERSION, which project ':app' is configured " +
                    "to use, is not installed. Using Android NDK $FLUTTER_MODULE_NDK_VERSION of the " +
                    "Flutter module instead, so that the debug symbols of native libraries such as " +
                    "libflutter.so are stripped. To remove this message, set " +
                    "`ndkVersion = \"$FLUTTER_MODULE_NDK_VERSION\"` in the android block of " +
                    "${hostApp.buildFile.path}, or install Android NDK $HOST_APP_NDK_VERSION."
            )
        }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `does not suggest editing the host app that the Flutter tool generates`() {
        val build = TestBuild(tempDir)
        val hostApp = build.addHostApp(projectDir = File(build.flutterModuleDirectory.parentFile, "app"))

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        hostApp.evaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) {
            hostApp.logger.lifecycle(
                match<String> {
                    it.endsWith("To remove this message, install Android NDK $HOST_APP_NDK_VERSION.")
                }
            )
        }
    }

    @Test
    fun `suggests editing an editable host app in an android directory next to the Flutter module`() {
        val build = TestBuild(tempDir)
        val editableAndroidDir = tempDir.resolve("my_module/android").toFile()
        build.flutterModuleDirectory = File(editableAndroidDir, "Flutter")
        val hostApp = build.addHostApp(projectDir = File(editableAndroidDir, "app"))

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        hostApp.evaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) {
            hostApp.logger.lifecycle(
                match<String> {
                    it.endsWith(
                        "To remove this message, set `ndkVersion = \"$FLUTTER_MODULE_NDK_VERSION\"` " +
                            "in the android block of ${hostApp.buildFile.path}, or install " +
                            "Android NDK $HOST_APP_NDK_VERSION."
                    )
                }
            )
        }
    }

    @Test
    fun `changes nothing before AGP finalizes the DSL of the host app`() {
        val build = TestBuild(tempDir)
        val hostApp = build.addHostApp()

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)

        hostApp.assertUnchanged()
        verify(exactly = 0) { hostApp.androidExtension.ndkVersion }
        verify(exactly = 0) { hostApp.androidComponents.finalizeDsl(any<(Any) -> Unit>()) }
    }

    @Test
    fun `reads what the finalizeDsl callbacks of the host app change`() {
        val build = TestBuild(tempDir)
        val hostAppThatInstallsItsNdk = build.addHostApp(name = "app")
        val hostAppThatChoosesAMissingNdk = build.addHostApp(name = "tv", ndkVersion = FLUTTER_MODULE_NDK_VERSION)
        val hostAppThatAddsANativeBuild = build.addHostApp(name = "wear")
        val installedNdkVersion = "26.3.11579264"
        build.installNdk(installedNdkVersion)

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        // Callbacks of the build file and of other plugins, which AGP runs in this order.
        hostAppThatInstallsItsNdk.androidComponents.finalizeDsl { hostAppThatInstallsItsNdk.ndkVersion = installedNdkVersion }
        hostAppThatChoosesAMissingNdk.androidComponents.finalizeDsl { hostAppThatChoosesAMissingNdk.ndkVersion = HOST_APP_NDK_VERSION }
        hostAppThatAddsANativeBuild.androidComponents.finalizeDsl {
            hostAppThatAddsANativeBuild.cmakePath = tempDir.resolve("CMakeLists.txt").toFile()
        }
        build.hostApps.forEach { it.evaluate() }

        assertEquals(installedNdkVersion, hostAppThatInstallsItsNdk.ndkVersion)
        verify(exactly = 0) { hostAppThatInstallsItsNdk.logger.lifecycle(any<String>()) }
        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostAppThatChoosesAMissingNdk.ndkVersion)
        verify(exactly = 1) { hostAppThatChoosesAMissingNdk.logger.lifecycle(any<String>()) }
        assertEquals(HOST_APP_NDK_VERSION, hostAppThatAddsANativeBuild.ndkVersion)
        verify(exactly = 0) { hostAppThatAddsANativeBuild.logger.lifecycle(any<String>()) }
    }

    @Test
    fun `reads the ndkVersion that the build file of the Flutter module sets`() {
        // The Flutter Gradle Plugin is applied before the build file of the Flutter module sets
        // its ndkVersion, which until then is the default of AGP.
        val build = TestBuild(tempDir, flutterModuleNdkVersion = "26.3.11579264")
        val hostApp = build.addHostApp()

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        build.flutterModuleNdkVersion = FLUTTER_MODULE_NDK_VERSION
        hostApp.evaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
    }

    @Test
    fun `aligns a host app when the module NDK has a preview revision under its base folder`() {
        val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
        build.installNdk("$FLUTTER_MODULE_NDK_VERSION-beta1", directory = "ndk/$FLUTTER_MODULE_NDK_VERSION")
        val hostApp = build.addHostApp()

        build.alignAndEvaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) { hostApp.logger.lifecycle(match<String> { it.startsWith("Flutter: Android NDK") }) }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `aligns a host app requesting a preview NDK that is not installed`() {
        val build = TestBuild(tempDir)
        val hostApp = build.addHostApp(ndkVersion = "27.0.11718014-beta1")

        build.alignAndEvaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) { hostApp.logger.lifecycle(match<String> { it.contains("27.0.11718014-beta1") }) }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `aligns a host app even when sdkDownload is false if the module NDK is already installed`() {
        val build = TestBuild(tempDir)
        build.enableSdkDownload = "false"
        val hostApp = build.addHostApp()

        build.alignAndEvaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) { hostApp.logger.lifecycle(match<String> { it.startsWith("Flutter: Android NDK") }) }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `aligns on the first build when the Flutter module will install its NDK via CMake`() {
        val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
        build.flutterModuleCmakePath = tempDir.resolve("CMakeLists.txt").toFile()
        val hostApp = build.addHostApp()

        build.alignAndEvaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) { hostApp.logger.lifecycle(match<String> { it.startsWith("Flutter: Android NDK") }) }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `aligns on the first build when the Flutter module will install its NDK via ndk-build`() {
        val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
        build.flutterModuleNdkBuildPath = tempDir.resolve("Android.mk").toFile()
        val hostApp = build.addHostApp()

        build.alignAndEvaluate()

        assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        verify(exactly = 1) { hostApp.logger.lifecycle(match<String> { it.startsWith("Flutter: Android NDK") }) }
        verify(exactly = 0) { hostApp.logger.error(any<String>()) }
    }

    @Test
    fun `skips mutating a host app that already applied AGP when a later finalizeDsl sets ndkPath or a native build`() {
        val build = TestBuild(tempDir)
        val appWithNdkPath = build.addHostApp(name = "with_ndk_path", appliesAndroidPlugin = true)
        val appWithCmake = build.addHostApp(name = "with_cmake", appliesAndroidPlugin = true)
        val appWithNdkBuild = build.addHostApp(name = "with_ndk_build", appliesAndroidPlugin = true)

        HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
        appWithNdkPath.androidComponents.finalizeDsl { appWithNdkPath.ndkPath = tempDir.resolve("custom-ndk").toString() }
        appWithCmake.androidComponents.finalizeDsl { appWithCmake.cmakePath = tempDir.resolve("CMakeLists.txt").toFile() }
        appWithNdkBuild.androidComponents.finalizeDsl { appWithNdkBuild.ndkBuildPath = tempDir.resolve("Android.mk").toFile() }
        build.hostApps.forEach { it.evaluate() }
        build.finishEvaluation()

        for (app in build.hostApps) {
            app.assertUnchanged()
            verify(exactly = 0) { app.project.afterEvaluate(any<Action<Project>>()) }
            verify(exactly = 1) { app.androidComponents.finalizeDsl(any<(Any) -> Unit>()) }
        }
    }

    @Nested
    inner class KeepsTheNdkVersion {
        @Test
        fun `of a host app whose NDK is installed`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk(HOST_APP_NDK_VERSION)

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose NDK has a matching preview revision under its base folder`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(ndkVersion = "27.0.11718014")
            build.installNdk("27.0.11718014-beta1", directory = "ndk/27.0.11718014")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app requesting a preview NDK installed under its base folder`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(ndkVersion = "27.0.11718014-beta1")
            build.installNdk("27.0.11718014 rc1", directory = "ndk/27.0.11718014")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose ndkVersion differs from the module only by a preview suffix`() {
            val build =
                TestBuild(
                    tempDir,
                    flutterModuleNdkVersion = "27.0.11718014-beta1",
                    isFlutterModuleNdkInstalled = false
                )
            val hostApp = build.addHostApp(ndkVersion = "27.0.11718014")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose NDK is the ndk-bundle of an old Android SDK`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk(HOST_APP_NDK_VERSION, directory = "ndk-bundle")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app that has a CMake build`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            hostApp.cmakePath = tempDir.resolve("CMakeLists.txt").toFile()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app that has an ndk-build build`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            hostApp.ndkBuildPath = tempDir.resolve("Android.mk").toFile()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app that sets ndkPath`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(ndkPath = tempDir.resolve("my-ndk").toString())

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app when the Flutter module sets ndkPath`() {
            // That NDK might not be in the Android SDK, where the host app would look for it.
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.flutterModuleNdkPath = tempDir.resolve("my-ndk").toString()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose build sets ndk dir in local properties`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.localPropertiesFile.writeText("ndk.dir=/my-ndk\n")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app that already uses the NDK of the Flutter module`() {
            // FlutterPluginUtils.forceNdkDownload installs that NDK, which can be during the build.
            val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
            val hostApp = build.addHostApp(ndkVersion = FLUTTER_MODULE_NDK_VERSION)

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app that has none`() {
            // AGP then uses its default NDK, whose version is unknown here.
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(ndkVersion = " ")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app when the Flutter module has none`() {
            val build = TestBuild(tempDir, flutterModuleNdkVersion = "")
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app with an unparseable ndkVersion`() {
            val build = TestBuild(tempDir)
            val apps =
                listOf("27.0", "../28.2.13676358", "not-a-version").mapIndexed { index, invalidVersion ->
                    build.addHostApp(name = "invalid_$index", ndkVersion = invalidVersion)
                }

            build.alignAndEvaluate()

            apps.forEach { it.assertUnchanged() }
        }

        @Test
        fun `of a host app whose versioned NDK matches even when ndk-bundle source properties is a directory`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk(HOST_APP_NDK_VERSION)
            File(build.sdkDirectory, "ndk-bundle/source.properties").mkdirs()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose versioned source properties is a directory even when ndk-bundle matches`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            File(build.sdkDirectory, "ndk/$HOST_APP_NDK_VERSION/source.properties").mkdirs()
            build.installNdk(HOST_APP_NDK_VERSION, directory = "ndk-bundle")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose source properties is a directory`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            File(build.sdkDirectory, "ndk/$HOST_APP_NDK_VERSION/source.properties").mkdirs()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose source properties is malformed or lacks Pkg Revision`() {
            val build = TestBuild(tempDir)
            val malformedApp = build.addHostApp(name = "malformed", ndkVersion = "27.0.12077973")
            val missingRevisionApp = build.addHostApp(name = "missing", ndkVersion = "26.3.11579264")
            File(build.sdkDirectory, "ndk/27.0.12077973/source.properties").apply {
                parentFile.mkdirs()
                writeText("Pkg.Revision = \\uZZZZ\n")
            }
            File(build.sdkDirectory, "ndk/26.3.11579264/source.properties").apply {
                parentFile.mkdirs()
                writeText("Pkg.Desc = Android NDK\n")
            }

            build.alignAndEvaluate()

            malformedApp.assertUnchanged()
            missingRevisionApp.assertUnchanged()
        }

        @Test
        fun `of a host app when ndk-bundle source properties is a directory and versioned folder is absent`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            File(build.sdkDirectory, "ndk-bundle/source.properties").mkdirs()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app whose evaluation failed even during the warning pass`() {
            val build = TestBuild(tempDir)
            val hostApp =
                build.addHostApp(
                    evaluated = true,
                    evaluationFailure = IllegalStateException("broken build file")
                )

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a Flutter app`() {
            // FlutterPluginUtils.forceNdkDownload makes sure that the NDK of a Flutter app is installed.
            val build = TestBuild(tempDir)
            val flutterApp = build.addHostApp(appliesFlutterGradlePlugin = true)

            build.alignAndEvaluate()

            flutterApp.assertUnchanged()
        }

        @Test
        fun `of an app that does not depend on the Flutter module`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(name = "my_host")
            val otherApp = build.addHostApp(name = "wear", projectDependencies = emptyList())
            val otherAppThatWasEvaluatedFirst =
                build.addHostApp(name = "benchmark", projectDependencies = listOf(":wear"), evaluated = true)

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            otherApp.assertUnchanged()
            otherAppThatWasEvaluatedFirst.assertUnchanged()
            verify(exactly = 0) { otherApp.project.providers }
            verify(exactly = 0) { otherAppThatWasEvaluatedFirst.project.providers }
        }

        @Test
        fun `of a host app when the Android SDK cannot be found`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.environment.clear()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a host app when the Android SDK is not a directory`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.environment["ANDROID_HOME"] = tempDir.resolve("no-sdk-here").toString()

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of a project whose evaluation failed`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(evaluationFailure = IllegalStateException("broken build file"))

            HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
            hostApp.evaluate()

            hostApp.assertUnchanged()
            verify(exactly = 0) { hostApp.androidComponents.finalizeDsl(any<(Any) -> Unit>()) }
        }

        @Test
        fun `of a host app whose versioned NDK folder declares a different revision`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk("26.3.11579264", directory = "ndk/$HOST_APP_NDK_VERSION")

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }

        @Test
        fun `of an app whose transitive dependency crosses incompatible build types in either evaluation order`() {
            for (wearEvaluatedFirst in listOf(false, true)) {
                val caseDir = tempDir.resolve("cross_variant_$wearEvaluatedFirst")
                val build = TestBuild(caseDir)
                val wear =
                    if (wearEvaluatedFirst) {
                        val app =
                            build.addHostApp(
                                name = "wear",
                                projectDependencies = listOf(":shared"),
                                configurationName = "releaseImplementation"
                            )
                        build.addHostApp(
                            name = "shared",
                            projectDependencies = listOf(":flutter"),
                            configurationName = "debugImplementation",
                            appliesAndroidPluginWhenEvaluated = false
                        )
                        app
                    } else {
                        build.addHostApp(
                            name = "shared",
                            projectDependencies = listOf(":flutter"),
                            configurationName = "debugImplementation",
                            appliesAndroidPluginWhenEvaluated = false
                        )
                        build.addHostApp(
                            name = "wear",
                            projectDependencies = listOf(":shared"),
                            configurationName = "releaseImplementation"
                        )
                    }

                build.alignAndEvaluate()

                wear.assertUnchanged()
            }
        }

        @Test
        fun `of a project that is not an Android app`() {
            val build = TestBuild(tempDir)
            val library = build.addHostApp(name = "feature", appliesAndroidPluginWhenEvaluated = false)

            build.alignAndEvaluate()

            library.assertUnchanged()
            verify(exactly = 0) { library.project.extensions.getByType(AndroidComponentsExtension::class.java) }
        }
    }

    @Nested
    inner class FindsInstalledNdks {
        @Test
        fun `ignores an NDK installed in a directory with another name`() {
            // AGP only probes `ndk/<baseVersion>` and `ndk-bundle`.
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk(HOST_APP_NDK_VERSION, directory = "ndk/r27")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }

        @Test
        fun `ignores an unrelated broken sibling NDK directory for both host and non-host apps`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(name = "app")
            val nonHostApp = build.addHostApp(name = "wear", projectDependencies = emptyList())
            File(build.sdkDirectory, "ndk/other/source.properties").mkdirs()

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.logger.error(any<String>()) }
            nonHostApp.assertUnchanged()
        }

        @Test
        fun `ignores an NDK directory without source properties`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            File(build.sdkDirectory, "ndk/$HOST_APP_NDK_VERSION").mkdirs()

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }

        @Test
        fun `ignores an ndk-bundle of another version`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.installNdk("21.4.7075529", directory = "ndk-bundle")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }

        @Test
        fun `ignores a blank ndkPath and a blank ndk dir`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(ndkPath = " ")
            build.localPropertiesFile.writeText("ndk.dir=\n")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }

        @Test
        fun `in the sdk dir of local properties before the environment`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            // The NDK of the host app is only in the SDK of the environment.
            build.installNdk(HOST_APP_NDK_VERSION)
            val otherSdkDirectory = tempDir.resolve("other-sdk").toFile()
            build.installNdk(FLUTTER_MODULE_NDK_VERSION, sdkDirectory = otherSdkDirectory)
            build.localPropertiesFile.writeText("sdk.dir=${otherSdkDirectory.path.replace("\\", "\\\\")}\n")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.project.providers }
        }

        @Test
        fun `in a relative sdk dir from the directory of the root project`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.environment.clear()
            build.installNdk(FLUTTER_MODULE_NDK_VERSION, sdkDirectory = File(build.rootDirectory, "tools/sdk"))
            build.localPropertiesFile.writeText("sdk.dir=tools/sdk\n")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.project.providers }
        }

        @Test
        fun `in ANDROID_SDK_ROOT`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.environment.clear()
            build.environment["ANDROID_SDK_ROOT"] = build.sdkDirectory.path

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }

        @Test
        fun `in the android home system property`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()
            build.environment.clear()
            build.systemProperties["android.home"] = build.sdkDirectory.path

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
        }
    }

    @Nested
    inner class FindsHostApps {
        @Test
        fun `aligns every app that depends on the Flutter module`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(name = "app")
            val otherHostApp = build.addHostApp(name = "tv", ndkVersion = "26.3.11579264")

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            assertEquals(FLUTTER_MODULE_NDK_VERSION, otherHostApp.ndkVersion)
            verify(exactly = 1) {
                otherHostApp.logger.lifecycle(
                    match<String> { it.contains("Android NDK 26.3.11579264, which project ':tv'") }
                )
            }
        }

        @Test
        fun `aligns an app that depends on the Flutter module through an evaluated project`() {
            val build = TestBuild(tempDir)
            val library = build.addHostApp(name = "feature", appliesAndroidPluginWhenEvaluated = false)
            val hostApp = build.addHostApp(projectDependencies = listOf(":core", ":feature"))

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.logger.error(any<String>()) }
            library.assertUnchanged()
        }

        @Test
        fun `warns about an app that depends on the Flutter module through a project that is evaluated later`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(projectDependencies = listOf(":feature"))
            val library =
                build.addHostApp(
                    name = "feature",
                    projectDependencies = emptyList(),
                    appliesAndroidPluginWhenEvaluated = false
                )

            HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
            hostApp.evaluate()
            // The build file of the library declares its dependencies.
            library.projectDependencies = listOf(":flutter")
            library.evaluate()

            // AGP has finalized the DSL of the host app.
            hostApp.assertUnchanged()

            build.finishEvaluation()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 1) { hostApp.logger.error(match<String> { it.startsWith("Warning: Android NDK") }) }
        }
    }

    @Nested
    inner class Warns {
        @Test
        fun `about a host app that was evaluated before the Flutter module`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(evaluated = true)

            HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)

            // AGP rejects DSL changes and finalizeDsl callbacks once it has finalized the DSL,
            // and Gradle rejects afterEvaluate callbacks once it has evaluated the project.
            hostApp.assertUnchanged()
            verify(exactly = 0) { hostApp.androidComponents.finalizeDsl(any<(Any) -> Unit>()) }
            verify(exactly = 0) { hostApp.project.afterEvaluate(any<Action<Project>>()) }

            build.finishEvaluation()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(
                    "Warning: Android NDK $HOST_APP_NDK_VERSION, which project ':app' is configured " +
                        "to use, is not installed. The Android Gradle Plugin needs it to strip the " +
                        "debug symbols of native libraries, so it may package libflutter.so with " +
                        "them, which makes the app much larger. To fix this, set " +
                        "`ndkVersion = \"$FLUTTER_MODULE_NDK_VERSION\"` in the android block of " +
                        "${hostApp.buildFile.path}, or install Android NDK $HOST_APP_NDK_VERSION."
                )
            }
        }

        @Test
        fun `with the ndkVersion that the Flutter module has once every project is evaluated`() {
            // The Flutter Gradle Plugin is applied before the build file of the Flutter module
            // sets its ndkVersion, which until then is the default of AGP.
            val build = TestBuild(tempDir, flutterModuleNdkVersion = HOST_APP_NDK_VERSION)
            val hostApp = build.addHostApp(evaluated = true)

            HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
            build.flutterModuleNdkVersion = FLUTTER_MODULE_NDK_VERSION
            build.finishEvaluation()

            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> { it.contains("set `ndkVersion = \"$FLUTTER_MODULE_NDK_VERSION\"`") }
                )
            }
        }

        @Test
        fun `about a host app when the NDK of the Flutter module is not installed and cannot be provisioned`() {
            val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> {
                        it.endsWith(
                            "To fix this, install Android NDK $HOST_APP_NDK_VERSION, or install " +
                                "Android NDK $FLUTTER_MODULE_NDK_VERSION and set " +
                                "`ndkVersion = \"$FLUTTER_MODULE_NDK_VERSION\"` in the android " +
                                "block of ${hostApp.buildFile.path}."
                        )
                    }
                )
            }
        }

        @Test
        fun `about a host app offline when the module NDK is absent even with CMake configured`() {
            val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
            build.flutterModuleCmakePath = tempDir.resolve("CMakeLists.txt").toFile()
            build.isOffline = true
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> {
                        it.contains("or install Android NDK $FLUTTER_MODULE_NDK_VERSION and set")
                    }
                )
            }
        }

        @Test
        fun `about a host app when sdkDownload is false and the module NDK is absent even online with CMake`() {
            for (propertyValue in listOf("false", "FALSE")) {
                val caseDir = tempDir.resolve("no_sdk_download_$propertyValue")
                val build = TestBuild(caseDir, isFlutterModuleNdkInstalled = false)
                build.flutterModuleCmakePath = caseDir.resolve("CMakeLists.txt").toFile()
                build.enableSdkDownload = propertyValue
                val hostApp = build.addHostApp()

                build.alignAndEvaluate()

                assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
                verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
                verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
                verify(exactly = 1) {
                    hostApp.logger.error(
                        match<String> {
                            it.contains("or install Android NDK $FLUTTER_MODULE_NDK_VERSION and set")
                        }
                    )
                }
            }
        }

        @Test
        fun `about a host app when the module versioned NDK folder declares a different revision`() {
            val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
            build.flutterModuleCmakePath = tempDir.resolve("CMakeLists.txt").toFile()
            build.installNdk("26.3.11579264", directory = "ndk/$FLUTTER_MODULE_NDK_VERSION")
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> {
                        it.contains("or install Android NDK $FLUTTER_MODULE_NDK_VERSION and set")
                    }
                )
            }
        }

        @Test
        fun `about a host app when the module NDK exists only in a backup directory`() {
            val build = TestBuild(tempDir, isFlutterModuleNdkInstalled = false)
            build.installNdk(FLUTTER_MODULE_NDK_VERSION, directory = "ndk/backup")
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> {
                        it.contains("or install Android NDK $FLUTTER_MODULE_NDK_VERSION and set")
                    }
                )
            }
        }

        @Test
        fun `about a host app when the module NDK source properties is a directory or malformed even online with CMake`() {
            for (isDirectory in listOf(true, false)) {
                val caseDir = tempDir.resolve("module_bad_$isDirectory")
                val build = TestBuild(caseDir, isFlutterModuleNdkInstalled = false)
                build.flutterModuleCmakePath = caseDir.resolve("CMakeLists.txt").toFile()
                val sourceProperties = File(build.sdkDirectory, "ndk/$FLUTTER_MODULE_NDK_VERSION/source.properties")
                if (isDirectory) {
                    sourceProperties.mkdirs()
                } else {
                    sourceProperties.parentFile.mkdirs()
                    sourceProperties.writeText("Pkg.Revision = \\uZZZZ\n")
                }
                val hostApp = build.addHostApp()

                build.alignAndEvaluate()

                assertEquals(HOST_APP_NDK_VERSION, hostApp.ndkVersion)
                verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
                verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
                verify(exactly = 1) {
                    hostApp.logger.error(
                        match<String> {
                            it.contains("or install Android NDK $FLUTTER_MODULE_NDK_VERSION and set")
                        }
                    )
                }
            }
        }

        @Test
        fun `without mutating a host app that already applied AGP and still has a missing NDK`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(appliesAndroidPlugin = true)

            HostAppNdkVersion.alignWithFlutterModule(build.flutterModuleProject)
            hostApp.androidComponents.finalizeDsl { hostApp.ndkVersion = "26.3.11579264" }
            build.hostApps.forEach { it.evaluate() }
            build.finishEvaluation()

            assertEquals("26.3.11579264", hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.androidExtension.ndkVersion = any() }
            verify(exactly = 0) { hostApp.project.afterEvaluate(any<Action<Project>>()) }
            verify(exactly = 0) { hostApp.logger.lifecycle(any<String>()) }
            verify(exactly = 1) {
                hostApp.logger.error(match<String> { it.startsWith("Warning: Android NDK 26.3.11579264") })
            }
        }

        @Test
        fun `without telling to edit the host app that the Flutter tool generates`() {
            val build = TestBuild(tempDir)
            val hostApp =
                build.addHostApp(
                    projectDir = File(build.flutterModuleDirectory.parentFile, "app"),
                    evaluated = true
                )

            build.alignAndEvaluate()

            verify(exactly = 1) {
                hostApp.logger.error(
                    match<String> { it.endsWith("To fix this, install Android NDK $HOST_APP_NDK_VERSION.") }
                )
            }
        }

        @Test
        fun `about nothing when the host app was aligned`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp()

            build.alignAndEvaluate()

            assertEquals(FLUTTER_MODULE_NDK_VERSION, hostApp.ndkVersion)
            verify(exactly = 0) { hostApp.logger.error(any<String>()) }
        }

        @Test
        fun `about nothing when the NDK of an evaluated host app is installed`() {
            val build = TestBuild(tempDir)
            val hostApp = build.addHostApp(evaluated = true)
            build.installNdk(HOST_APP_NDK_VERSION)

            build.alignAndEvaluate()

            hostApp.assertUnchanged()
        }
    }

    /** Tests against real Gradle projects, to cover the Gradle API that reads dependencies. */
    @Nested
    inner class DeclaresDependencyOn {
        private val rootProject: Project = ProjectBuilder.builder().build()
        private val flutterModuleProject = addProject("flutter")

        private fun addProject(name: String): Project =
            ProjectBuilder
                .builder()
                .withParent(rootProject)
                .withName(name)
                .build()

        private fun Project.dependOn(
            dependencyProject: Project,
            configurationName: String = "implementation",
            transitive: Boolean = true
        ) {
            configurations.maybeCreate(configurationName)
            val dependency = dependencies.create(dependencyProject) as ProjectDependency
            dependency.isTransitive = transitive
            dependencies.add(configurationName, dependency)
        }

        @Test
        fun `is true for a direct dependency in a production runtime configuration`() {
            val runtimeConfigurations =
                listOf(
                    "implementation",
                    "api",
                    "runtimeOnly",
                    "releaseImplementation",
                    "releaseApi",
                    "freeDebugRuntimeOnly",
                    "latestReleaseImplementation"
                )
            for (configurationName in runtimeConfigurations) {
                val hostApp = addProject("app_$configurationName")
                hostApp.configurations.create("compileOnly")
                hostApp.dependencies.add("compileOnly", "androidx.appcompat:appcompat:1.7.0")
                hostApp.dependOn(flutterModuleProject, configurationName = configurationName)

                assertTrue(
                    HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject),
                    "Expected $configurationName to count as a production runtime configuration"
                )
            }
        }

        @Test
        fun `is true for a direct non-transitive dependency on the Flutter module`() {
            val hostApp = addProject("app")
            hostApp.dependOn(flutterModuleProject, transitive = false)

            assertTrue(HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject))
        }

        @Test
        fun `is false for a test, compile-only, or custom non-runtime configuration`() {
            val ignoredConfigurations =
                listOf(
                    "testImplementation",
                    "androidTestImplementation",
                    "unitTestImplementation",
                    "screenshotTestImplementation",
                    "testFixturesImplementation",
                    "compileOnly",
                    "compileOnlyApi",
                    "releaseCompileOnlyApi",
                    "annotationProcessor",
                    "myTooling"
                )
            for (configurationName in ignoredConfigurations) {
                val hostApp = addProject("app_$configurationName")
                hostApp.dependOn(flutterModuleProject, configurationName = configurationName)

                assertFalse(
                    HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject),
                    "Expected $configurationName to be ignored"
                )
            }
        }

        @Test
        fun `is false when an intermediate project only depends on the Flutter module for tests`() {
            val wear = addProject("wear")
            val shared = addProject("shared")
            wear.dependOn(shared)
            shared.dependOn(flutterModuleProject, configurationName = "testImplementation")

            assertFalse(HostAppNdkVersion.declaresDependencyOn(wear, flutterModuleProject))
        }

        @Test
        fun `is false when an intermediate project uses a variant-prefixed configuration`() {
            val wear = addProject("wear")
            val shared = addProject("shared")
            wear.dependOn(shared, configurationName = "releaseImplementation")
            shared.dependOn(flutterModuleProject, configurationName = "debugImplementation")

            assertFalse(HostAppNdkVersion.declaresDependencyOn(wear, flutterModuleProject))
        }

        @Test
        fun `is true when a variant-prefixed host dependency reaches an unqualified transitive dependency`() {
            for (intermediateConfiguration in listOf("implementation", "api", "runtimeOnly")) {
                val wear = addProject("wear_$intermediateConfiguration")
                val shared = addProject("shared_$intermediateConfiguration")
                wear.dependOn(shared, configurationName = "releaseImplementation")
                shared.dependOn(flutterModuleProject, configurationName = intermediateConfiguration)

                assertTrue(
                    HostAppNdkVersion.declaresDependencyOn(wear, flutterModuleProject),
                    "Expected $intermediateConfiguration on intermediate project to match"
                )
            }
        }

        @Test
        fun `is false when an intermediate dependency is non-transitive`() {
            val wear = addProject("wear")
            val shared = addProject("shared")
            wear.dependOn(shared, transitive = false)
            shared.dependOn(flutterModuleProject)

            assertFalse(HostAppNdkVersion.declaresDependencyOn(wear, flutterModuleProject))

            // A separate transitive edge to the same project still traverses through it.
            wear.dependOn(shared, configurationName = "releaseImplementation", transitive = true)

            assertTrue(HostAppNdkVersion.declaresDependencyOn(wear, flutterModuleProject))
        }

        @Test
        fun `is true for a dependency through other projects`() {
            val hostApp = addProject("app")
            val feature = addProject("feature")
            val core = addProject("core")
            hostApp.dependOn(feature)
            feature.dependOn(core)
            core.dependOn(flutterModuleProject)

            assertTrue(HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject))
        }

        @Test
        fun `is false without a dependency`() {
            val hostApp = addProject("app")
            val feature = addProject("feature")
            hostApp.dependOn(feature)
            // The Flutter module depending on a project does not make that project depend on it.
            flutterModuleProject.dependOn(feature)

            assertFalse(HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject))
            assertFalse(HostAppNdkVersion.declaresDependencyOn(rootProject, flutterModuleProject))
        }

        @Test
        fun `ends for projects that depend on each other`() {
            val hostApp = addProject("app")
            val feature = addProject("feature")
            hostApp.dependOn(feature)
            feature.dependOn(hostApp, configurationName = "implementation")

            assertFalse(HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject))

            feature.dependOn(flutterModuleProject)

            assertTrue(HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject))
        }

        @Test
        fun `does not resolve configurations`() {
            val hostApp = addProject("app")
            hostApp.dependOn(flutterModuleProject)

            HostAppNdkVersion.declaresDependencyOn(hostApp, flutterModuleProject)

            // Gradle rejects new dependencies for a configuration that was resolved.
            hostApp.dependencies.add("implementation", "androidx.appcompat:appcompat:1.7.0")
        }
    }

    /**
     * A mocked Gradle build, as it is when the Flutter Gradle Plugin is applied to the Flutter
     * module: Gradle is evaluating the Flutter module from an `afterEvaluate` callback of the
     * root project, where `module_plugin_loader.gradle` makes every project depend on it.
     *
     * The Android SDK of the build, which the `ANDROID_HOME` environment variable points to,
     * contains the NDK of the Flutter module unless [isFlutterModuleNdkInstalled] is false.
     */
    private class TestBuild(
        tempDir: Path,
        var flutterModuleNdkVersion: String = FLUTTER_MODULE_NDK_VERSION,
        isFlutterModuleNdkInstalled: Boolean = true
    ) {
        val sdkDirectory: File = tempDir.resolve("sdk").toFile()
        val rootDirectory: File = tempDir.resolve("host").toFile()
        val localPropertiesFile = File(rootDirectory, "local.properties")
        var flutterModuleDirectory: File = tempDir.resolve("my_module/.android/Flutter").toFile()
        var flutterModuleNdkPath: String? = null
        var flutterModuleCmakePath: File? = null
        var flutterModuleNdkBuildPath: File? = null
        var isOffline: Boolean = false
        var enableSdkDownload: String? = null
        val environment = mutableMapOf("ANDROID_HOME" to sdkDirectory.path)
        val systemProperties = mutableMapOf<String, String>()
        val rootProject: Project = mockk()
        val flutterModuleProject: Project = mockk()
        val hostApps = mutableListOf<HostApp>()
        private val projects = mutableMapOf(":" to rootProject, ":flutter" to flutterModuleProject)
        private val projectsEvaluatedCallbacks = mutableListOf<Action<Gradle>>()

        init {
            rootDirectory.mkdirs()
            sdkDirectory.mkdirs()
            if (isFlutterModuleNdkInstalled && flutterModuleNdkVersion.isNotBlank()) {
                installNdk(FLUTTER_MODULE_NDK_VERSION)
            }

            every { rootProject.allprojects(any<Action<Project>>()) } answers {
                projects.values.toList().forEach { firstArg<Action<Project>>().execute(it) }
            }
            every { rootProject.file(any<String>()) } answers {
                File(firstArg<String>()).let { if (it.isAbsolute) it else File(rootDirectory, it.path) }
            }
            every { rootProject.state.executed } returns false
            every { rootProject.pluginManager.hasPlugin(any()) } returns false
            every { rootProject.afterEvaluate(any<Action<Project>>()) } just runs

            every { flutterModuleProject.rootProject } returns rootProject
            every { flutterModuleProject.path } returns ":flutter"
            every { flutterModuleProject.projectDir } answers { flutterModuleDirectory }
            every { flutterModuleProject.state.executed } returns false
            every { flutterModuleProject.pluginManager.hasPlugin(any()) } returns false
            every { flutterModuleProject.afterEvaluate(any<Action<Project>>()) } just runs
            every { flutterModuleProject.gradle.projectsEvaluated(capture(projectsEvaluatedCallbacks)) } just runs
            val flutterModuleAndroidExtension = mockk<LibraryExtension>()
            every { flutterModuleAndroidExtension.ndkVersion } answers { flutterModuleNdkVersion }
            every { flutterModuleAndroidExtension.ndkPath } answers { flutterModuleNdkPath }
            every { flutterModuleAndroidExtension.externalNativeBuild.cmake.path } answers { flutterModuleCmakePath }
            every { flutterModuleAndroidExtension.externalNativeBuild.ndkBuild.path } answers { flutterModuleNdkBuildPath }
            every { flutterModuleProject.extensions.findByName("android") } returns flutterModuleAndroidExtension
        }

        fun installNdk(
            ndkVersion: String,
            directory: String = "ndk/$ndkVersion",
            sdkDirectory: File = this.sdkDirectory
        ) {
            File(sdkDirectory, "$directory/source.properties").apply {
                parentFile.mkdirs()
                writeText("Pkg.Desc = Android NDK\nPkg.Revision = $ndkVersion\n")
            }
        }

        /**
         * Adds a project that Gradle has not evaluated yet, unless [evaluated], and that applies
         * the Android application plugin when Gradle evaluates it, unless
         * [appliesAndroidPluginWhenEvaluated] is false.
         *
         * [appliesAndroidPlugin] is whether the project has applied that plugin by now, which a
         * project that Gradle is evaluating can have done.
         */
        fun addHostApp(
            name: String = "app",
            ndkVersion: String = HOST_APP_NDK_VERSION,
            ndkPath: String? = null,
            projectDir: File = File(rootDirectory, name),
            projectDependencies: List<String> = listOf(":flutter"),
            configurationName: String = "implementation",
            evaluated: Boolean = false,
            evaluationFailure: Throwable? = null,
            appliesAndroidPluginWhenEvaluated: Boolean = true,
            appliesAndroidPlugin: Boolean = evaluated && appliesAndroidPluginWhenEvaluated,
            appliesFlutterGradlePlugin: Boolean = false
        ): HostApp {
            val hostApp =
                HostApp(
                    path = ":$name",
                    projectDir = projectDir,
                    ndkVersion = ndkVersion,
                    projectDependencies = projectDependencies,
                    configurationName = configurationName,
                    isEvaluated = evaluated,
                    appliesAndroidPluginWhenEvaluated = appliesAndroidPluginWhenEvaluated,
                    appliesAndroidPlugin = appliesAndroidPlugin
                )
            val project = hostApp.project
            every { project.rootProject } returns rootProject
            every { project.findProject(any<String>()) } answers { projects[firstArg<String>()] }
            every { project.state.failure } returns evaluationFailure
            every {
                project.pluginManager.hasPlugin("dev.flutter.flutter-gradle-plugin")
            } returns appliesFlutterGradlePlugin
            every { project.providers.environmentVariable(any<String>()) } answers {
                providerOf(environment[firstArg<String>()])
            }
            every { project.providers.systemProperty(any<String>()) } answers {
                providerOf(systemProperties[firstArg<String>()])
            }
            every { project.providers.gradleProperty("android.builder.sdkDownload") } answers {
                providerOf(enableSdkDownload)
            }
            every { project.gradle.startParameter.isOffline } answers { isOffline }
            hostApp.ndkPath = ndkPath

            projects[hostApp.path] = project
            hostApps.add(hostApp)
            return hostApp
        }

        /** Applies the Flutter Gradle Plugin to the Flutter module, then evaluates the other projects. */
        fun alignAndEvaluate() {
            HostAppNdkVersion.alignWithFlutterModule(flutterModuleProject)
            hostApps.filterNot { it.isEvaluated }.forEach { it.evaluate() }
            finishEvaluation()
        }

        /** Runs the `projectsEvaluated` callbacks, as Gradle does once it has evaluated every project. */
        fun finishEvaluation() {
            projectsEvaluatedCallbacks.forEach { it.execute(mockk()) }
        }

        private fun providerOf(value: String?): Provider<String> = mockk { every { orNull } returns value }
    }

    /**
     * A mocked project of a [TestBuild], whose `ndkVersion`, native build, and project
     * dependencies behave like the properties of a real project.
     */
    private class HostApp(
        val path: String,
        projectDir: File,
        var ndkVersion: String,
        var projectDependencies: List<String>,
        private val configurationName: String,
        var isEvaluated: Boolean,
        private val appliesAndroidPluginWhenEvaluated: Boolean,
        private var appliesAndroidPlugin: Boolean
    ) {
        val buildFile = File(projectDir, "build.gradle")
        var ndkPath: String? = null
        var cmakePath: File? = null
        var ndkBuildPath: File? = null
        val project: Project = mockk()
        val logger: Logger = mockk(relaxed = true)
        val androidExtension: ApplicationExtension = mockk()
        val androidComponents: AndroidComponentsExtension<Any, VariantBuilder, Variant> = mockk()
        private val initialNdkVersion = ndkVersion
        private val afterEvaluateCallbacks = mutableListOf<Action<Project>>()
        private val finalizeDslCallbacks = mutableListOf<(Any) -> Unit>()

        init {
            every { project.path } returns path
            every { project.projectDir } returns projectDir
            every { project.buildFile } returns buildFile
            every { project.logger } returns logger
            every { project.state.executed } answers { isEvaluated }
            every { project.pluginManager.hasPlugin("com.android.application") } answers { appliesAndroidPlugin }
            every { project.afterEvaluate(capture(afterEvaluateCallbacks)) } just runs
            every { project.extensions.findByName("android") } returns androidExtension
            every {
                project.extensions.getByType(AndroidComponentsExtension::class.java)
            } returns androidComponents as AndroidComponentsExtension<*, *, *>
            every { androidComponents.finalizeDsl(capture(finalizeDslCallbacks)) } just runs
            every { androidExtension.ndkVersion } answers { ndkVersion }
            every { androidExtension.ndkVersion = any() } answers { ndkVersion = firstArg() }
            every { androidExtension.ndkPath } answers { ndkPath }
            every { androidExtension.externalNativeBuild.cmake.path } answers { cmakePath }
            every { androidExtension.externalNativeBuild.ndkBuild.path } answers { ndkBuildPath }

            val configuration =
                mockk<Configuration> {
                    every { name } returns configurationName
                }
            every { configuration.dependencies.withType(ProjectDependency::class.java) } answers {
                domainObjectSetOf(
                    projectDependencies.map { dependencyPath ->
                        mockk<ProjectDependency> {
                            every { this@mockk.path } returns dependencyPath
                            every { isTransitive } returns true
                        }
                    }
                )
            }
            every { project.configurations.isEmpty() } returns false
            every { project.configurations.iterator() } answers { mutableListOf(configuration).iterator() }
        }

        /**
         * Evaluates the project as Gradle and AGP do: the build file applies its plugins, then
         * Gradle runs the `afterEvaluate` callbacks, the last of which is the one in which AGP
         * runs the `finalizeDsl` callbacks.
         */
        fun evaluate() {
            check(!isEvaluated) { "Gradle evaluates a project once" }
            appliesAndroidPlugin = appliesAndroidPluginWhenEvaluated
            afterEvaluateCallbacks.forEach { it.execute(project) }
            // A copy, because AGP rejects callbacks that are added while it runs them.
            finalizeDslCallbacks.toList().forEach { callback -> callback(androidExtension) }
            isEvaluated = true
        }

        fun assertUnchanged() {
            assertEquals(initialNdkVersion, ndkVersion)
            verify(exactly = 0) { androidExtension.ndkVersion = any() }
            verify(exactly = 0) { logger.lifecycle(any<String>()) }
            verify(exactly = 0) { logger.error(any<String>()) }
        }

        private fun domainObjectSetOf(dependencies: List<ProjectDependency>): DomainObjectSet<ProjectDependency> =
            mockk {
                every { isEmpty() } returns dependencies.isEmpty()
                every { iterator() } answers { dependencies.toMutableList().iterator() }
            }
    }

    companion object {
        private const val FLUTTER_MODULE_NDK_VERSION = "28.2.13676358"
        private const val HOST_APP_NDK_VERSION = "27.0.12077973"
    }
}
