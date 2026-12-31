// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import com.android.build.api.attributes.BuildTypeAttr
import com.android.build.api.dsl.ApplicationBuildType
import com.android.build.api.dsl.ApplicationExtension
import com.android.build.api.dsl.ApplicationProductFlavor
import com.android.build.api.dsl.LibraryBuildType
import com.android.build.api.dsl.LibraryExtension
import com.android.build.api.dsl.LibraryProductFlavor
import com.android.build.api.variant.AndroidComponentsExtension
import com.android.build.api.variant.Variant
import com.android.build.api.variant.VariantBuilder
import com.flutter.gradle.tasks.HostAppNdkCandidate
import com.flutter.gradle.tasks.ValidateHostAppNdkVersionTask
import io.mockk.Called
import io.mockk.Runs
import io.mockk.every
import io.mockk.just
import io.mockk.mockk
import io.mockk.mockkObject
import io.mockk.unmockkObject
import io.mockk.verify
import org.gradle.api.Action
import org.gradle.api.NamedDomainObjectContainer
import org.gradle.api.Project
import org.gradle.api.ProjectState
import org.gradle.api.artifacts.Configuration
import org.gradle.api.artifacts.ProjectDependency
import org.gradle.api.attributes.Attribute
import org.gradle.api.attributes.Usage
import org.gradle.api.invocation.Gradle
import org.gradle.api.logging.Logger
import org.gradle.api.plugins.PluginManager
import org.gradle.api.provider.Provider
import org.gradle.api.provider.ProviderFactory
import org.gradle.api.tasks.TaskProvider
import org.gradle.testfixtures.ProjectBuilder
import org.junit.jupiter.api.Assumptions.assumeTrue
import org.junit.jupiter.api.io.TempDir
import java.io.File
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Proxy
import java.nio.file.Files
import java.nio.file.Path
import java.util.Locale
import java.util.Properties
import java.util.TreeSet
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class HostAppNdkVersionCheckerTest {
    @Test
    fun `warns at error level without mutating ndkVersion or hooking finalizeDsl or sdkComponents`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir, installedNdks = listOf(FLUTTER_NDK_VERSION))
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        val app = fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION)
        app.addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        val message = fixture.singleErrorFor(":app")
        assertContains(message, MISSING_HOST_NDK_VERSION)
        assertContains(message, "':app'")
        assertContains(message, "sdkmanager \"ndk;$MISSING_HOST_NDK_VERSION\"")
        assertContains(message, "ndkVersion = \"$FLUTTER_NDK_VERSION\"")
        assertContains(message, "installed NDK of ':flutter'")
        assertContains(message, app.buildFile.path)
        app.assertStrictlyReadOnlyAndUnresolved()
    }

    @Test
    fun `register stays completely lazy across projectsEvaluated and defers all provider reads to execution`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture =
            TestBuildFixture(
                rootDir = tempDir.resolve("host").toFile(),
                environment = mapOf("ANDROID_HOME" to sdkDir.path)
            )
        val app = fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION)

        HostAppNdkVersionChecker.register(fixture.flutterProject)
        assertEquals(1, fixture.projectsEvaluatedCallbacks.size)
        assertTrue(HostAppNdkVersionChecker.TASK_NAME in fixture.realFlutterProject.tasks.names)

        // Wire a variant and ensure registerPreBuild receives the TaskProvider without realizing it.
        val registeredPreBuild = mutableListOf<TaskProvider<*>>()
        val variant =
            mockk<Variant> {
                every { lifecycleTasks.registerPreBuild(*anyVararg()) } answers {
                    firstArg<Array<*>>().filterIsInstance<TaskProvider<*>>().forEach(registeredPreBuild::add)
                }
            }
        fixture.onVariantsCallbacks.forEach { it.execute(variant) }
        assertEquals(listOf(HostAppNdkVersionChecker.TASK_NAME), registeredPreBuild.map { it.name })

        // Finalized dependency and ndkVersion added after register (before projectsEvaluated).
        app.addProjectDependency("releaseImplementation", ":flutter")
        app.configuredNdkVersion = "26.3.11579264"
        fixture.fireProjectsEvaluated()

        // Zero provider reads and zero warnings during configuration / projectsEvaluated.
        assertEquals(emptyList(), fixture.queriedEnvVars)
        assertEquals(emptyList(), fixture.queriedSystemProps)
        assertEquals(emptyList(), fixture.errorMessages)

        // Realizing the task at task-graph construction still must NOT read env/system providers.
        val task = fixture.realizeTask()
        assertEquals(1, task.candidates.get().size)
        assertEquals(emptyList(), fixture.queriedEnvVars)
        assertEquals(emptyList(), fixture.queriedSystemProps)
        assertEquals(emptyList(), fixture.errorMessages)

        // Execution time resolves SDK and emits the warning (and replays on subsequent executions).
        fixture.executeTask(task)
        assertContains(fixture.singleErrorFor(":app"), "26.3.11579264")
        assertEquals(listOf("ANDROID_HOME"), fixture.queriedEnvVars)

        fixture.executeTask(task)
        assertEquals(2, fixture.errorMessages.size)
        app.assertStrictlyReadOnlyAndUnresolved()
    }

    @Test
    fun `never realizes unrelated lazy configurations on host or intermediate projects and skips failed targets`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        val hostLazyRealized = AtomicBoolean(false)
        val featureLazyRealized = AtomicBoolean(false)
        val targetLazyRealized = AtomicBoolean(false)

        val feature = fixture.addAndroidLibrary("feature")
        feature.realProject.configurations.register("unrelatedBridgeTool") {
            featureLazyRealized.set(true)
            throw AssertionError("unrelated lazy configuration on bridge must not be realized")
        }
        feature.addProjectDependency("implementation", ":flutter")

        val lazyTargetLib = fixture.addAndroidLibrary("lazyTargetLib")
        lazyTargetLib.realProject.configurations.register("unrelatedLazyTarget") {
            targetLazyRealized.set(true)
            throw AssertionError("non-runtime targetConfiguration must not be realized")
        }

        val failedTargetLib = fixture.addAndroidLibrary("failedTargetLib", evaluationFailure = RuntimeException("boom"))
        failedTargetLib.realProject.configurations.register("releaseRuntimeElementsLazy") {
            throw AssertionError("configuration on failed target project must not be realized")
        }

        val failedAllowedTargetLib =
            fixture.addCustomNonAndroidLibrary(
                name = "failedAllowedTargetLib",
                runtimeElementsName = "unrelatedPlaceholder",
                evaluationFailure = RuntimeException("boom")
            )
        failedAllowedTargetLib.realProject.configurations.register("runtimeElements") {
            throw AssertionError("allowlisted targetConfiguration on failed project must not be realized")
        }

        val app = fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION)
        app.realProject.configurations.register("unrelatedTool") {
            hostLazyRealized.set(true)
            throw AssertionError("unrelated lazy configuration on host must not be realized")
        }
        app.realProject.configurations.register("myCustomDebugRuntimeClasspath") {
            hostLazyRealized.set(true)
            throw AssertionError("custom *DebugRuntimeClasspath outside AGP variants must not be realized")
        }
        app.addProjectDependency("implementation", ":feature")

        // Separate app without :flutter so early return cannot skip inspecting target configurations.
        val appWithTargetConfigs = fixture.addAndroidApp("appWithTargetConfigs", ndkVersion = MISSING_HOST_NDK_VERSION)
        appWithTargetConfigs.addProjectDependency("implementation", ":lazyTargetLib", targetConfiguration = "unrelatedLazyTarget")
        appWithTargetConfigs.addProjectDependency("implementation", ":failedTargetLib", targetConfiguration = "releaseRuntimeElementsLazy")
        appWithTargetConfigs.addProjectDependency("implementation", ":failedAllowedTargetLib", targetConfiguration = "runtimeElements")

        val snapshot = HostAppNdkVersionChecker.collectSnapshotSafely(fixture.flutterProject)
        // Assert sentinels BEFORE inspecting or iterating any configuration containers.
        assertFalse(hostLazyRealized.get(), "Host lazy configuration was realized")
        assertFalse(featureLazyRealized.get(), "Intermediate bridge lazy configuration was realized")
        assertFalse(targetLazyRealized.get(), "Non-runtime targetConfiguration was realized")
        assertNotNull(snapshot)
        assertEquals(listOf(":app"), snapshot.candidates.map { it.projectPath })
    }

    @Test
    fun `never evaluates provider-backed attributes on non-Android intermediates while tracking java-library bridges`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        val jvmToolchainAttrReads = AtomicInteger(0)
        val jvmVersionAttr = Attribute.of("org.gradle.jvm.version", Int::class.javaObjectType)

        val javaLib = fixture.addJavaLibrary("javaLib")
        javaLib.realProject.configurations.named("runtimeElements").configure {
            attributes.attributeProvider(
                jvmVersionAttr,
                javaLib.realProject.provider {
                    jvmToolchainAttrReads.incrementAndGet()
                    throw AssertionError("TargetJvmVersion / javaCompiler provider must not be evaluated")
                }
            )
        }
        javaLib.addProjectDependency("implementation", ":flutter")

        val unrelatedJavaLib = fixture.addJavaLibrary("unrelatedJavaLib")
        unrelatedJavaLib.realProject.configurations.named("runtimeElements").configure {
            attributes.attributeProvider(
                jvmVersionAttr,
                unrelatedJavaLib.realProject.provider {
                    jvmToolchainAttrReads.incrementAndGet()
                    throw AssertionError("Unrelated java-library toolchain provider must not be evaluated")
                }
            )
        }

        val appWithFlutter = fixture.addAndroidApp("appWithFlutter", ndkVersion = MISSING_HOST_NDK_VERSION)
        appWithFlutter.addProjectDependency("implementation", ":javaLib")
        val appWithoutFlutter = fixture.addAndroidApp("appWithoutFlutter", ndkVersion = MISSING_HOST_NDK_VERSION)
        appWithoutFlutter.addProjectDependency("implementation", ":unrelatedJavaLib")

        fixture.registerEvaluateAndRunTask()

        assertEquals(0, jvmToolchainAttrReads.get())
        assertContains(fixture.singleErrorFor(":appWithFlutter"), MISSING_HOST_NDK_VERSION)
        fixture.assertNoErrorsFor(":appWithoutFlutter")
    }

    @Test
    fun `does not join mutually exclusive variants across intermediate edges and allows second compatible visit`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        val debugOnlyFeature = fixture.addAndroidLibrary("debugOnlyFeature")
        debugOnlyFeature.addProjectDependency("debugImplementation", ":flutter")

        // Mutually exclusive: :app release -> :feature, :feature debug -> :flutter => 0 warnings.
        val mismatchedApp = fixture.addAndroidApp("mismatchedApp", ndkVersion = MISSING_HOST_NDK_VERSION)
        mismatchedApp.addProjectDependency("releaseImplementation", ":debugOnlyFeature")

        // Second compatible visit needed: release runs through :releaseOnlyFeature (no flutter in
        // release) and :bridge, while staging (fallback -> debug) hits :debugOnlyFeature -> flutter.
        val releaseFirstApp =
            fixture.addAndroidApp(
                name = "releaseFirstApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release", "staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        releaseFirstApp.addProjectDependency("implementation", ":debugOnlyFeature")

        // Shared intermediate with incompatible vs compatible flavors.
        val flavoredFeature = fixture.addAndroidLibrary("flavoredFeature", flavors = listOf("free", "paid"))
        flavoredFeature.addProjectDependency("freeReleaseImplementation", ":flutter")

        val paidOnlyApp =
            fixture.addAndroidApp("paidOnlyApp", ndkVersion = MISSING_HOST_NDK_VERSION, flavors = listOf("paid"))
        paidOnlyApp.addProjectDependency("implementation", ":flavoredFeature")

        val unflavoredApp = fixture.addAndroidApp("unflavoredApp", ndkVersion = MISSING_HOST_NDK_VERSION)
        unflavoredApp.addProjectDependency("implementation", ":flavoredFeature")

        val freeAndPaidApp =
            fixture.addAndroidApp("freeAndPaidApp", ndkVersion = MISSING_HOST_NDK_VERSION, flavors = listOf("paid", "free"))
        freeAndPaidApp.addProjectDependency("implementation", ":flavoredFeature")

        // Intermediate non-Android bridge preserves carried variant without poisoning a second
        // compatible visit on the same `runtimeElements` configuration.
        val javaBridgeToDebug = fixture.addJavaLibrary("javaBridgeToDebug")
        javaBridgeToDebug.addProjectDependency("implementation", ":debugOnlyFeature")
        val mismatchedViaJavaApp =
            fixture.addAndroidApp(
                "mismatchedViaJavaApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release")
            )
        mismatchedViaJavaApp.addProjectDependency("implementation", ":javaBridgeToDebug")
        val matchedSecondViaJavaApp =
            fixture.addAndroidApp(
                "matchedSecondViaJavaApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release", "staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        matchedSecondViaJavaApp.addProjectDependency("implementation", ":javaBridgeToDebug")

        // Incompatible build type without matchingFallbacks.
        val customBtApp =
            fixture.addAndroidApp("customBtApp", ndkVersion = MISSING_HOST_NDK_VERSION, buildTypes = listOf("qa"))
        customBtApp.addProjectDependency("implementation", ":debugOnlyFeature")

        fixture.registerEvaluateAndRunTask()

        fixture.assertNoErrorsFor(":mismatchedApp")
        fixture.assertNoErrorsFor(":mismatchedViaJavaApp")
        fixture.assertNoErrorsFor(":paidOnlyApp")
        fixture.assertNoErrorsFor(":unflavoredApp")
        fixture.assertNoErrorsFor(":customBtApp")
        assertContains(fixture.singleErrorFor(":releaseFirstApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":matchedSecondViaJavaApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":freeAndPaidApp"), MISSING_HOST_NDK_VERSION)
    }

    @Test
    fun `preserves original host variant across Android library hops, single-flavor dimensions, and empty flavorDimensions`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        // Paired fallback: app:staging -> bridge(debug fallback) -> feature(debug, staging).
        val featureDebugFlutter = fixture.addAndroidLibrary("featureDebugFlutter", buildTypes = listOf("debug", "staging"))
        featureDebugFlutter.addProjectDependency("debugImplementation", ":flutter")
        val featureStagingFlutter = fixture.addAndroidLibrary("featureStagingFlutter", buildTypes = listOf("debug", "staging"))
        featureStagingFlutter.addProjectDependency("stagingImplementation", ":flutter")

        val bridgeToDebugFeature = fixture.addAndroidLibrary("bridgeToDebugFeature", buildTypes = listOf("debug", "release"))
        bridgeToDebugFeature.addProjectDependency("implementation", ":featureDebugFlutter")
        val bridgeToStagingFeature = fixture.addAndroidLibrary("bridgeToStagingFeature", buildTypes = listOf("debug", "release"))
        bridgeToStagingFeature.addProjectDependency("implementation", ":featureStagingFlutter")

        val fallbackNegApp =
            fixture.addAndroidApp(
                "fallbackNegApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        fallbackNegApp.addProjectDependency("implementation", ":bridgeToDebugFeature")

        val fallbackPosApp =
            fixture.addAndroidApp(
                "fallbackPosApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        fallbackPosApp.addProjectDependency("implementation", ":bridgeToStagingFeature")

        // Explicit targetConfiguration="debugRuntimeElements" on bridge still preserves app:staging.
        val explicitNegApp =
            fixture.addAndroidApp(
                "explicitNegApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        explicitNegApp.addProjectDependency("implementation", ":bridgeToDebugFeature", targetConfiguration = "debugRuntimeElements")

        val explicitPosApp =
            fixture.addAndroidApp(
                "explicitPosApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("staging"),
                buildTypeFallbacks = mapOf("staging" to listOf("debug"))
            )
        explicitPosApp.addProjectDependency("implementation", ":bridgeToStagingFeature", targetConfiguration = "debugRuntimeElements")

        // freeRelease crossing an unflavored Android bridge to a flavored feature.
        val flavoredFeature =
            fixture.addAndroidLibrary("flavoredFeature", buildTypes = listOf("debug", "release"), flavors = listOf("free", "paid"))
        flavoredFeature.addProjectDependency("freeReleaseImplementation", ":flutter")
        val unflavoredBridge = fixture.addAndroidLibrary("unflavoredBridge", buildTypes = listOf("debug", "release"))
        unflavoredBridge.addProjectDependency("implementation", ":flavoredFeature")

        val freeViaUnflavoredApp =
            fixture.addAndroidApp(
                "freeViaUnflavoredApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release"),
                flavors = listOf("free")
            )
        freeViaUnflavoredApp.addProjectDependency("implementation", ":unflavoredBridge")

        val paidViaUnflavoredApp =
            fixture.addAndroidApp(
                "paidViaUnflavoredApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release"),
                flavors = listOf("paid")
            )
        paidViaUnflavoredApp.addProjectDependency("implementation", ":unflavoredBridge")

        // Single-flavor library dimension auto-matches an unflavored host (not a conflicting flavor).
        val singleFlavorFeature =
            fixture.addAndroidLibrary("singleFlavorFeature", buildTypes = listOf("release"), flavors = listOf("free"))
        singleFlavorFeature.addProjectDependency("freeReleaseImplementation", ":flutter")

        val unflavoredToSingleApp =
            fixture.addAndroidApp("unflavoredToSingleApp", ndkVersion = MISSING_HOST_NDK_VERSION, buildTypes = listOf("release"))
        unflavoredToSingleApp.addProjectDependency("implementation", ":singleFlavorFeature")

        val conflictingFlavorToSingleApp =
            fixture.addAndroidApp(
                "conflictingFlavorToSingleApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release"),
                flavors = listOf("paid")
            )
        conflictingFlavorToSingleApp.addProjectDependency("implementation", ":singleFlavorFeature")

        // Declared flavorDimensions with zero productFlavors is treated gracefully as unflavored.
        val emptyFlavorDimApp =
            fixture.addAndroidApp("emptyFlavorDimApp", ndkVersion = MISSING_HOST_NDK_VERSION, buildTypes = listOf("release"))
        emptyFlavorDimApp.androidExtension.flavorDimensions.add(FLAVOR_DIMENSION)
        emptyFlavorDimApp.addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        fixture.assertNoErrorsFor(":fallbackNegApp")
        fixture.assertNoErrorsFor(":explicitNegApp")
        fixture.assertNoErrorsFor(":paidViaUnflavoredApp")
        fixture.assertNoErrorsFor(":conflictingFlavorToSingleApp")
        assertContains(fixture.singleErrorFor(":fallbackPosApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":explicitPosApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":freeViaUnflavoredApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":unflavoredToSingleApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":emptyFlavorDimApp"), MISSING_HOST_NDK_VERSION)
    }

    @Test
    fun `respects Configuration isTransitive without poisoning a second transitive variant on a shared bucket`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        val feature = fixture.addAndroidLibrary("feature")
        feature.addProjectDependency("implementation", ":flutter")

        // releaseImplementation(:feature) with releaseRuntimeClasspath.isTransitive = false => no warning.
        val nonTransitiveReleaseApp =
            fixture.addAndroidApp(
                "nonTransitiveReleaseApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("debug", "release")
            )
        nonTransitiveReleaseApp.realProject.configurations
            .getByName("releaseRuntimeClasspath")
            .isTransitive = false
        nonTransitiveReleaseApp.addProjectDependency("releaseImplementation", ":feature")

        // Shared `implementation` bucket reached first from non-transitive `alpha` (debug) and then
        // from transitive `release` => still warns!
        val mixedTransitiveApp =
            fixture.addAndroidApp(
                "mixedTransitiveApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("debug", "release")
            )
        mixedTransitiveApp.realProject.configurations
            .getByName("debugRuntimeClasspath")
            .isTransitive = false
        mixedTransitiveApp.addProjectDependency("implementation", ":feature")

        // Both roots non-transitive on direct :flutter dependency => still warns (direct match).
        val directNonTransitiveConfigApp =
            fixture.addAndroidApp(
                "directNonTransitiveConfigApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release")
            )
        directNonTransitiveConfigApp.realProject.configurations
            .getByName("releaseRuntimeClasspath")
            .isTransitive = false
        directNonTransitiveConfigApp.addProjectDependency("implementation", ":flutter")

        // Intermediate library's releaseRuntimeElements.isTransitive = false keeps its direct
        // dependency (:feature) but stops before :feature's transitive dependency (:flutter),
        // matching Gradle's resolution semantics.
        val nonTransitiveLib = fixture.addAndroidLibrary("nonTransitiveLib", buildTypes = listOf("release"))
        nonTransitiveLib.realProject.configurations
            .getByName("releaseRuntimeElements")
            .isTransitive = false
        nonTransitiveLib.addProjectDependency("implementation", ":feature")
        val viaNonTransitiveLibApp =
            fixture.addAndroidApp(
                "viaNonTransitiveLibApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release")
            )
        viaNonTransitiveLibApp.addProjectDependency("implementation", ":nonTransitiveLib")

        // When the non-transitive intermediate library depends directly on :flutter, Gradle still
        // includes :flutter, so the host app still warns.
        val nonTransitiveLibDirect = fixture.addAndroidLibrary("nonTransitiveLibDirect", buildTypes = listOf("release"))
        nonTransitiveLibDirect.realProject.configurations
            .getByName("releaseRuntimeElements")
            .isTransitive = false
        nonTransitiveLibDirect.addProjectDependency("implementation", ":flutter")
        val viaNonTransitiveLibDirectApp =
            fixture.addAndroidApp(
                "viaNonTransitiveLibDirectApp",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                buildTypes = listOf("release")
            )
        viaNonTransitiveLibDirectApp.addProjectDependency("implementation", ":nonTransitiveLibDirect")

        fixture.registerEvaluateAndRunTask()

        fixture.assertNoErrorsFor(":nonTransitiveReleaseApp")
        fixture.assertNoErrorsFor(":viaNonTransitiveLibApp")
        assertContains(fixture.singleErrorFor(":viaNonTransitiveLibDirectApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":mixedTransitiveApp"), MISSING_HOST_NDK_VERSION)
        assertContains(fixture.singleErrorFor(":directNonTransitiveConfigApp"), MISSING_HOST_NDK_VERSION)
    }

    @Test
    fun `collectSnapshotSafely catches unexpected exceptions without aborting the build`(
        @TempDir tempDir: Path
    ) {
        val failingProject =
            mockk<Project> {
                every { state.failure } returns null
                every { extensions.findByName("android") } throws IllegalStateException("unexpected")
                every { logger.debug(any<String>(), any<Throwable>()) } just Runs
            }
        assertNull(HostAppNdkVersionChecker.collectSnapshotSafely(failingProject))
        verify(exactly = 1) { failingProject.logger.debug(any<String>(), any<IllegalStateException>()) }
    }

    @Test
    fun `suggests installing and aligning when Flutter module NDK is also not installed`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        val app = fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION)
        app.addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        val message = fixture.singleErrorFor(":app")
        assertContains(message, "install Android NDK $MISSING_HOST_NDK_VERSION")
        assertContains(message, "install Android NDK $FLUTTER_NDK_VERSION and set `ndkVersion = \"$FLUTTER_NDK_VERSION\"`")
        assertContains(message, app.buildFile.path)
        app.assertStrictlyReadOnlyAndUnresolved()
    }

    @Test
    fun `omits alignment suggestion when Flutter module ndkVersion is blank`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile(), flutterNdkVersion = "   ")
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        val app = fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION)
        app.addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        val message = fixture.singleErrorFor(":app")
        assertContains(message, "install Android NDK $MISSING_HOST_NDK_VERSION")
        assertFalse(message.contains("ndkVersion = \""), "Unexpected alignment hint: $message")
    }

    @Test
    fun `distinguishes generated dot-android host app and warns against editing it`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir, installedNdks = listOf(FLUTTER_NDK_VERSION))
        val ephemeralRoot = tempDir.resolve("my_module").resolve(".android").toFile()
        val fixture =
            TestBuildFixture(
                rootDir = ephemeralRoot,
                flutterDir = File(ephemeralRoot, "Flutter")
            )
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        val app =
            fixture.addAndroidApp(
                name = "app",
                ndkVersion = MISSING_HOST_NDK_VERSION,
                projectDir = File(ephemeralRoot, "app")
            )
        app.addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        val message = fixture.singleErrorFor(":app")
        assertContains(message, "install Android NDK $MISSING_HOST_NDK_VERSION")
        assertContains(message, "Do not edit ${app.buildFile.path} directly")
        assertContains(message, "flutter pub get")
        assertFalse(message.contains("ndkVersion = \""), "Should not tell users to edit .android/app/build.gradle: $message")
    }

    @Test
    fun `treats editable android host app and non-dot-android sibling app as user-owned`(
        @TempDir tempDir: Path
    ) {
        val moduleRoot = tempDir.resolve("my_module").toFile()
        val ephemeralFlutterDir = File(moduleRoot, ".android/Flutter")
        val editableFixture =
            TestBuildFixture(
                rootDir = File(moduleRoot, "android"),
                flutterDir = ephemeralFlutterDir
            )
        val editableApp = editableFixture.addAndroidApp("app", projectDir = File(moduleRoot, "android/app"))
        assertFalse(HostAppNdkVersionChecker.isGeneratedHostApp(editableApp.project, editableFixture.flutterProject))

        val siblingRoot = tempDir.resolve("sibling_host").toFile()
        val siblingFixture =
            TestBuildFixture(
                rootDir = siblingRoot,
                flutterDir = File(siblingRoot, "Flutter")
            )
        val siblingApp = siblingFixture.addAndroidApp("app", projectDir = File(siblingRoot, "app"))
        assertFalse(HostAppNdkVersionChecker.isGeneratedHostApp(siblingApp.project, siblingFixture.flutterProject))

        val otherDotAndroidApp =
            siblingFixture.addAndroidApp("other", projectDir = tempDir.resolve("other/.android/app").toFile())
        assertFalse(HostAppNdkVersionChecker.isGeneratedHostApp(otherDotAndroidApp.project, editableFixture.flutterProject))
    }

    @Test
    fun `skips when host NDK matches Flutter module NDK or is blank or is installed`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir, installedNdks = listOf("26.3.11579264"))
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        fixture.addAndroidApp("matching", ndkVersion = FLUTTER_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("blank", ndkVersion = "   ").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("installed", ndkVersion = "26.3.11579264").addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        assertEquals(emptyList(), fixture.errorMessages)
    }

    @Test
    fun `skips legacy ndk-bundle when Pkg Revision matches and warns when it differs`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        writeSourceProperties(File(sdkDir, "ndk-bundle"), "25.2.9519653")
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        fixture.addAndroidApp("matchesLegacy", ndkVersion = "25.2.9519653").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("missesLegacy", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        fixture.assertNoErrorsFor(":matchesLegacy")
        assertContains(fixture.singleErrorFor(":missesLegacy"), MISSING_HOST_NDK_VERSION)
    }

    @Test
    fun `does not scan siblings and returns UNKNOWN immediately on canonical folder revision mismatch`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        // Wrong folder name with matching Pkg.Revision must NOT be scanned.
        writeSourceProperties(File(sdkDir, "ndk/unrelated-folder"), MISSING_HOST_NDK_VERSION)
        // Broken unrelated sibling (source.properties is a directory) must NOT affect or crash probes.
        File(sdkDir, "ndk/broken-sibling/source.properties").mkdirs()
        // Canonical folder with a different valid Pkg.Revision returns UNKNOWN immediately without
        // falling through to a matching legacy ndk-bundle.
        writeSourceProperties(File(sdkDir, "ndk/26.1.10909125"), "26.0.0")
        writeSourceProperties(File(sdkDir, "ndk-bundle"), "26.1.10909125")
        // Preview suffix in Pkg.Revision matches the base revision per AGP's NdkLocatorKt.
        writeSourceProperties(File(sdkDir, "ndk/27.0.11718014"), "27.0.11718014-beta1")

        assertEquals(
            HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN,
            HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "26.1.10909125")
        )

        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        fixture.addAndroidApp("siblingOnly", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("wrongRevision", ndkVersion = "26.1.10909125").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("previewInstalled", ndkVersion = "27.0.11718014").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidApp("previewRequested", ndkVersion = "27.0.11718014-beta1").addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        assertContains(fixture.singleErrorFor(":siblingOnly"), MISSING_HOST_NDK_VERSION)
        fixture.assertNoErrorsFor(":wrongRevision")
        fixture.assertNoErrorsFor(":previewInstalled")
        fixture.assertNoErrorsFor(":previewRequested")
    }

    @Test
    fun `parses NDK revisions strictly per AGP rules, skips malformed versions, and uses base revision in sdkmanager`(
        @TempDir tempDir: Path
    ) {
        val invalidVersions =
            listOf(
                "",
                "   ",
                "27",
                "27.0",
                "invalid",
                "27.0.12077973-",
                "27.0.12077973-foo",
                "27.0.12077973-beta",
                "27.0.999999999999",
                "27.0.1-rc999999999999",
                "../27.0.1"
            )
        for (invalid in invalidVersions) {
            assertNull(HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull(invalid), "Expected null for '$invalid'")
        }
        assertEquals("27.0.11718014", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("27.0.11718014rc1"))
        assertEquals("27.0.11718014", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("27.0.11718014beta1"))
        assertEquals("27.0.11718014", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("27.0.11718014alpha1"))
        assertEquals("27.0.11718014", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("27.0.11718014.1"))
        assertEquals("27.0.11718014", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("27.0.11718014 rc1"))
        assertEquals("27.0.12077973", HostAppNdkVersionChecker.parseBaseNdkRevisionOrNull("027.00.12077973"))

        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        writeSourceProperties(File(sdkDir, "ndk/27.0.12077973"), "27.0.12077973")
        writeSourceProperties(File(sdkDir, "ndk/27.0.11718014"), "27.0.11718014rc1")
        writeSourceProperties(File(sdkDir, "ndk/27.0.11718015"), "27.0.11718015.1")
        writeSourceProperties(File(sdkDir, "ndk/27.0.11718016"), "27.0")

        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.INSTALLED, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "027.00.12077973"))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.INSTALLED, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.11718014"))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.INSTALLED, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.11718015"))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.11718016"))
        writeSourceProperties(File(sdkDir, "ndk-bundle"), "27.0")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.99999999"))

        // Malformed host ndkVersion is skipped without warning or reading providers.
        val malformedOnlyFixture =
            TestBuildFixture(
                rootDir = tempDir.resolve("hostMalformed").toFile(),
                environment = mapOf("ANDROID_HOME" to sdkDir.path)
            )
        for ((name, ver) in listOf(
            "twoPart" to "27.0",
            "onePart" to "27",
            "word" to "invalid",
            "badSuffix" to "27.0.12077973-foo",
            "danglingBeta" to "27.0.12077973-beta"
        )) {
            malformedOnlyFixture.addAndroidApp(name, ndkVersion = ver).addProjectDependency("implementation", ":flutter")
        }
        malformedOnlyFixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), malformedOnlyFixture.errorMessages)
        assertEquals(emptyList(), malformedOnlyFixture.queriedEnvVars)
        assertEquals(emptyList(), malformedOnlyFixture.queriedSystemProps)

        // Missing preview version uses normalized 3-part base revision in sdkmanager command.
        val emptySdk = createSdkDir(tempDir.resolve("emptyWrap"))
        val previewMissingFixture = TestBuildFixture(tempDir.resolve("hostPreviewMissing").toFile())
        previewMissingFixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(emptySdk)}\n")
        previewMissingFixture.addAndroidApp("app", ndkVersion = "27.0.11718014-beta1").addProjectDependency("implementation", ":flutter")
        previewMissingFixture.registerEvaluateAndRunTask()
        val previewMsg = previewMissingFixture.singleErrorFor(":app")
        assertContains(previewMsg, "27.0.11718014-beta1 (base revision 27.0.11718014)")
        assertContains(previewMsg, "sdkmanager \"ndk;27.0.11718014\"")
        assertFalse(previewMsg.contains("sdkmanager \"ndk;27.0.11718014-beta1\""))

        // Malformed Flutter module ndkVersion omits the alignment suggestion.
        val malformedModuleFixture =
            TestBuildFixture(tempDir.resolve("hostMalformedMod").toFile(), flutterNdkVersion = "28.2")
        malformedModuleFixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(emptySdk)}\n")
        malformedModuleFixture
            .addAndroidApp(
                "app",
                ndkVersion = MISSING_HOST_NDK_VERSION
            ).addProjectDependency("implementation", ":flutter")
        malformedModuleFixture.registerEvaluateAndRunTask()
        val modMsg = malformedModuleFixture.singleErrorFor(":app")
        assertContains(modMsg, "sdkmanager \"ndk;$MISSING_HOST_NDK_VERSION\"")
        assertFalse(modMsg.contains("ndkVersion = \""), "Unexpected alignment hint: $modMsg")
    }

    @Test
    fun `matches flavored build type configurations using Locale US under Turkish default locale`(
        @TempDir tempDir: Path
    ) {
        val previousLocale = Locale.getDefault()
        Locale.setDefault(Locale.forLanguageTag("tr-TR"))
        try {
            val sdkDir = createSdkDir(tempDir, installedNdks = listOf(FLUTTER_NDK_VERSION))
            val fixture = TestBuildFixture(tempDir.resolve("hostTr").toFile())
            fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
            val app =
                fixture.addAndroidApp(
                    name = "app",
                    ndkVersion = MISSING_HOST_NDK_VERSION,
                    buildTypes = listOf("debug", "release", "internal"),
                    flavors = listOf("free")
                )
            app.addProjectDependency("freeInternalImplementation", ":flutter")

            fixture.registerEvaluateAndRunTask()

            assertContains(fixture.singleErrorFor(":app"), MISSING_HOST_NDK_VERSION)
            app.assertStrictlyReadOnlyAndUnresolved()
        } finally {
            Locale.setDefault(previousLocale)
        }
    }

    @Test
    fun `treats malformed, missing-revision, directory, and traversal metadata as unknown`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }

        File(sdkDir, "ndk/27.0.1").mkdirs()
        File(sdkDir, "ndk/27.0.1/source.properties").writeText("Pkg.Revision = \\uZZZZ\n")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.1"))

        File(sdkDir, "ndk/27.0.2").mkdirs()
        File(sdkDir, "ndk/27.0.2/source.properties").writeBytes(byteArrayOf(0xFF.toByte(), 0xFE.toByte()))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.2"))

        File(sdkDir, "ndk/27.0.3").mkdirs()
        File(sdkDir, "ndk/27.0.3/source.properties").writeText("Pkg.Desc = Android NDK\n")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.3"))

        File(sdkDir, "ndk/27.0.4/source.properties").mkdirs()
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.4"))

        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "../outside"))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27\\..\\outside"))
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, ".."))

        // Malformed side-by-side falls through to a valid matching legacy ndk-bundle (matching AGP).
        writeSourceProperties(File(sdkDir, "ndk-bundle"), "27.0.1")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.INSTALLED, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.1"))

        // Malformed ndk-bundle makes an absent side-by-side version UNKNOWN (not MISSING).
        File(sdkDir, "ndk-bundle/source.properties").writeText("Pkg.Revision = \\uZZZZ\n")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "29.9.9"))

        // Valid side-by-side short-circuits and still reports INSTALLED despite malformed ndk-bundle.
        writeSourceProperties(File(sdkDir, "ndk/29.9.9"), "29.9.9")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.INSTALLED, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "29.9.9"))
    }

    @Test
    fun `treats dangling symlink source properties as unknown when symlinks are supported`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        File(sdkDir, "ndk/27.0.5").mkdirs()
        val linkCreated =
            runCatching {
                Files.createSymbolicLink(
                    File(sdkDir, "ndk/27.0.5/source.properties").toPath(),
                    File(sdkDir, "ndk/27.0.5/does-not-exist").toPath()
                )
            }.isSuccess
        assumeTrue(linkCreated, "Symbolic links are not supported on this host")
        assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.5"))
    }

    @Test
    fun `treats unreadable source properties file and parent directory as unknown without throwing`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
        val propsFile = File(sdkDir, "ndk/27.0.9/source.properties")
        propsFile.parentFile.mkdirs()
        propsFile.writeText("Pkg.Revision = 27.0.9\n")
        assumeTrue(propsFile.setReadable(false, false))
        assumeTrue(!Files.isReadable(propsFile.toPath()))
        try {
            assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.9"))
        } finally {
            propsFile.setReadable(true, true)
        }

        val versionDir = File(sdkDir, "ndk/27.0.10").apply { mkdirs() }
        File(versionDir, "source.properties").writeText("Pkg.Revision = 27.0.10\n")
        assumeTrue(versionDir.setExecutable(false, false) && versionDir.setReadable(false, false))
        assumeTrue(!Files.isReadable(File(versionDir, "source.properties").toPath()))
        try {
            assertEquals(HostAppNdkVersionChecker.NdkProbeResult.UNKNOWN, HostAppNdkVersionChecker.probeNdkVersion(sdkDir, "27.0.10"))
        } finally {
            versionDir.setExecutable(true, true)
            versionDir.setReadable(true, true)
        }
    }

    @Test
    fun `skips apps with externalNativeBuild, ndkPath, FGP plugin, failed state, or module ndkPath or ndk dir`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        fixture.addAndroidApp("cmake", ndkVersion = MISSING_HOST_NDK_VERSION).apply {
            cmakePath = File("CMakeLists.txt")
            addProjectDependency("implementation", ":flutter")
        }
        fixture.addAndroidApp("ndkBuild", ndkVersion = MISSING_HOST_NDK_VERSION).apply {
            ndkBuildPath = File("Android.mk")
            addProjectDependency("implementation", ":flutter")
        }
        fixture
            .addAndroidApp("ndkPath", ndkVersion = MISSING_HOST_NDK_VERSION, ndkPath = "/custom/ndk")
            .addProjectDependency("implementation", ":flutter")
        fixture
            .addAndroidApp("fgpApp", ndkVersion = MISSING_HOST_NDK_VERSION, appliesFlutterGradlePlugin = true)
            .addProjectDependency("implementation", ":flutter")
        fixture
            .addAndroidApp("failedApp", ndkVersion = MISSING_HOST_NDK_VERSION, evaluationFailure = RuntimeException("eval"))
            .addProjectDependency("implementation", ":flutter")
        fixture
            .addAndroidApp("nonAndroid", ndkVersion = MISSING_HOST_NDK_VERSION, appliesAndroidApplicationPlugin = false)
            .addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), fixture.errorMessages)

        val moduleNdkPathFixture = TestBuildFixture(tempDir.resolve("host2").toFile(), flutterNdkPath = "/mod/ndk")
        moduleNdkPathFixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        moduleNdkPathFixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        moduleNdkPathFixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), moduleNdkPathFixture.errorMessages)

        val failedModuleFixture = TestBuildFixture(tempDir.resolve("host3").toFile(), flutterFailure = RuntimeException("boom"))
        failedModuleFixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        failedModuleFixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        assertNull(HostAppNdkVersionChecker.collectSnapshotSafely(failedModuleFixture.flutterProject))

        val ndkDirFixture = TestBuildFixture(tempDir.resolve("host4").toFile())
        ndkDirFixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\nndk.dir=/legacy/ndk\n")
        ndkDirFixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        ndkDirFixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), ndkDirFixture.errorMessages)

        val badLocalPropsFixture = TestBuildFixture(tempDir.resolve("host5").toFile())
        badLocalPropsFixture.writeLocalProperties("sdk.dir=\\uZZZZ\n")
        badLocalPropsFixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        badLocalPropsFixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), badLocalPropsFixture.errorMessages)

        val dirLocalPropsFixture = TestBuildFixture(tempDir.resolve("host6").toFile())
        File(dirLocalPropsFixture.rootDir, "local.properties").mkdirs()
        dirLocalPropsFixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        dirLocalPropsFixture.registerEvaluateAndRunTask()
        assertEquals(emptyList(), dirLocalPropsFixture.errorMessages)
    }

    @Test
    fun `does not skip when root local properties ndk dir is blank`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\nndk.dir=   \n")
        fixture.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        assertContains(fixture.singleErrorFor(":app"), MISSING_HOST_NDK_VERSION)
    }

    @Test
    fun `inspects only credible production runtime configurations and skips test and custom configs`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        val testOnly = fixture.addAndroidApp("testOnly").apply { addProjectDependency("testImplementation", ":flutter") }
        val androidTestOnly =
            fixture
                .addAndroidApp(
                    "androidTestOnly"
                ).apply { addProjectDependency("androidTestImplementation", ":flutter") }
        val screenshotTestOnly =
            fixture.addAndroidApp("screenshotTestOnly").apply {
                addProjectDependency("screenshotTestImplementation", ":flutter")
            }
        val testFixturesOnly =
            fixture
                .addAndroidApp(
                    "testFixturesOnly"
                ).apply { addProjectDependency("testFixturesImplementation", ":flutter") }
        val compileOnly = fixture.addAndroidApp("compileOnly").apply { addProjectDependency("compileOnly", ":flutter") }
        val customNonRuntime =
            fixture.addAndroidApp("customNonRuntime").apply {
                realProject.configurations.create("myCustomTool")
                addProjectDependency("myCustomTool", ":flutter")
            }
        val fakeRuntimeNamed =
            fixture.addAndroidApp("fakeRuntimeNamed").apply {
                realProject.configurations.create("myToolRuntimeClasspath") {
                    isCanBeResolved = true
                    isCanBeConsumed = false
                    attributes.attribute(
                        Usage.USAGE_ATTRIBUTE,
                        realProject.objects.named(Usage::class.java, Usage.JAVA_RUNTIME)
                    )
                }
                addProjectDependency("myToolRuntimeClasspath", ":flutter")
            }
        val nonRuntimeTargetConfig =
            fixture.addAndroidApp("nonRuntimeTargetConfig").apply {
                fixture.realFlutterProject.configurations.maybeCreate("archives")
                addProjectDependency("implementation", ":flutter", targetConfiguration = "archives")
            }

        val runtimeOnly = fixture.addAndroidApp("runtimeOnly").apply { addProjectDependency("releaseRuntimeOnly", ":flutter") }
        val flavored =
            fixture.addAndroidApp("flavored", flavors = listOf("free")).apply {
                addProjectDependency("freeReleaseImplementation", ":flutter")
            }
        val extendedCustom =
            fixture.addAndroidApp("extendedCustom").apply {
                val sharedBucket = realProject.configurations.create("sharedDeps")
                realProject.configurations.getByName("implementation").extendsFrom(sharedBucket)
                addProjectDependency("sharedDeps", ":flutter")
            }

        fixture.registerEvaluateAndRunTask()

        listOf(
            testOnly,
            androidTestOnly,
            screenshotTestOnly,
            testFixturesOnly,
            compileOnly,
            customNonRuntime,
            fakeRuntimeNamed,
            nonRuntimeTargetConfig
        ).forEach {
            fixture.assertNoErrorsFor(it.realProject.path)
            it.assertStrictlyReadOnlyAndUnresolved()
        }
        listOf(runtimeOnly, flavored, extendedCustom).forEach {
            assertContains(fixture.singleErrorFor(it.realProject.path), MISSING_HOST_NDK_VERSION)
            it.assertStrictlyReadOnlyAndUnresolved()
        }
    }

    @Test
    fun `tracks transitive dependencies, respects ProjectDependency isTransitive, handles cycles, KMP, and testFixtures`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")

        fixture.addAndroidLibrary("feature").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidLibrary("featureTestOnly").addProjectDependency("testImplementation", ":flutter")
        fixture.addAndroidLibrary("featureCompileOnly").addProjectDependency("compileOnly", ":flutter")
        fixture
            .addAndroidLibrary(
                "failedFeature",
                evaluationFailure = RuntimeException("broken")
            ).addProjectDependency("implementation", ":flutter")
        val cycleA = fixture.addAndroidLibrary("cycleA")
        val cycleB = fixture.addAndroidLibrary("cycleB")
        cycleA.addProjectDependency("implementation", ":cycleB")
        cycleB.addProjectDependency("implementation", ":cycleA")
        fixture.addAndroidLibrary("apiFeature").addProjectDependency("api", ":flutter")
        fixture.addJavaLibrary("javaLib").addProjectDependency("implementation", ":flutter")
        fixture.addAndroidLibrary("flavoredFeature", flavors = listOf("free")).addProjectDependency("freeReleaseImplementation", ":flutter")
        fixture
            .addCustomNonAndroidLibrary(
                "kmpAndroidLib",
                "androidRuntimeElements"
            ).addProjectDependency("androidRuntimeElements", ":flutter")
        fixture.addCustomNonAndroidLibrary("kmpJvmLib", "jvmRuntimeElements").addProjectDependency("jvmRuntimeElements", ":flutter")
        fixture
            .addCustomNonAndroidLibrary(
                "otherNonAndroidLib",
                "myCustomRuntimeElements"
            ).addProjectDependency("myCustomRuntimeElements", ":flutter")

        val transitiveApp = fixture.addAndroidApp("transitiveApp").apply { addProjectDependency("implementation", ":feature") }
        val nonTransitiveApp =
            fixture.addAndroidApp("nonTransitiveApp").apply {
                addProjectDependency("implementation", ":feature", transitive = false)
            }
        val directNonTransitiveApp =
            fixture.addAndroidApp("directNonTransitiveApp").apply {
                addProjectDependency("implementation", ":flutter", transitive = false)
            }
        fixture.addAndroidLibrary("bridge").addProjectDependency("implementation", ":feature")
        val diamondApp =
            fixture.addAndroidApp("diamondApp").apply {
                addProjectDependency("implementation", ":feature", transitive = false)
                addProjectDependency("implementation", ":bridge", transitive = true)
            }
        val testDepLibApp = fixture.addAndroidApp("testDepLibApp").apply { addProjectDependency("implementation", ":featureTestOnly") }
        val compileDepLibApp =
            fixture
                .addAndroidApp(
                    "compileDepLibApp"
                ).apply { addProjectDependency("implementation", ":featureCompileOnly") }
        val failedLibApp = fixture.addAndroidApp("failedLibApp").apply { addProjectDependency("implementation", ":failedFeature") }
        val cycleApp = fixture.addAndroidApp("cycleApp").apply { addProjectDependency("implementation", ":cycleA") }
        val apiLibApp = fixture.addAndroidApp("apiLibApp").apply { addProjectDependency("implementation", ":apiFeature") }
        val javaLibApp = fixture.addAndroidApp("javaLibApp").apply { addProjectDependency("implementation", ":javaLib") }
        val flavoredFeatureApp =
            fixture.addAndroidApp("flavoredFeatureApp", flavors = listOf("free")).apply {
                addProjectDependency("implementation", ":flavoredFeature")
            }
        val kmpAndroidApp = fixture.addAndroidApp("kmpAndroidApp").apply { addProjectDependency("implementation", ":kmpAndroidLib") }
        val kmpJvmApp = fixture.addAndroidApp("kmpJvmApp").apply { addProjectDependency("implementation", ":kmpJvmLib") }
        val otherNonAndroidApp =
            fixture
                .addAndroidApp(
                    "otherNonAndroidApp"
                ).apply { addProjectDependency("implementation", ":otherNonAndroidLib") }
        val testFixturesCapApp =
            fixture.addAndroidApp("testFixturesCapApp").apply {
                addTestFixturesProjectDependency("implementation", ":feature")
            }

        fixture.addAndroidLibrary("debugOnlyFeature").addProjectDependency("debugImplementation", ":flutter")
        val releaseTargetApp =
            fixture.addAndroidApp("releaseTargetApp").apply {
                addProjectDependency("implementation", ":debugOnlyFeature", targetConfiguration = "releaseRuntimeElements")
            }
        val debugTargetApp =
            fixture.addAndroidApp("debugTargetApp").apply {
                addProjectDependency("implementation", ":debugOnlyFeature", targetConfiguration = "debugRuntimeElements")
            }
        val defaultTargetApp =
            fixture.addAndroidApp("defaultTargetApp").apply {
                fixture.realFlutterProject.configurations.maybeCreate("default")
                addProjectDependency("implementation", ":flutter", targetConfiguration = "default")
            }

        fixture.registerEvaluateAndRunTask()

        listOf(
            transitiveApp,
            directNonTransitiveApp,
            diamondApp,
            apiLibApp,
            javaLibApp,
            flavoredFeatureApp,
            kmpAndroidApp,
            kmpJvmApp,
            debugTargetApp,
            defaultTargetApp
        ).forEach {
            assertContains(fixture.singleErrorFor(it.realProject.path), MISSING_HOST_NDK_VERSION)
            it.assertStrictlyReadOnlyAndUnresolved()
        }
        listOf(
            nonTransitiveApp,
            testDepLibApp,
            compileDepLibApp,
            failedLibApp,
            cycleApp,
            testFixturesCapApp,
            releaseTargetApp,
            otherNonAndroidApp
        ).forEach {
            fixture.assertNoErrorsFor(it.realProject.path)
            it.assertStrictlyReadOnlyAndUnresolved()
        }
    }

    @Test
    fun `resolves SDK lazily with short-circuiting and relative sdk dir without falling through on invalid path`(
        @TempDir tempDir: Path
    ) {
        val relativeSdk = tempDir.resolve("rel-sdk").toFile().apply { mkdirs() }
        val envHomeSdk = tempDir.resolve("env-home-sdk").toFile().apply { mkdirs() }
        val envRootSdk = tempDir.resolve("env-root-sdk").toFile().apply { mkdirs() }
        val sysHomeSdk = tempDir.resolve("sys-home-sdk").toFile().apply { mkdirs() }

        val f1 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host1").toFile(),
                environment = mapOf("ANDROID_HOME" to envHomeSdk.path, "ANDROID_SDK_ROOT" to envRootSdk.path),
                systemProperties = mapOf("android.home" to sysHomeSdk.path)
            )
        assertEquals(
            relativeSdk.canonicalFile,
            HostAppNdkVersionChecker
                .findSdkDirectory(f1.rootDir, Properties().apply { setProperty("sdk.dir", "../rel-sdk") }, f1.wrappedProviders)
                ?.canonicalFile
        )
        assertEquals(emptyList(), f1.queriedEnvVars)
        assertEquals(emptyList(), f1.queriedSystemProps)

        val f2 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host2").toFile(),
                environment = mapOf("ANDROID_HOME" to envHomeSdk.path)
            )
        assertNull(
            HostAppNdkVersionChecker.findSdkDirectory(
                f2.rootDir,
                Properties().apply { setProperty("sdk.dir", "../does-not-exist") },
                f2.wrappedProviders
            )
        )
        assertEquals(emptyList(), f2.queriedEnvVars)
        assertEquals(emptyList(), f2.queriedSystemProps)

        val notADir = tempDir.resolve("not-a-dir").toFile().apply { writeText("file") }
        assertNull(
            HostAppNdkVersionChecker.findSdkDirectory(
                f2.rootDir,
                Properties().apply { setProperty("sdk.dir", notADir.path) },
                f2.wrappedProviders
            )
        )

        val f4 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host4").toFile(),
                environment = mapOf("ANDROID_HOME" to envHomeSdk.path, "ANDROID_SDK_ROOT" to envRootSdk.path),
                systemProperties = mapOf("android.home" to sysHomeSdk.path)
            )
        assertEquals(
            envHomeSdk.canonicalFile,
            HostAppNdkVersionChecker
                .findSdkDirectory(f4.rootDir, Properties().apply { setProperty("sdk.dir", "  ") }, f4.wrappedProviders)
                ?.canonicalFile
        )
        assertEquals(listOf("ANDROID_HOME"), f4.queriedEnvVars)
        assertEquals(emptyList(), f4.queriedSystemProps)

        val f5 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host5").toFile(),
                environment = mapOf("ANDROID_HOME" to tempDir.resolve("missing").toString(), "ANDROID_SDK_ROOT" to envRootSdk.path)
            )
        assertNull(HostAppNdkVersionChecker.findSdkDirectory(f5.rootDir, Properties(), f5.wrappedProviders))
        assertEquals(listOf("ANDROID_HOME"), f5.queriedEnvVars)
        assertEquals(emptyList(), f5.queriedSystemProps)

        val f6 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host6").toFile(),
                environment = mapOf("ANDROID_HOME" to "", "ANDROID_SDK_ROOT" to envRootSdk.path),
                systemProperties = mapOf("android.home" to sysHomeSdk.path)
            )
        assertEquals(
            envRootSdk.canonicalFile,
            HostAppNdkVersionChecker.findSdkDirectory(f6.rootDir, Properties(), f6.wrappedProviders)?.canonicalFile
        )
        assertEquals(listOf("ANDROID_HOME", "ANDROID_SDK_ROOT"), f6.queriedEnvVars)
        assertEquals(emptyList(), f6.queriedSystemProps)

        val f7 =
            TestBuildFixture(
                rootDir = tempDir.resolve("host7").toFile(),
                systemProperties = mapOf("android.home" to sysHomeSdk.path)
            )
        assertEquals(
            sysHomeSdk.canonicalFile,
            HostAppNdkVersionChecker.findSdkDirectory(f7.rootDir, Properties(), f7.wrappedProviders)?.canonicalFile
        )
        assertEquals(listOf("ANDROID_HOME", "ANDROID_SDK_ROOT"), f7.queriedEnvVars)
        assertEquals(listOf("android.home"), f7.queriedSystemProps)

        val f8 = TestBuildFixture(rootDir = tempDir.resolve("host8").toFile())
        f8.addAndroidApp("app", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        f8.registerEvaluateAndRunTask()
        assertEquals(emptyList(), f8.errorMessages)

        val installedRelSdk = createSdkDir(tempDir.resolve("relwrap"), installedNdks = listOf("26.3.11579264"))
        val f9 = TestBuildFixture(rootDir = tempDir.resolve("relwrap/host").toFile())
        f9.writeLocalProperties("sdk.dir=../sdk\n")
        f9.addAndroidApp("trimmedInstalled", ndkVersion = " 26.3.11579264 ").addProjectDependency("implementation", ":flutter")
        f9.addAndroidApp("missingRel", ndkVersion = MISSING_HOST_NDK_VERSION).addProjectDependency("implementation", ":flutter")
        f9.registerEvaluateAndRunTask()
        assertTrue(installedRelSdk.isDirectory)
        f9.assertNoErrorsFor(":trimmedInstalled")
        assertContains(f9.singleErrorFor(":missingRel"), MISSING_HOST_NDK_VERSION)
        assertEquals(emptyList(), f9.queriedEnvVars)
        assertEquals(emptyList(), f9.queriedSystemProps)
    }

    @Test
    fun `does not touch providers when no consumer needs an NDK check`(
        @TempDir tempDir: Path
    ) {
        val sdkDir = createSdkDir(tempDir)
        val fixture = TestBuildFixture(tempDir.resolve("host").toFile())
        fixture.writeLocalProperties("sdk.dir=${escapePropertiesPath(sdkDir)}\n")
        fixture.addAndroidApp("unrelated", ndkVersion = MISSING_HOST_NDK_VERSION)
        fixture.addAndroidApp("aligned", ndkVersion = FLUTTER_NDK_VERSION).addProjectDependency("implementation", ":flutter")

        fixture.registerEvaluateAndRunTask()

        assertEquals(emptyList(), fixture.errorMessages)
        assertEquals(emptyList(), fixture.queriedEnvVars)
        assertEquals(emptyList(), fixture.queriedSystemProps)
    }

    @Test
    fun `ValidateHostAppNdkVersionTask run skips empty candidates, delegates populated candidates, and catches errors`(
        @TempDir tempDir: Path
    ) {
        val project = ProjectBuilder.builder().withProjectDir(tempDir.toFile()).build()
        val task =
            project.tasks
                .register("checkHostNdk", ValidateHostAppNdkVersionTask::class.java) {
                    rootProjectDir.set(project.layout.projectDirectory)
                    flutterModuleProjectPath.set(":flutter")
                    normalizedFlutterModuleNdkVersion.set(FLUTTER_NDK_VERSION)
                }.get()

        mockkObject(HostAppNdkVersionChecker)
        try {
            every {
                HostAppNdkVersionChecker.validateCandidates(any(), any(), any(), any(), any(), any())
            } just Runs

            task.run()
            verify(exactly = 0) {
                HostAppNdkVersionChecker.validateCandidates(any(), any(), any(), any(), any(), any())
            }

            val candidate =
                HostAppNdkCandidate(
                    projectPath = ":app",
                    buildFilePath = tempDir.resolve("app/build.gradle.kts").toString(),
                    configuredNdkVersion = MISSING_HOST_NDK_VERSION,
                    normalizedNdkVersion = MISSING_HOST_NDK_VERSION,
                    isGeneratedHostApp = false
                )
            task.candidates.set(listOf(candidate))
            task.run()
            verify(exactly = 1) {
                HostAppNdkVersionChecker.validateCandidates(
                    rootProjectDir = project.projectDir,
                    flutterModuleProjectPath = ":flutter",
                    normalizedFlutterModuleNdkVersion = FLUTTER_NDK_VERSION,
                    candidates = listOf(candidate),
                    providers = any(),
                    logger = any()
                )
            }

            every {
                HostAppNdkVersionChecker.validateCandidates(any(), any(), any(), any(), any(), any())
            } throws IllegalStateException("probe failed")
            task.run()
        } finally {
            unmockkObject(HostAppNdkVersionChecker)
        }
    }

    private class TestBuildFixture(
        val rootDir: File,
        flutterDir: File = File(rootDir, "flutter_module"),
        flutterNdkVersion: String = FLUTTER_NDK_VERSION,
        flutterNdkPath: String? = null,
        flutterFailure: Throwable? = null,
        private val environment: Map<String, String?> = emptyMap(),
        private val systemProperties: Map<String, String?> = emptyMap()
    ) {
        val queriedEnvVars = mutableListOf<String>()
        val queriedSystemProps = mutableListOf<String>()
        val projectsEvaluatedCallbacks = mutableListOf<Action<in Gradle>>()
        val onVariantsCallbacks = mutableListOf<Action<Variant>>()
        val errorMessages = mutableListOf<String>()

        val taskLogger: Logger =
            mockk(relaxed = true) {
                every { error(any<String>()) } answers {
                    errorMessages.add(firstArg())
                }
            }

        private val realRootProject: Project =
            ProjectBuilder
                .builder()
                .withProjectDir(rootDir.apply { mkdirs() })
                .build()

        private val projectsByPath = linkedMapOf<String, Project>()
        val wrappedProviders: ProviderFactory = createWrappedProviders(realRootProject.providers)

        private val gradleMock: Gradle =
            mockk(relaxed = true) {
                every { projectsEvaluated(any<Action<in Gradle>>()) } answers {
                    projectsEvaluatedCallbacks.add(firstArg())
                }
            }

        val rootProject: Project =
            wrapProject(
                real = realRootProject,
                pluginManager = mockPluginManager(),
                logger = mockk(relaxed = true),
                evaluationFailure = null
            )

        val realFlutterProject: Project =
            ProjectBuilder
                .builder()
                .withName("flutter")
                .withParent(realRootProject)
                .withProjectDir(flutterDir.apply { mkdirs() })
                .build()

        val flutterProject: Project

        init {
            projectsByPath[rootProject.path] = rootProject
            val flutterExt = createLibraryExtension(flutterNdkVersion, flutterNdkPath, listOf("debug", "profile", "release"), emptyList())
            val flutterComponents =
                mockk<AndroidComponentsExtension<LibraryExtension, VariantBuilder, Variant>>(relaxed = true) {
                    every { onVariants(any(), any<Action<Variant>>()) } answers {
                        onVariantsCallbacks.add(secondArg())
                    }
                    every { onVariants(any(), any<(Variant) -> Unit>()) } answers {
                        val fn = secondArg<(Variant) -> Unit>()
                        onVariantsCallbacks.add(Action<Variant> { fn(this) })
                    }
                }
            realFlutterProject.extensions.add("android", flutterExt)
            realFlutterProject.extensions.add("androidComponents", flutterComponents)
            createAndroidLibraryConfigurations(realFlutterProject, listOf("debug", "profile", "release"))
            flutterProject =
                wrapProject(
                    real = realFlutterProject,
                    pluginManager = mockPluginManager("com.android.library", "dev.flutter.flutter-gradle-plugin"),
                    logger = mockk(relaxed = true),
                    evaluationFailure = flutterFailure
                )
            projectsByPath[flutterProject.path] = flutterProject
        }

        fun writeLocalProperties(content: String) {
            File(rootDir, "local.properties").writeText(content)
        }

        fun addAndroidApp(
            name: String,
            ndkVersion: String = MISSING_HOST_NDK_VERSION,
            ndkPath: String? = null,
            projectDir: File = File(rootDir, name),
            buildTypes: List<String> = listOf("debug", "profile", "release"),
            buildTypeFallbacks: Map<String, List<String>> = emptyMap(),
            flavors: List<String> = emptyList(),
            appliesAndroidApplicationPlugin: Boolean = true,
            appliesFlutterGradlePlugin: Boolean = false,
            evaluationFailure: Throwable? = null
        ): AppNode {
            val real =
                ProjectBuilder
                    .builder()
                    .withName(name)
                    .withParent(realRootProject)
                    .withProjectDir(projectDir.apply { mkdirs() })
                    .build()
            val node = AppNode(real, ndkVersion, ndkPath, buildTypes, buildTypeFallbacks, flavors)
            real.extensions.add("android", node.androidExtension)
            real.extensions.add("androidComponents", node.androidComponents)
            val plugins =
                buildList {
                    if (appliesAndroidApplicationPlugin) add("com.android.application")
                    if (appliesFlutterGradlePlugin) add("dev.flutter.flutter-gradle-plugin")
                }
            val wrapped =
                wrapProject(
                    real = real,
                    pluginManager = mockPluginManager(*plugins.toTypedArray()),
                    logger = mockk(relaxed = true),
                    evaluationFailure = evaluationFailure
                )
            node.project = wrapped
            projectsByPath[wrapped.path] = wrapped
            return node
        }

        fun addAndroidLibrary(
            name: String,
            buildTypes: List<String> = listOf("debug", "release"),
            flavors: List<String> = emptyList(),
            evaluationFailure: Throwable? = null
        ): LibraryNode {
            val real =
                ProjectBuilder
                    .builder()
                    .withName(name)
                    .withParent(realRootProject)
                    .withProjectDir(File(rootDir, name).apply { mkdirs() })
                    .build()
            val libExt = createLibraryExtension(FLUTTER_NDK_VERSION, null, buildTypes, flavors)
            real.extensions.add("android", libExt)
            createAndroidLibraryConfigurations(real, buildTypes, flavors)
            val wrapped =
                wrapProject(
                    real = real,
                    pluginManager = mockPluginManager("com.android.library"),
                    logger = mockk(relaxed = true),
                    evaluationFailure = evaluationFailure
                )
            projectsByPath[wrapped.path] = wrapped
            return LibraryNode(real)
        }

        fun addJavaLibrary(name: String): LibraryNode {
            val real =
                ProjectBuilder
                    .builder()
                    .withName(name)
                    .withParent(realRootProject)
                    .withProjectDir(File(rootDir, name).apply { mkdirs() })
                    .build()
            real.pluginManager.apply("java-library")
            val wrapped =
                wrapProject(
                    real = real,
                    pluginManager = real.pluginManager,
                    logger = mockk(relaxed = true),
                    evaluationFailure = null
                )
            projectsByPath[wrapped.path] = wrapped
            return LibraryNode(real)
        }

        fun addCustomNonAndroidLibrary(
            name: String,
            runtimeElementsName: String,
            evaluationFailure: Throwable? = null
        ): LibraryNode {
            val real =
                ProjectBuilder
                    .builder()
                    .withName(name)
                    .withParent(realRootProject)
                    .withProjectDir(File(rootDir, name).apply { mkdirs() })
                    .build()
            real.configurations.create(runtimeElementsName) {
                isCanBeConsumed = true
                isCanBeResolved = false
            }
            val wrapped =
                wrapProject(
                    real = real,
                    pluginManager = mockPluginManager(),
                    logger = mockk(relaxed = true),
                    evaluationFailure = evaluationFailure
                )
            projectsByPath[wrapped.path] = wrapped
            return LibraryNode(real)
        }

        fun registerEvaluateAndRunTask() {
            HostAppNdkVersionChecker.register(flutterProject)
            fireProjectsEvaluated()
            val task = realizeTask()
            executeTask(task)
        }

        fun fireProjectsEvaluated() {
            projectsEvaluatedCallbacks.forEach { it.execute(gradleMock) }
        }

        fun realizeTask(): ValidateHostAppNdkVersionTask =
            realFlutterProject.tasks.named(HostAppNdkVersionChecker.TASK_NAME, ValidateHostAppNdkVersionTask::class.java).get()

        fun executeTask(task: ValidateHostAppNdkVersionTask) {
            HostAppNdkVersionChecker.validateCandidates(
                rootProjectDir = task.rootProjectDir.get().asFile,
                flutterModuleProjectPath = task.flutterModuleProjectPath.get(),
                normalizedFlutterModuleNdkVersion = task.normalizedFlutterModuleNdkVersion.orNull,
                candidates = task.candidates.get(),
                providers = wrappedProviders,
                logger = taskLogger
            )
        }

        fun singleErrorFor(projectPath: String): String {
            val matches = errorMessages.filter { it.contains("project '$projectPath'") }
            assertEquals(1, matches.size, "Expected 1 error for $projectPath, got $matches (all: $errorMessages)")
            return matches.single()
        }

        fun assertNoErrorsFor(projectPath: String) {
            val matches = errorMessages.filter { it.contains("project '$projectPath'") }
            assertTrue(matches.isEmpty(), "Expected no errors for $projectPath, got: $matches")
        }

        private fun createWrappedProviders(real: ProviderFactory): ProviderFactory =
            Proxy.newProxyInstance(
                ProviderFactory::class.java.classLoader,
                arrayOf(ProviderFactory::class.java)
            ) { _, method, args ->
                when {
                    method.name == "environmentVariable" && args?.singleOrNull() is String -> {
                        val name = args[0] as String
                        queriedEnvVars.add(name)
                        stringProvider(environment[name])
                    }

                    method.name == "systemProperty" && args?.singleOrNull() is String -> {
                        val name = args[0] as String
                        queriedSystemProps.add(name)
                        stringProvider(systemProperties[name])
                    }

                    else -> invokeUnwrapped(real, method, args)
                }
            } as ProviderFactory

        private fun stringProvider(value: String?): Provider<String> = mockk { every { orNull } returns value }

        private fun wrapProject(
            real: Project,
            pluginManager: PluginManager,
            logger: Logger,
            evaluationFailure: Throwable?
        ): Project {
            val state =
                mockk<ProjectState> {
                    every { this@mockk.failure } returns evaluationFailure
                    every { executed } returns true
                }
            return Proxy.newProxyInstance(
                Project::class.java.classLoader,
                arrayOf(Project::class.java)
            ) { _, method, args ->
                when {
                    method.name == "getRootProject" -> rootProject
                    method.name == "getAllprojects" -> projectsByPath.values.toSet()
                    method.name == "findProject" && args?.singleOrNull() is String -> projectsByPath[args[0] as String]
                    method.name == "getPluginManager" -> pluginManager
                    method.name == "getLogger" -> logger
                    method.name == "getState" -> state
                    method.name == "getGradle" -> gradleMock
                    method.name == "getProviders" -> wrappedProviders
                    method.name == "afterEvaluate" -> throw AssertionError("afterEvaluate must not be called")
                    else -> invokeUnwrapped(real, method, args)
                }
            } as Project
        }

        private fun mockPluginManager(vararg ids: String): PluginManager {
            val idSet = ids.toSet()
            return mockk {
                every { hasPlugin(any<String>()) } answers { firstArg<String>() in idSet }
            }
        }
    }

    private class AppNode(
        val realProject: Project,
        var configuredNdkVersion: String,
        configuredNdkPath: String?,
        buildTypes: List<String>,
        buildTypeFallbacks: Map<String, List<String>>,
        flavors: List<String>
    ) {
        val buildFile: File = realProject.buildFile
        var cmakePath: File? = null
        var ndkBuildPath: File? = null
        lateinit var project: Project

        val androidComponents: AndroidComponentsExtension<ApplicationExtension, VariantBuilder, Variant> = mockk()

        val androidExtension: ApplicationExtension =
            mockk {
                val buildTypeMocks =
                    buildTypes.associateWith { btName ->
                        mockk<ApplicationBuildType> {
                            every { name } returns btName
                            every { matchingFallbacks } returns buildTypeFallbacks[btName].orEmpty().toMutableList()
                        }
                    }
                val buildTypesContainer =
                    mockk<NamedDomainObjectContainer<ApplicationBuildType>> {
                        every { names } returns TreeSet(buildTypes)
                        every { findByName(any()) } answers { buildTypeMocks[firstArg()] }
                    }
                val flavorMocks =
                    flavors.associateWith { flavorName ->
                        mockk<ApplicationProductFlavor> {
                            every { name } returns flavorName
                            every { dimension } returns FLAVOR_DIMENSION
                            every { matchingFallbacks } returns mutableListOf()
                        }
                    }
                val flavorsContainer =
                    mockk<NamedDomainObjectContainer<ApplicationProductFlavor>> {
                        every { names } returns TreeSet(flavors)
                        every { findByName(any()) } answers { flavorMocks[firstArg()] }
                    }
                every { this@mockk.ndkVersion } answers { configuredNdkVersion }
                every { this@mockk.ndkVersion = any() } answers { configuredNdkVersion = firstArg() }
                every { this@mockk.ndkPath } returns configuredNdkPath
                every { this@mockk.buildTypes } returns buildTypesContainer
                val declaredFlavorDimensions =
                    if (flavors.isEmpty()) mutableListOf() else mutableListOf(FLAVOR_DIMENSION)
                every { this@mockk.flavorDimensions } returns declaredFlavorDimensions
                every { this@mockk.productFlavors } returns flavorsContainer
                every { externalNativeBuild.cmake.path } answers { cmakePath }
                every { externalNativeBuild.ndkBuild.path } answers { ndkBuildPath }
            }

        init {
            createAndroidAppConfigurations(realProject, buildTypes, flavors)
        }

        fun addProjectDependency(
            configurationName: String,
            targetPath: String,
            transitive: Boolean = true,
            targetConfiguration: String? = null
        ) {
            addProjectDep(realProject, configurationName, targetPath, transitive, targetConfiguration)
        }

        fun addTestFixturesProjectDependency(
            configurationName: String,
            targetPath: String
        ) {
            val dep = realProject.dependencies.project(mapOf("path" to targetPath))
            val testFixturesDep = realProject.dependencies.testFixtures(dep)
            realProject.dependencies.add(configurationName, testFixturesDep)
        }

        fun assertStrictlyReadOnlyAndUnresolved() {
            verify(exactly = 0) { androidExtension.ndkVersion = any() }
            verify { androidComponents wasNot Called }
            realProject.configurations.forEach { config ->
                assertEquals(
                    Configuration.State.UNRESOLVED,
                    config.state,
                    "Configuration ${config.name} on ${realProject.path} must not be resolved"
                )
            }
        }
    }

    private class LibraryNode(
        val realProject: Project
    ) {
        fun addProjectDependency(
            configurationName: String,
            targetPath: String,
            transitive: Boolean = true
        ) {
            addProjectDep(realProject, configurationName, targetPath, transitive, null)
        }
    }

    companion object {
        private const val FLUTTER_NDK_VERSION = "28.2.13676358"
        private const val MISSING_HOST_NDK_VERSION = "27.0.12077973"
        private const val FLAVOR_DIMENSION = "tier"

        private fun invokeUnwrapped(
            target: Any,
            method: java.lang.reflect.Method,
            args: Array<Any?>?
        ): Any? =
            try {
                if (args == null) method.invoke(target) else method.invoke(target, *args)
            } catch (e: InvocationTargetException) {
                throw e.targetException
            }

        private fun createLibraryExtension(
            configuredNdkVersion: String,
            configuredNdkPath: String?,
            buildTypes: List<String>,
            flavors: List<String>
        ): LibraryExtension =
            mockk {
                val buildTypeMocks =
                    buildTypes.associateWith { btName ->
                        mockk<LibraryBuildType> {
                            every { name } returns btName
                            every { matchingFallbacks } returns mutableListOf()
                        }
                    }
                val buildTypesContainer =
                    mockk<NamedDomainObjectContainer<LibraryBuildType>> {
                        every { names } returns TreeSet(buildTypes)
                        every { findByName(any()) } answers { buildTypeMocks[firstArg()] }
                    }
                val flavorMocks =
                    flavors.associateWith { flavorName ->
                        mockk<LibraryProductFlavor> {
                            every { name } returns flavorName
                            every { dimension } returns FLAVOR_DIMENSION
                            every { matchingFallbacks } returns mutableListOf()
                        }
                    }
                val flavorsContainer =
                    mockk<NamedDomainObjectContainer<LibraryProductFlavor>> {
                        every { names } returns TreeSet(flavors)
                        every { findByName(any()) } answers { flavorMocks[firstArg()] }
                    }
                every { this@mockk.ndkVersion } returns configuredNdkVersion
                every { this@mockk.ndkPath } returns configuredNdkPath
                every { this@mockk.buildTypes } returns buildTypesContainer
                val declaredFlavorDimensions =
                    if (flavors.isEmpty()) mutableListOf() else mutableListOf(FLAVOR_DIMENSION)
                every { this@mockk.flavorDimensions } returns declaredFlavorDimensions
                every { this@mockk.productFlavors } returns flavorsContainer
            }

        private fun capitalizeUs(value: String): String =
            value.replaceFirstChar { if (it.isLowerCase()) it.titlecase(Locale.US) else it.toString() }

        private fun createAndroidAppConfigurations(
            project: Project,
            buildTypes: List<String>,
            flavors: List<String>
        ) {
            val api = project.configurations.create("api")
            val implementation = project.configurations.create("implementation").apply { extendsFrom(api) }
            val runtimeOnly = project.configurations.create("runtimeOnly")
            project.configurations.create("compileOnly")
            val testImpl = project.configurations.create("testImplementation")
            val androidTestImpl = project.configurations.create("androidTestImplementation")
            val screenshotTestImpl = project.configurations.create("screenshotTestImplementation")
            val testFixturesImpl = project.configurations.create("testFixturesImplementation")

            val flavorPrefixes = if (flavors.isEmpty()) listOf("") else flavors
            val flavorImpls = flavors.associateWith { project.configurations.create("${it}Implementation") }

            for (bt in buildTypes) {
                val btImpl = project.configurations.create("${bt}Implementation")
                val btRuntimeOnly = project.configurations.create("${bt}RuntimeOnly")
                for (flavor in flavorPrefixes) {
                    val variantName = if (flavor.isEmpty()) bt else "$flavor${capitalizeUs(bt)}"
                    val parents = mutableListOf(implementation, runtimeOnly, btImpl, btRuntimeOnly)
                    if (flavor.isNotEmpty()) {
                        parents.add(flavorImpls.getValue(flavor))
                        parents.add(project.configurations.create("${variantName}Implementation"))
                        parents.add(project.configurations.create("${variantName}RuntimeOnly"))
                    }
                    project.configurations.create("${variantName}RuntimeClasspath") {
                        isCanBeResolved = true
                        isCanBeConsumed = false
                        setExtendsFrom(parents)
                        applyAndroidRuntimeAttributes(project, this, bt)
                    }
                    for ((suffix, bucket) in listOf(
                        "UnitTestRuntimeClasspath" to testImpl,
                        "AndroidTestRuntimeClasspath" to androidTestImpl,
                        "ScreenshotTestRuntimeClasspath" to screenshotTestImpl,
                        "TestFixturesRuntimeClasspath" to testFixturesImpl
                    )) {
                        project.configurations.create("$variantName$suffix") {
                            isCanBeResolved = true
                            isCanBeConsumed = false
                            extendsFrom(bucket)
                            applyAndroidRuntimeAttributes(project, this, bt)
                        }
                    }
                }
            }
        }

        private fun createAndroidLibraryConfigurations(
            project: Project,
            buildTypes: List<String>,
            flavors: List<String> = emptyList()
        ) {
            val api = project.configurations.create("api")
            val implementation = project.configurations.create("implementation").apply { extendsFrom(api) }
            val runtimeOnly = project.configurations.create("runtimeOnly")
            project.configurations.create("compileOnly")
            val testImpl = project.configurations.create("testImplementation")
            val testFixturesImpl = project.configurations.create("testFixturesImplementation")

            val flavorPrefixes = if (flavors.isEmpty()) listOf("") else flavors
            val flavorImpls = flavors.associateWith { project.configurations.create("${it}Implementation") }

            for (bt in buildTypes) {
                val btImpl = project.configurations.create("${bt}Implementation")
                val btRuntimeOnly = project.configurations.create("${bt}RuntimeOnly")
                for (flavor in flavorPrefixes) {
                    val variantName = if (flavor.isEmpty()) bt else "$flavor${capitalizeUs(bt)}"
                    val parents = mutableListOf(implementation, runtimeOnly, btImpl, btRuntimeOnly)
                    if (flavor.isNotEmpty()) {
                        parents.add(flavorImpls.getValue(flavor))
                        parents.add(project.configurations.create("${variantName}Implementation"))
                        parents.add(project.configurations.create("${variantName}RuntimeOnly"))
                    }
                    val runtimeClasspath =
                        project.configurations.create("${variantName}RuntimeClasspath") {
                            isCanBeResolved = true
                            isCanBeConsumed = false
                            setExtendsFrom(parents)
                            applyAndroidRuntimeAttributes(project, this, bt)
                        }
                    project.configurations.create("${variantName}RuntimeElements") {
                        isCanBeResolved = false
                        isCanBeConsumed = true
                        extendsFrom(runtimeClasspath)
                        applyAndroidRuntimeAttributes(project, this, bt)
                    }
                    project.configurations.create("${variantName}UnitTestRuntimeClasspath") {
                        isCanBeResolved = true
                        isCanBeConsumed = false
                        extendsFrom(testImpl)
                        applyAndroidRuntimeAttributes(project, this, bt)
                    }
                    project.configurations.create("${variantName}TestFixturesRuntimeElements") {
                        isCanBeResolved = false
                        isCanBeConsumed = true
                        extendsFrom(testFixturesImpl)
                        applyAndroidRuntimeAttributes(project, this, bt)
                    }
                }
            }
        }

        private fun applyAndroidRuntimeAttributes(
            project: Project,
            configuration: Configuration,
            buildType: String
        ) {
            configuration.attributes.attribute(
                Usage.USAGE_ATTRIBUTE,
                project.objects.named(Usage::class.java, Usage.JAVA_RUNTIME)
            )
            configuration.attributes.attribute(
                BuildTypeAttr.ATTRIBUTE,
                project.objects.named(BuildTypeAttr::class.java, buildType)
            )
        }

        private fun addProjectDep(
            project: Project,
            configurationName: String,
            targetPath: String,
            transitive: Boolean,
            targetConfiguration: String?
        ) {
            val notation =
                buildMap {
                    put("path", targetPath)
                    if (targetConfiguration != null) {
                        put("configuration", targetConfiguration)
                    }
                }
            val dependency = project.dependencies.project(notation) as ProjectDependency
            dependency.isTransitive = transitive
            assertNotNull(project.dependencies.add(configurationName, dependency))
        }

        private fun createSdkDir(
            tempDir: Path,
            installedNdks: List<String> = emptyList()
        ): File {
            val sdkDir = tempDir.resolve("sdk").toFile().apply { mkdirs() }
            installedNdks.forEach { version ->
                writeSourceProperties(File(sdkDir, "ndk/$version"), version)
            }
            return sdkDir
        }

        private fun writeSourceProperties(
            ndkDir: File,
            revision: String
        ) {
            ndkDir.mkdirs()
            File(ndkDir, "source.properties").writeText("Pkg.Desc = Android NDK\nPkg.Revision = $revision\n")
        }

        private fun escapePropertiesPath(file: File): String = file.absolutePath.replace("\\", "\\\\").replace(":", "\\:")
    }
}
