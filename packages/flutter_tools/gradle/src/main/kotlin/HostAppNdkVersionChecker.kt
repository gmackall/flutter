// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import com.android.build.api.dsl.ApplicationExtension
import com.android.build.api.dsl.DynamicFeatureExtension
import com.android.build.api.dsl.LibraryExtension
import com.android.build.api.dsl.TestExtension
import com.android.build.api.variant.AndroidComponentsExtension
import com.flutter.gradle.tasks.HostAppNdkCandidate
import com.flutter.gradle.tasks.ValidateHostAppNdkVersionTask
import org.gradle.api.Project
import org.gradle.api.artifacts.Configuration
import org.gradle.api.artifacts.Dependency
import org.gradle.api.artifacts.ProjectDependency
import org.gradle.api.logging.Logger
import org.gradle.api.provider.ProviderFactory
import java.io.File
import java.io.IOException
import java.io.InputStreamReader
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.nio.file.InvalidPathException
import java.nio.file.NoSuchFileException
import java.util.Locale
import java.util.Properties

/**
 * Checks whether Android application projects that consume a Flutter module in production runtime
 * configurations are configured with an installed Android NDK, logging an actionable warning when
 * one is missing.
 *
 * `libflutter.so` ships with debug symbols, and the Android Gradle Plugin strips them when
 * packaging the host application using the host application's configured NDK. AGP does not
 * download an NDK for stripping, so if the host application's NDK is missing, AGP packages
 * unstripped native libraries and the APK or app bundle becomes significantly larger.
 *
 * [FlutterPluginUtils.forceNdkDownload] only ensures that the Flutter module's own NDK is
 * installed. This checker is strictly read-only: it never modifies any project's `ndkVersion`,
 * never hooks `finalizeDsl` or `afterEvaluate` on host apps, never calls `sdkComponents`, never
 * resolves dependency configurations, never realizes unrelated lazy configurations, and never
 * reads provider-backed configuration attributes (such as `TargetJvmVersion` on `java-library`
 * projects). All SDK/NDK filesystem and environment reads happen at execution time inside
 * [ValidateHostAppNdkVersionTask] (registered lazily on the Flutter module and wired into each
 * variant's `preBuild` lifecycle), keeping zero `Provider.get()` / `orNull` calls at configuration
 * time.
 *
 * Known scope limits (by design):
 * - Does not inspect `packaging.jniLibs.keepDebugSymbols` or `excludes` glob rules, deprecated
 *   `android.dir`, `missingDimensionStrategy`, or dynamic-feature modules (an uncovered
 *   out-of-scope case; AGP also registers stripping for dynamic features using each feature's own
 *   `ndkVersion`).
 * - Skips Android projects whose declared flavor × build-type matrix exceeds
 *   [MAX_VARIANT_COMBINATIONS] (1024) variants to bound configuration-time traversal.
 * - [parseBaseNdkRevisionOrNull] accepts a strict subset of AGP's `Revision.FULL_REVISION_PATTERN`
 *   (three numeric components plus an optional numeric `rc`/`alpha`/`beta`/`.` preview suffix,
 *   rejecting trailing dashes such as `27.0.1-` or non-numeric suffixes like `27.0.1-foo`).
 * - [findSdkDirectory] does not fall through to lower-precedence environment or system properties
 *   when a higher-precedence non-blank SDK path is missing or not a directory, avoiding probing a
 *   different SDK than configured.
 */
internal object HostAppNdkVersionChecker {
    internal const val TASK_NAME = "validateHostAppNdkVersion"

    private const val ANDROID_APPLICATION_PLUGIN_ID = "com.android.application"
    private const val FLUTTER_GRADLE_PLUGIN_ID = "dev.flutter.flutter-gradle-plugin"
    private const val EPHEMERAL_ANDROID_DIR = ".android"
    private const val LOCAL_PROPERTIES_FILE = "local.properties"
    private const val SOURCE_PROPERTIES_FILE = "source.properties"
    private const val NDK_DIR_NAME = "ndk"
    private const val LEGACY_NDK_BUNDLE_DIR_NAME = "ndk-bundle"
    private const val PROP_SDK_DIR = "sdk.dir"
    private const val PROP_NDK_DIR = "ndk.dir"
    private const val PROP_NDK_REVISION = "Pkg.Revision"
    private const val ENV_ANDROID_HOME = "ANDROID_HOME"
    private const val ENV_ANDROID_SDK_ROOT = "ANDROID_SDK_ROOT"
    private const val SYS_ANDROID_HOME = "android.home"
    private const val RUNTIME_CLASSPATH_SUFFIX = "RuntimeClasspath"
    private const val RUNTIME_ELEMENTS_SUFFIX = "RuntimeElements"
    private const val TEST_FIXTURES_CAPABILITY_SUFFIX = "-test-fixtures"
    private const val MAX_VARIANT_COMBINATIONS = 1024

    private val nonProductionComponentSuffixes =
        setOf("UnitTest", "AndroidTest", "ScreenshotTest", "TestFixtures")

    private val nonAndroidRuntimeElementsNames =
        setOf("runtimeElements", "androidRuntimeElements", "jvmRuntimeElements")

    // Mirrors AGP's NdkLocatorKt.parseRevision and Revision.FULL_REVISION_PATTERN, requiring
    // all three numeric components (major.minor.micro) plus an optional numeric preview suffix.
    private val ndkRevisionPattern =
        Regex("""^\s*([0-9]+)\.([0-9]+)\.([0-9]+)(?:[\s-]*(?:rc|alpha|beta|\.)([0-9]+))?\s*$""")

    internal enum class NdkProbeResult {
        INSTALLED,
        MISSING,
        UNKNOWN
    }

    private enum class DirectoryProbeResult {
        INSTALLED,
        MISSING,
        MISMATCH,
        UNKNOWN
    }

    private sealed class PropertiesReadResult {
        data class Loaded(
            val properties: Properties
        ) : PropertiesReadResult()

        data object Missing : PropertiesReadResult()

        data object Unreadable : PropertiesReadResult()
    }

    internal data class CandidateSnapshot(
        val normalizedFlutterModuleNdkVersion: String?,
        val candidates: List<HostAppNdkCandidate>
    )

    private data class VariantSpec(
        val name: String,
        val buildType: String,
        val buildTypeFallbacks: List<String>,
        val flavorsByDimension: Map<String, String>,
        val flavorFallbacksByDimension: Map<String, List<String>>
    )

    private data class AndroidVariantModel(
        val flavorDimensions: List<String>,
        val variants: List<VariantSpec>
    )

    private data class VisitKey(
        val projectPath: String,
        val configurationName: String,
        val hostVariant: VariantSpec,
        val isTransitive: Boolean
    )

    /**
     * Lazily registers [ValidateHostAppNdkVersionTask] on [flutterModuleProject], wires it into
     * every variant's `preBuild` lifecycle, and attaches a lazy `configure` block inside
     * `gradle.projectsEvaluated` so candidate collection only runs when the task is realized (after
     * all projects, dependencies, and AGP `finalizeDsl` callbacks have completed).
     */
    fun register(flutterModuleProject: Project) {
        if (flutterModuleProject.state.failure != null) {
            return
        }
        val androidComponents =
            flutterModuleProject.extensions.findByType(AndroidComponentsExtension::class.java) ?: return

        val rootProject = flutterModuleProject.rootProject
        val validateTask =
            flutterModuleProject.tasks.register(TASK_NAME, ValidateHostAppNdkVersionTask::class.java) {
                description = "Warns when an add-to-app host app's configured Android NDK is not installed."
                rootProjectDir.set(rootProject.layout.projectDirectory)
                flutterModuleProjectPath.set(flutterModuleProject.path)
            }

        androidComponents.onVariants { variant ->
            variant.lifecycleTasks.registerPreBuild(validateTask)
        }

        flutterModuleProject.gradle.projectsEvaluated {
            validateTask.configure {
                val snapshot = collectSnapshotSafely(flutterModuleProject)
                if (snapshot != null) {
                    normalizedFlutterModuleNdkVersion.set(snapshot.normalizedFlutterModuleNdkVersion)
                    candidates.set(snapshot.candidates)
                } else {
                    candidates.set(emptyList())
                }
            }
        }
    }

    /**
     * Collects serializable host-app candidate metadata without touching the filesystem or reading
     * any `Provider`. Catches unexpected exceptions so a diagnostic can never abort a build.
     */
    internal fun collectSnapshotSafely(flutterModuleProject: Project): CandidateSnapshot? =
        try {
            collectSnapshot(flutterModuleProject)
        } catch (e: Exception) {
            flutterModuleProject.logger.debug("Skipping host app NDK version check due to unexpected error.", e)
            null
        }

    internal fun collectSnapshot(flutterModuleProject: Project): CandidateSnapshot? {
        if (flutterModuleProject.state.failure != null) {
            return null
        }
        val flutterModuleAndroid = getAndroidExtensionOrNull(flutterModuleProject) ?: return null
        if (!flutterModuleAndroid.ndkPath.isNullOrBlank()) {
            return null
        }
        val rawFlutterModuleNdkVersion: String? = flutterModuleAndroid.ndkVersion
        val flutterModuleNdkVersion = rawFlutterModuleNdkVersion?.trim().orEmpty()
        val normalizedFlutterModuleNdkVersion = parseBaseNdkRevisionOrNull(flutterModuleNdkVersion)

        val candidates = mutableListOf<HostAppNdkCandidate>()
        for (candidate in flutterModuleProject.rootProject.allprojects.sortedBy { it.path }) {
            if (candidate.state.failure != null || candidate.path == flutterModuleProject.path) {
                continue
            }
            if (
                !candidate.pluginManager.hasPlugin(ANDROID_APPLICATION_PLUGIN_ID) ||
                candidate.pluginManager.hasPlugin(FLUTTER_GRADLE_PLUGIN_ID)
            ) {
                continue
            }
            val hostAndroid = getAndroidExtensionOrNull(candidate) ?: continue
            val rawHostNdkVersion: String? = hostAndroid.ndkVersion
            val hostNdkVersion = rawHostNdkVersion?.trim().orEmpty()
            val normalizedHostNdkVersion = parseBaseNdkRevisionOrNull(hostNdkVersion) ?: continue
            // FlutterPluginUtils.forceNdkDownload ensures the Flutter module's NDK is installed,
            // so matching base revisions do not need a separate warning.
            if (normalizedHostNdkVersion == normalizedFlutterModuleNdkVersion) {
                continue
            }
            val externalNativeBuild = hostAndroid.externalNativeBuild
            if (externalNativeBuild.cmake.path != null || externalNativeBuild.ndkBuild.path != null) {
                continue
            }
            if (!hostAndroid.ndkPath.isNullOrBlank()) {
                continue
            }
            if (!consumesInProductionRuntime(candidate, flutterModuleProject)) {
                continue
            }
            candidates.add(
                HostAppNdkCandidate(
                    projectPath = candidate.path,
                    buildFilePath = candidate.buildFile.path,
                    configuredNdkVersion = hostNdkVersion,
                    normalizedNdkVersion = normalizedHostNdkVersion,
                    isGeneratedHostApp = isGeneratedHostApp(candidate, flutterModuleProject)
                )
            )
        }
        return CandidateSnapshot(
            normalizedFlutterModuleNdkVersion = normalizedFlutterModuleNdkVersion,
            candidates = candidates
        )
    }

    /**
     * Execution-time validation called by [ValidateHostAppNdkVersionTask]. Resolves the Android SDK
     * lazily and logs an actionable warning at `error` level for each candidate whose NDK is
     * missing.
     */
    internal fun validateCandidates(
        rootProjectDir: File,
        flutterModuleProjectPath: String,
        normalizedFlutterModuleNdkVersion: String?,
        candidates: List<HostAppNdkCandidate>,
        providers: ProviderFactory,
        logger: Logger
    ) {
        if (candidates.isEmpty()) {
            return
        }
        val localProperties =
            when (val read = readPropertiesFile(File(rootProjectDir, LOCAL_PROPERTIES_FILE))) {
                is PropertiesReadResult.Loaded -> read.properties
                is PropertiesReadResult.Missing -> Properties()
                is PropertiesReadResult.Unreadable -> return
            }
        if (!localProperties.getProperty(PROP_NDK_DIR).isNullOrBlank()) {
            return
        }
        val sdkDirectory = findSdkDirectory(rootProjectDir, localProperties, providers) ?: return
        val probeCache = mutableMapOf<String, NdkProbeResult>()

        fun probe(version: String): NdkProbeResult = probeCache.getOrPut(version) { probeNdkVersion(sdkDirectory, version) }

        for (candidate in candidates) {
            if (probe(candidate.normalizedNdkVersion) != NdkProbeResult.MISSING) {
                continue
            }
            val flutterModuleNdkProbe =
                if (!candidate.isGeneratedHostApp && normalizedFlutterModuleNdkVersion != null) {
                    probe(normalizedFlutterModuleNdkVersion)
                } else {
                    NdkProbeResult.UNKNOWN
                }
            logger.error(
                buildWarningMessage(
                    hostAppProjectPath = candidate.projectPath,
                    hostAppBuildFilePath = candidate.buildFilePath,
                    flutterModuleProjectPath = flutterModuleProjectPath,
                    hostAppNdkVersion = candidate.configuredNdkVersion,
                    normalizedHostAppNdkVersion = candidate.normalizedNdkVersion,
                    normalizedFlutterModuleNdkVersion = normalizedFlutterModuleNdkVersion,
                    isGeneratedHostApp = candidate.isGeneratedHostApp,
                    flutterModuleNdkProbe = flutterModuleNdkProbe
                )
            )
        }
    }

    /**
     * Returns whether [hostAppProject] depends on [flutterModuleProject] through a production
     * runtime configuration, directly or transitively, carrying variant context across implicit
     * Android library edges, respecting both [Configuration.isTransitive] and
     * [ProjectDependency.isTransitive], without resolving configurations, realizing unrelated lazy
     * configurations, or evaluating provider-backed configuration attributes.
     */
    internal fun consumesInProductionRuntime(
        hostAppProject: Project,
        flutterModuleProject: Project
    ): Boolean {
        val variantModel = getAndroidVariantModel(hostAppProject) ?: return false
        val configNames = hostAppProject.configurations.names
        for (variant in variantModel.variants) {
            val classpathName = "${variant.name}$RUNTIME_CLASSPATH_SUFFIX"
            if (classpathName !in configNames) {
                continue
            }
            val rootConfig = hostAppProject.configurations.findByName(classpathName) ?: continue
            if (!rootConfig.isCanBeResolved || rootConfig.isCanBeConsumed) {
                continue
            }
            // Start a fresh visited set per host variant so a non-transitive or incompatible
            // variant visiting a shared bucket (such as `implementation`) or intermediate project
            // cannot mask a subsequent compatible transitive variant.
            val visited = mutableSetOf<VisitKey>()
            if (
                configurationConsumesTarget(
                    ownerProject = hostAppProject,
                    rootConfig = rootConfig,
                    hostVariant = variant,
                    targetProject = flutterModuleProject,
                    visited = visited
                )
            ) {
                return true
            }
        }
        return false
    }

    private fun configurationConsumesTarget(
        ownerProject: Project,
        rootConfig: Configuration,
        hostVariant: VariantSpec,
        targetProject: Project,
        visited: MutableSet<VisitKey>
    ): Boolean {
        val rootTransitive = rootConfig.isTransitive
        val visitKey =
            VisitKey(
                projectPath = ownerProject.path,
                configurationName = rootConfig.name,
                hostVariant = hostVariant,
                isTransitive = rootTransitive
            )
        if (!visited.add(visitKey)) {
            return false
        }

        val rootProject = ownerProject.rootProject
        val seenConfigurations = mutableSetOf<Configuration>()
        for (configuration in rootConfig.hierarchy) {
            if (!seenConfigurations.add(configuration)) {
                continue
            }
            val projectDependencies = configuration.dependencies.withType(ProjectDependency::class.java)
            for (dependency in projectDependencies) {
                if (isTestFixturesDependency(dependency)) {
                    continue
                }
                val dependencyPath = dependency.path
                val dependencyProject = rootProject.findProject(dependencyPath)
                if (dependencyProject != null && dependencyProject.state.failure != null) {
                    continue
                }

                val targetConfigurationName = dependency.targetConfiguration
                if (targetConfigurationName != null) {
                    if (
                        dependencyProject == null ||
                        !isCredibleTargetConfiguration(dependencyProject, targetConfigurationName)
                    ) {
                        continue
                    }
                    if (dependencyPath == targetProject.path) {
                        return true
                    }
                    if (!rootTransitive || !dependency.isTransitive) {
                        continue
                    }
                    if (targetConfigurationName !in dependencyProject.configurations.names) {
                        continue
                    }
                    val targetConfig = dependencyProject.configurations.findByName(targetConfigurationName) ?: continue
                    // Preserve the original host variant across hops (matching Gradle's consumer
                    // attribute propagation across transitive edges).
                    if (
                        configurationConsumesTarget(
                            ownerProject = dependencyProject,
                            rootConfig = targetConfig,
                            hostVariant = hostVariant,
                            targetProject = targetProject,
                            visited = visited
                        )
                    ) {
                        return true
                    }
                    continue
                }

                if (dependencyPath == targetProject.path) {
                    return true
                }
                if (!rootTransitive || !dependency.isTransitive || dependencyProject == null) {
                    continue
                }

                for (nextConfig in matchingIntermediateRuntimeElements(dependencyProject, hostVariant)) {
                    if (
                        configurationConsumesTarget(
                            ownerProject = dependencyProject,
                            rootConfig = nextConfig,
                            hostVariant = hostVariant,
                            targetProject = targetProject,
                            visited = visited
                        )
                    ) {
                        return true
                    }
                }
            }
        }
        return false
    }

    private fun matchingIntermediateRuntimeElements(
        project: Project,
        hostVariant: VariantSpec
    ): List<Configuration> {
        val configNames = project.configurations.names
        if (getAndroidExtensionOrNull(project) != null) {
            val variantModel = getAndroidVariantModel(project) ?: return emptyList()
            val compatible = selectCompatibleVariants(hostVariant, variantModel)
            return compatible.mapNotNull { variant ->
                val elementsName = "${variant.name}$RUNTIME_ELEMENTS_SUFFIX"
                if (elementsName !in configNames) {
                    return@mapNotNull null
                }
                val config = project.configurations.findByName(elementsName) ?: return@mapNotNull null
                if (!config.isCanBeConsumed || config.isCanBeResolved) {
                    return@mapNotNull null
                }
                config
            }
        }

        // For non-Android intermediates (such as java-library or KMP), match strictly by name
        // allowlist and consumability booleans without reading provider-backed attributes (e.g.
        // TargetJvmVersion, which can trigger compileJava.javaCompiler toolchain resolution).
        return nonAndroidRuntimeElementsNames.mapNotNull { name ->
            if (name !in configNames) {
                return@mapNotNull null
            }
            val config = project.configurations.findByName(name) ?: return@mapNotNull null
            if (!config.isCanBeConsumed || config.isCanBeResolved) {
                return@mapNotNull null
            }
            config
        }
    }

    private fun selectCompatibleVariants(
        consumer: VariantSpec,
        producer: AndroidVariantModel
    ): List<VariantSpec> {
        if (producer.variants.isEmpty()) {
            return emptyList()
        }
        val producerBuildTypes = producer.variants.mapTo(mutableSetOf()) { it.buildType }
        val matchedBuildType =
            if (consumer.buildType in producerBuildTypes) {
                consumer.buildType
            } else {
                consumer.buildTypeFallbacks.firstOrNull { it in producerBuildTypes }
            } ?: return emptyList()

        val matchedFlavors = mutableMapOf<String, String>()
        for (dimension in producer.flavorDimensions) {
            val available =
                producer.variants
                    .mapNotNull { it.flavorsByDimension[dimension] }
                    .toSet()
            if (available.isEmpty()) {
                continue
            }
            val consumerFlavor = consumer.flavorsByDimension[dimension]
            val matchedFlavor =
                when {
                    consumerFlavor != null && consumerFlavor in available -> consumerFlavor
                    consumerFlavor == null && available.size == 1 -> available.single()
                    else -> consumer.flavorFallbacksByDimension[dimension]?.firstOrNull { it in available }
                } ?: return emptyList()
            matchedFlavors[dimension] = matchedFlavor
        }

        return producer.variants.filter { candidate ->
            candidate.buildType == matchedBuildType &&
                matchedFlavors.all { (dim, flavor) -> candidate.flavorsByDimension[dim] == flavor }
        }
    }

    private fun isCredibleTargetConfiguration(
        targetProject: Project,
        configurationName: String
    ): Boolean {
        if (configurationName == Dependency.DEFAULT_CONFIGURATION) {
            return true
        }
        if (configurationName !in targetProject.configurations.names) {
            return false
        }
        // Check name eligibility before calling findByName so unrelated lazy configurations are
        // never realized.
        val nameAllowed =
            if (getAndroidExtensionOrNull(targetProject) != null) {
                if (!configurationName.endsWith(RUNTIME_ELEMENTS_SUFFIX)) {
                    false
                } else {
                    val variantName = configurationName.removeSuffix(RUNTIME_ELEMENTS_SUFFIX)
                    val model = getAndroidVariantModel(targetProject)
                    model != null && model.variants.any { it.name == variantName }
                }
            } else {
                configurationName in nonAndroidRuntimeElementsNames
            }
        if (!nameAllowed) {
            return false
        }
        val configuration = targetProject.configurations.findByName(configurationName) ?: return false
        return configuration.isCanBeConsumed && !configuration.isCanBeResolved
    }

    private fun getAndroidVariantModel(project: Project): AndroidVariantModel? {
        val extension: Any = project.extensions.findByName("android") ?: return null
        return when (extension) {
            is ApplicationExtension -> {
                val buildTypes =
                    extension.buildTypes.names.mapNotNull { name ->
                        val bt = extension.buildTypes.findByName(name) ?: return@mapNotNull null
                        bt.name to bt.matchingFallbacks.toList()
                    }
                val flavorDimensions = extension.flavorDimensions.toList()
                val flavors =
                    extension.productFlavors.names.mapNotNull { name ->
                        val pf = extension.productFlavors.findByName(name) ?: return@mapNotNull null
                        Triple(pf.name, pf.dimension, pf.matchingFallbacks.toList())
                    }
                buildVariantModel(buildTypes, flavorDimensions, flavors)
            }

            is LibraryExtension -> {
                val buildTypes =
                    extension.buildTypes.names.mapNotNull { name ->
                        val bt = extension.buildTypes.findByName(name) ?: return@mapNotNull null
                        bt.name to bt.matchingFallbacks.toList()
                    }
                val flavorDimensions = extension.flavorDimensions.toList()
                val flavors =
                    extension.productFlavors.names.mapNotNull { name ->
                        val pf = extension.productFlavors.findByName(name) ?: return@mapNotNull null
                        Triple(pf.name, pf.dimension, pf.matchingFallbacks.toList())
                    }
                buildVariantModel(buildTypes, flavorDimensions, flavors)
            }

            else -> {
                null
            }
        }
    }

    private fun buildVariantModel(
        buildTypes: List<Pair<String, List<String>>>,
        declaredDimensions: List<String>,
        flavors: List<Triple<String, String?, List<String>>>
    ): AndroidVariantModel? {
        if (buildTypes.isEmpty()) {
            return null
        }
        val effectiveDimensions =
            if (declaredDimensions.isEmpty() && flavors.isNotEmpty()) {
                listOf(flavors.first().second ?: "")
            } else {
                declaredDimensions
            }
        val defaultDimension = effectiveDimensions.singleOrNull()
        val flavorsPerDimension =
            effectiveDimensions.mapNotNull { dim ->
                val matching =
                    flavors.filter { (_, flavorDim, _) ->
                        (flavorDim ?: defaultDimension) == dim
                    }
                matching.takeIf { it.isNotEmpty() }?.let { dim to it }
            }
        val populatedDimensions = flavorsPerDimension.map { it.first }

        var combinations: List<Pair<Map<String, String>, Map<String, List<String>>>> =
            listOf(emptyMap<String, String>() to emptyMap())
        for ((dim, dimFlavors) in flavorsPerDimension) {
            if (combinations.size * dimFlavors.size > MAX_VARIANT_COMBINATIONS) {
                return null
            }
            combinations =
                combinations.flatMap { (flavorMap, fallbackMap) ->
                    dimFlavors.map { (flavorName, _, fallbacks) ->
                        (flavorMap + (dim to flavorName)) to (fallbackMap + (dim to fallbacks))
                    }
                }
        }

        if (combinations.size * buildTypes.size > MAX_VARIANT_COMBINATIONS) {
            return null
        }
        val variants = mutableListOf<VariantSpec>()
        for ((flavorMap, fallbackMap) in combinations) {
            val flavorParts = populatedDimensions.map { flavorMap.getValue(it) }
            for ((btName, btFallbacks) in buildTypes) {
                val allParts = flavorParts + btName
                val variantName =
                    allParts.first() + allParts.drop(1).joinToString("") { capitalizeUs(it) }
                if (nonProductionComponentSuffixes.any { variantName.endsWith(it) }) {
                    continue
                }
                variants.add(
                    VariantSpec(
                        name = variantName,
                        buildType = btName,
                        buildTypeFallbacks = btFallbacks,
                        flavorsByDimension = flavorMap,
                        flavorFallbacksByDimension = fallbackMap
                    )
                )
            }
        }
        return AndroidVariantModel(populatedDimensions, variants)
    }

    private fun isTestFixturesDependency(dependency: ProjectDependency): Boolean =
        dependency.requestedCapabilities.any { it.name.endsWith(TEST_FIXTURES_CAPABILITY_SUFFIX) }

    /**
     * Resolves the Android SDK directory without reading `sdkComponents.sdkDirectory` (which
     * fails configuration when no SDK is configured). Evaluates sources lazily and short-circuits
     * on the first non-blank value so unused environment/system providers are not queried and an
     * invalid higher-precedence setting does not fall through to a different SDK.
     */
    internal fun findSdkDirectory(
        rootProjectDir: File,
        localProperties: Properties,
        providers: ProviderFactory
    ): File? {
        val configuredPath =
            localProperties.getProperty(PROP_SDK_DIR)?.trim()?.takeIf { it.isNotEmpty() }
                ?: providers
                    .environmentVariable(ENV_ANDROID_HOME)
                    .orNull
                    ?.trim()
                    ?.takeIf { it.isNotEmpty() }
                ?: providers
                    .environmentVariable(ENV_ANDROID_SDK_ROOT)
                    .orNull
                    ?.trim()
                    ?.takeIf { it.isNotEmpty() }
                ?: providers
                    .systemProperty(SYS_ANDROID_HOME)
                    .orNull
                    ?.trim()
                    ?.takeIf { it.isNotEmpty() }
                ?: return null
        val rawFile = File(configuredPath)
        val sdkDir =
            if (rawFile.isAbsolute) {
                rawFile.normalize()
            } else {
                File(rootProjectDir, configuredPath).normalize()
            }
        return sdkDir.takeIf { it.isDirectory }
    }

    /**
     * Probes only the two canonical AGP NDK locations: `<sdk>/ndk/<baseVersion>/source.properties`
     * and legacy `<sdk>/ndk-bundle/source.properties`, verifying `Pkg.Revision` via
     * [parseBaseNdkRevisionOrNull]. Never lists sibling folders under `ndk/`.
     *
     * If the canonical `<sdk>/ndk/<baseVersion>/source.properties` parses to a different valid
     * revision, returns [NdkProbeResult.UNKNOWN] immediately without falling through to legacy
     * `ndk-bundle` (matching AGP's `NdkLocatorKt`, which stops at `<sdk>/ndk/<baseVersion>` when a
     * valid revision is present). Unreadable or malformed metadata is also reported as
     * [NdkProbeResult.UNKNOWN] rather than throwing or emitting a false positive.
     */
    internal fun probeNdkVersion(
        sdkDirectory: File,
        version: String
    ): NdkProbeResult {
        val normalizedVersion = parseBaseNdkRevisionOrNull(version) ?: return NdkProbeResult.UNKNOWN
        val ndkRoot = File(sdkDirectory, NDK_DIR_NAME)
        val versionDir =
            try {
                val candidate = File(ndkRoot, normalizedVersion)
                if (candidate.toPath().normalize().parent != ndkRoot.toPath().normalize()) {
                    return NdkProbeResult.UNKNOWN
                }
                candidate
            } catch (_: InvalidPathException) {
                return NdkProbeResult.UNKNOWN
            }

        val sideBySide = probeNdkDirectory(versionDir, normalizedVersion)
        when (sideBySide) {
            DirectoryProbeResult.INSTALLED -> return NdkProbeResult.INSTALLED
            DirectoryProbeResult.MISMATCH -> return NdkProbeResult.UNKNOWN
            DirectoryProbeResult.MISSING, DirectoryProbeResult.UNKNOWN -> Unit
        }

        val legacy = probeNdkDirectory(File(sdkDirectory, LEGACY_NDK_BUNDLE_DIR_NAME), normalizedVersion)
        if (legacy == DirectoryProbeResult.INSTALLED) {
            return NdkProbeResult.INSTALLED
        }
        if (sideBySide == DirectoryProbeResult.UNKNOWN || legacy == DirectoryProbeResult.UNKNOWN) {
            return NdkProbeResult.UNKNOWN
        }
        return NdkProbeResult.MISSING
    }

    private fun probeNdkDirectory(
        ndkDirectory: File,
        expectedVersion: String
    ): DirectoryProbeResult {
        val sourceProperties = File(ndkDirectory, SOURCE_PROPERTIES_FILE)
        return when (val read = readPropertiesFile(sourceProperties)) {
            is PropertiesReadResult.Missing -> {
                DirectoryProbeResult.MISSING
            }

            is PropertiesReadResult.Unreadable -> {
                DirectoryProbeResult.UNKNOWN
            }

            is PropertiesReadResult.Loaded -> {
                val revision = read.properties.getProperty(PROP_NDK_REVISION)?.let(::parseBaseNdkRevisionOrNull)
                when {
                    revision == null -> DirectoryProbeResult.UNKNOWN
                    revision == expectedVersion -> DirectoryProbeResult.INSTALLED
                    else -> DirectoryProbeResult.MISMATCH
                }
            }
        }
    }

    private fun readPropertiesFile(file: File): PropertiesReadResult {
        val path =
            try {
                file.toPath()
            } catch (_: InvalidPathException) {
                return PropertiesReadResult.Unreadable
            }
        val bytes =
            try {
                Files.readAllBytes(path)
            } catch (_: NoSuchFileException) {
                val isSymlink =
                    try {
                        Files.isSymbolicLink(path)
                    } catch (_: SecurityException) {
                        true
                    }
                return if (isSymlink) PropertiesReadResult.Unreadable else PropertiesReadResult.Missing
            } catch (_: IOException) {
                return PropertiesReadResult.Unreadable
            } catch (_: SecurityException) {
                return PropertiesReadResult.Unreadable
            }
        val properties = Properties()
        return try {
            InputStreamReader(bytes.inputStream(), StandardCharsets.UTF_8.newDecoder()).use { reader ->
                properties.load(reader)
            }
            PropertiesReadResult.Loaded(properties)
        } catch (_: IOException) {
            PropertiesReadResult.Unreadable
        } catch (_: IllegalArgumentException) {
            PropertiesReadResult.Unreadable
        }
    }

    /**
     * Parses [version] using AGP's `NdkLocatorKt.parseRevision` / `Revision.FULL_REVISION_PATTERN`
     * rules, returning the normalized `major.minor.micro` base revision (with leading zeros and
     * valid preview suffixes removed), or `null` if invalid or fewer than three numeric components.
     */
    internal fun parseBaseNdkRevisionOrNull(version: String): String? {
        val match = ndkRevisionPattern.matchEntire(version) ?: return null
        val major = match.groupValues[1].toIntOrNull() ?: return null
        val minor = match.groupValues[2].toIntOrNull() ?: return null
        val micro = match.groupValues[3].toIntOrNull() ?: return null
        val preview = match.groupValues[4]
        if (preview.isNotEmpty() && preview.toIntOrNull() == null) {
            return null
        }
        return "$major.$minor.$micro"
    }

    /** Capitalizes [value] using [Locale.US] to match AGP variant naming (e.g. under `tr-TR`). */
    private fun capitalizeUs(value: String): String =
        value.replaceFirstChar { if (it.isLowerCase()) it.titlecase(Locale.US) else it.toString() }

    internal fun isGeneratedHostApp(
        hostAppProject: Project,
        flutterModuleProject: Project
    ): Boolean {
        val hostParent = canonicalOrAbsoluteParent(hostAppProject.projectDir) ?: return false
        val flutterParent = canonicalOrAbsoluteParent(flutterModuleProject.projectDir) ?: return false
        return hostParent == flutterParent && hostParent.name == EPHEMERAL_ANDROID_DIR
    }

    private fun canonicalOrAbsoluteParent(directory: File): File? {
        val resolved =
            try {
                directory.canonicalFile
            } catch (_: IOException) {
                directory.absoluteFile.normalize()
            }
        return resolved.parentFile
    }

    private fun getAndroidExtensionOrNull(project: Project): AgpCommonExtensionWrapper? {
        val extension: Any = project.extensions.findByName("android") ?: return null
        return when (extension) {
            is ApplicationExtension -> AgpCommonExtensionWrapper(extension)
            is LibraryExtension -> AgpCommonExtensionWrapper(extension)
            is DynamicFeatureExtension -> AgpCommonExtensionWrapper(extension)
            is TestExtension -> AgpCommonExtensionWrapper(extension)
            else -> null
        }
    }

    private fun buildWarningMessage(
        hostAppProjectPath: String,
        hostAppBuildFilePath: String,
        flutterModuleProjectPath: String,
        hostAppNdkVersion: String,
        normalizedHostAppNdkVersion: String,
        normalizedFlutterModuleNdkVersion: String?,
        isGeneratedHostApp: Boolean,
        flutterModuleNdkProbe: NdkProbeResult
    ): String {
        val configuredHostLabel =
            if (hostAppNdkVersion == normalizedHostAppNdkVersion) {
                hostAppNdkVersion
            } else {
                "$hostAppNdkVersion (base revision $normalizedHostAppNdkVersion)"
            }
        val installHostNdk =
            "install Android NDK $normalizedHostAppNdkVersion " +
                "(via Android Studio's SDK Manager or `sdkmanager \"ndk;$normalizedHostAppNdkVersion\"`)"
        val fix =
            when {
                isGeneratedHostApp -> {
                    val moduleNote =
                        if (normalizedFlutterModuleNdkVersion != null) {
                            " (Flutter module '$flutterModuleProjectPath' uses NDK $normalizedFlutterModuleNdkVersion)"
                        } else {
                            ""
                        }
                    "$installHostNdk. Do not edit $hostAppBuildFilePath directly because it is " +
                        "generated by Flutter; update Flutter and run `flutter pub get` (or remove " +
                        "`.android/` and run `flutter pub get`) to regenerate it$moduleNote."
                }

                normalizedFlutterModuleNdkVersion == null -> {
                    "$installHostNdk."
                }

                flutterModuleNdkProbe == NdkProbeResult.INSTALLED -> {
                    "$installHostNdk, or align '$hostAppProjectPath' with the installed NDK of " +
                        "'$flutterModuleProjectPath' by setting `ndkVersion = \"$normalizedFlutterModuleNdkVersion\"` " +
                        "in the `android` block of $hostAppBuildFilePath."
                }

                else -> {
                    "$installHostNdk, or install Android NDK $normalizedFlutterModuleNdkVersion and set " +
                        "`ndkVersion = \"$normalizedFlutterModuleNdkVersion\"` in the `android` block of " +
                        "$hostAppBuildFilePath to match '$flutterModuleProjectPath'."
                }
            }
        return "Warning: Android NDK $configuredHostLabel, configured for project '$hostAppProjectPath', " +
            "is not installed. The Android Gradle Plugin uses the host app's NDK to strip debug symbols " +
            "from native libraries such as libflutter.so. Without it, AGP skips stripping and packages " +
            "unstripped native libraries, which can make the APK or app bundle significantly larger. " +
            "To fix this, $fix"
    }
}
