// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import org.gradle.api.GradleException
import org.gradle.api.Project
import org.gradle.api.configuration.BuildFeatures
import org.gradle.api.file.Directory
import org.gradle.api.initialization.Settings
import org.gradle.api.internal.project.ProjectInternal
import org.gradle.api.provider.ProviderFactory
import org.gradle.internal.os.OperatingSystem
import org.gradle.kotlin.dsl.support.serviceOf
import java.io.File
import java.io.StringReader
import java.net.URI
import java.nio.charset.StandardCharsets
import java.nio.file.Paths
import java.util.Properties

/**
 * Resolved paths for a locally built Flutter engine, populated only when
 * [FlutterSdkConfiguration.PROP_LOCAL_ENGINE_REPO] is set.
 */
internal data class LocalEngineConfiguration(
    val repository: String,
    val engine: String,
    val engineHost: String,
    val engineSrcPath: String
)

/**
 * Immutable Flutter SDK, engine artifact, and app-version metadata resolved during Gradle
 * configuration.
 *
 * These values are needed eagerly while configuring a build (for `apply(from = ...)`,
 * `dependencies.add`, `repositories.maven`, and [FlutterExtension]), so they cannot stay wrapped
 * in lazy task inputs. Reading files, Gradle properties, and environment variables through
 * [ProviderFactory] registers them as configuration-cache inputs without reaching for raw
 * `System.getenv`, `File.readText`, or `project.properties` lookups.
 */
internal data class FlutterSdkConfiguration(
    val flutterRoot: File,
    val flutterExecutable: File,
    val engineVersion: String,
    val engineRealm: String,
    val engineRepositoryUri: URI,
    val localEngine: LocalEngineConfiguration?,
    val versionCode: String,
    val versionName: String
) {
    companion object {
        const val PROP_FLUTTER_SDK = "flutter.sdk"
        const val PROP_FLUTTER_VERSION_CODE = "flutter.versionCode"
        const val PROP_FLUTTER_VERSION_NAME = "flutter.versionName"
        const val PROP_LOCAL_ENGINE_REPO = FlutterPlugin.PROP_LOCAL_ENGINE_REPO
        const val PROP_LOCAL_ENGINE_OUT = "local-engine-out"
        const val PROP_LOCAL_ENGINE_HOST_OUT = "local-engine-host-out"
        const val ENV_FLUTTER_ROOT = "FLUTTER_ROOT"
        const val EXTRA_FLUTTER_SDK_PATH = "flutterSdkPath"
        const val LOCAL_PROPERTIES_FILE = "local.properties"
        const val DEFAULT_VERSION_CODE = "1"
        const val DEFAULT_VERSION_NAME = "1.0"
        const val LOCAL_ENGINE_VERSION = "+"

        internal const val FLUTTER_SDK_NOT_FOUND_MESSAGE =
            "Flutter SDK not found. Define location with flutter.sdk in the " +
                "local.properties file or with a FLUTTER_ROOT environment variable."

        // Require at least two characters before ':' so Windows drive letters (such as `C:\...`)
        // are treated as filesystem paths rather than URI schemes.
        private val URI_SCHEME_REGEX = Regex("^[a-zA-Z][a-zA-Z0-9+.-]+:.*")

        /** Resolves Flutter SDK and engine metadata for [project]. */
        fun from(
            project: Project,
            isWindows: Boolean = OperatingSystem.current().isWindows
        ): FlutterSdkConfiguration {
            val providers = project.providers
            val projectDirectory = project.layout.projectDirectory
            val settingsDir = project.layout.settingsDirectory.asFile
            val isolatedProjectsActive = isIsolatedProjectsActive(project)
            val parentLocalPropertiesFile: File? =
                project.projectDir.parentFile?.let { File(it, LOCAL_PROPERTIES_FILE) }

            var loadedParentLocalProperties: Properties? = null

            fun parentLocalProperties(): Properties =
                loadedParentLocalProperties ?: run {
                    val loaded =
                        if (parentLocalPropertiesFile != null) {
                            readPropertiesUtf8(providers, projectDirectory, parentLocalPropertiesFile)
                        } else {
                            Properties()
                        }
                    loadedParentLocalProperties = loaded
                    loaded
                }

            val flutterRoot: File =
                resolveFlutterSdkDirectory(
                    project = project,
                    settingsDir = settingsDir,
                    parentLocalPropertiesFile = parentLocalPropertiesFile,
                    parentLocalProperties = ::parentLocalProperties,
                    isolatedProjectsActive = isolatedProjectsActive
                )
            if (!flutterRoot.isDirectory) {
                throw GradleException("flutter.sdk must point to the Flutter SDK directory")
            }

            val flutterExecutable =
                Paths
                    .get(
                        flutterRoot.absolutePath,
                        "bin",
                        getExecutableNameForPlatform("flutter", isWindows)
                    ).toFile()

            val useLocalEngine =
                if (isolatedProjectsActive) {
                    project.extensions.extraProperties.has(PROP_LOCAL_ENGINE_REPO) ||
                        providers.gradleProperty(PROP_LOCAL_ENGINE_REPO).isPresent
                } else {
                    FlutterPluginUtils.shouldProjectUseLocalEngine(project)
                }
            val engineVersion: String
            val engineRealm: String
            val engineRepositoryUri: URI
            val localEngine: LocalEngineConfiguration?
            if (useLocalEngine) {
                val rawLocalEngineRepo =
                    readProjectProperty(project, PROP_LOCAL_ENGINE_REPO, isolatedProjectsActive)
                        ?: throw GradleException("$PROP_LOCAL_ENGINE_REPO must be a non-null string path.")
                val localEngineRepo = stripRepositoryWhitespace(rawLocalEngineRepo)
                val resolvedLocalEngineRepoUri = resolveRepositoryUri(rawLocalEngineRepo, settingsDir)
                val engineOutPath =
                    readProjectProperty(project, PROP_LOCAL_ENGINE_OUT, isolatedProjectsActive)
                        ?: throw GradleException("$PROP_LOCAL_ENGINE_OUT must be set when $PROP_LOCAL_ENGINE_REPO is specified.")
                val engineOut: File = project.file(engineOutPath)
                if (!engineOut.isDirectory) {
                    throw GradleException("local-engine-out must point to a local engine build")
                }
                val engineSrcPath =
                    engineOut.parentFile?.parent
                        ?: throw GradleException("local-engine-out must point to a local engine build")

                val engineHostOutPath =
                    readProjectProperty(project, PROP_LOCAL_ENGINE_HOST_OUT, isolatedProjectsActive)
                        ?: throw GradleException("$PROP_LOCAL_ENGINE_HOST_OUT must be set when $PROP_LOCAL_ENGINE_REPO is specified.")
                val engineHostOut: File = project.file(engineHostOutPath)
                if (!engineHostOut.isDirectory) {
                    throw GradleException("local-engine-host-out must point to a local engine host build")
                }

                engineVersion = LOCAL_ENGINE_VERSION
                engineRealm = ""
                engineRepositoryUri = resolvedLocalEngineRepoUri
                localEngine =
                    LocalEngineConfiguration(
                        repository = localEngineRepo,
                        engine = engineOut.name,
                        engineHost = engineHostOut.name,
                        engineSrcPath = engineSrcPath
                    )
            } else {
                val engineStampFile =
                    Paths.get(flutterRoot.absolutePath, "bin", "cache", "engine.stamp").toFile()
                val engineStampContent =
                    readRequiredFileUtf8(providers, projectDirectory, engineStampFile).trim()
                engineVersion = "1.0.0-$engineStampContent"
                engineRealm = readEngineRealm(providers, projectDirectory, flutterRoot)
                engineRepositoryUri = URI(formatHostedRepositoryUrl(providers, engineRealm))
                localEngine = null
            }

            // In standard apps (`android/app`), `settingsDirectory` and `projectDir.parentFile`
            // both point to `android/local.properties`, so reuse the parsed properties when already
            // loaded. In add-to-app builds (`:flutter` under `<module>/.android/Flutter`) or nested
            // subprojects, the settings directory's `local.properties` is a distinct file and
            // continues to supply `flutter.versionCode` and `flutter.versionName`.
            val settingsLocalPropertiesFile: File =
                project.layout.settingsDirectory
                    .file(LOCAL_PROPERTIES_FILE)
                    .asFile
            val rootLocalProperties: Properties =
                if (
                    parentLocalPropertiesFile != null &&
                    parentLocalPropertiesFile.absoluteFile.normalize() ==
                    settingsLocalPropertiesFile.absoluteFile.normalize()
                ) {
                    loadedParentLocalProperties
                        ?: readPropertiesUtf8(providers, projectDirectory, settingsLocalPropertiesFile)
                } else {
                    readPropertiesUtf8(providers, projectDirectory, settingsLocalPropertiesFile)
                }

            return FlutterSdkConfiguration(
                flutterRoot = flutterRoot,
                flutterExecutable = flutterExecutable,
                engineVersion = engineVersion,
                engineRealm = engineRealm,
                engineRepositoryUri = engineRepositoryUri,
                localEngine = localEngine,
                versionCode = rootLocalProperties.getProperty(PROP_FLUTTER_VERSION_CODE, DEFAULT_VERSION_CODE),
                versionName = rootLocalProperties.getProperty(PROP_FLUTTER_VERSION_NAME, DEFAULT_VERSION_NAME)
            )
        }

        /**
         * Resolves the Flutter SDK path during settings evaluation and caches it on
         * `settings.extraProperties` under [EXTRA_FLUTTER_SDK_PATH] when not already set.
         *
         * If `-Pflutter.sdk` / `gradle.properties` supplies a relative path that does not resolve
         * to an existing directory under `settings.settingsDir` (such as a legacy project-relative
         * override like `-Pflutter.sdk=../../sdk` aimed at `android/app`), `local.properties` is
         * consulted first so settings evaluation can still load the SDK while project evaluation
         * validates and resolves the override against `settingsDir` and then `projectDir`.
         */
        fun resolveFlutterSdkPath(settings: Settings): String {
            val extra = settings.extensions.extraProperties
            if (extra.has(EXTRA_FLUTTER_SDK_PATH)) {
                val existing = extra.get(EXTRA_FLUTTER_SDK_PATH) as? String
                if (existing != null) {
                    return existing
                }
            }
            val settingsDir = settings.settingsDir
            val gradleSdkPath = settings.providers.gradleProperty(PROP_FLUTTER_SDK).orNull
            val missingRelativeGradleSdk =
                gradleSdkPath != null && isMissingRelativeDirectory(settingsDir, gradleSdkPath)
            val localSdkPath: String? =
                if (gradleSdkPath == null || missingRelativeGradleSdk) {
                    val localPropertiesFile = File(settingsDir, LOCAL_PROPERTIES_FILE)
                    readPropertiesUtf8(
                        settings.providers,
                        settings.layout.settingsDirectory,
                        localPropertiesFile
                    ).getProperty(PROP_FLUTTER_SDK)
                } else {
                    null
                }
            val resolved: String =
                when {
                    gradleSdkPath != null && !missingRelativeGradleSdk -> gradleSdkPath
                    localSdkPath != null -> localSdkPath
                    gradleSdkPath != null -> gradleSdkPath
                    else ->
                        settings.providers.environmentVariable(ENV_FLUTTER_ROOT).orNull
                            ?: throw GradleException(FLUTTER_SDK_NOT_FOUND_MESSAGE)
                }
            extra.set(EXTRA_FLUTTER_SDK_PATH, resolved)
            return resolved
        }

        /**
         * Resolves the Flutter engine Maven repository [URI] from [localEngineRepo] if provided,
         * or from `FLUTTER_STORAGE_BASE_URL` and `<flutterRoot>/bin/cache/engine.realm` otherwise.
         */
        fun resolveEngineRepositoryUri(
            providers: ProviderFactory,
            baseDirectory: Directory,
            baseDir: File,
            flutterRoot: File,
            localEngineRepo: String?
        ): URI {
            if (localEngineRepo != null) {
                return resolveRepositoryUri(localEngineRepo, baseDir)
            }
            val engineRealm = readEngineRealm(providers, baseDirectory, flutterRoot)
            return URI(formatHostedRepositoryUrl(providers, engineRealm))
        }

        internal fun resolveRepositoryUri(
            repositoryUrl: String,
            baseDir: File
        ): URI {
            val trimmed = stripRepositoryWhitespace(repositoryUrl)
            require(trimmed.isNotEmpty()) { "Cannot convert '$repositoryUrl' to URI." }
            return if (URI_SCHEME_REGEX.matches(trimmed)) {
                URI(trimmed)
            } else {
                resolveFile(baseDir, trimmed).toURI()
            }
        }

        internal fun resolveFile(
            baseDir: File,
            path: String
        ): File {
            val file = File(path)
            return if (file.isAbsolute) file else File(baseDir, path)
        }

        internal fun getExecutableNameForPlatform(
            baseExecutableName: String,
            isWindows: Boolean = OperatingSystem.current().isWindows
        ): String = if (isWindows) "$baseExecutableName.bat" else baseExecutableName

        // Match Java 11's `String.strip()` in `module_plugin_loader.gradle`.
        private fun stripRepositoryWhitespace(value: String): String = value.trim { Character.isWhitespace(it) }

        private fun isMissingRelativeDirectory(
            baseDir: File,
            rawPath: String
        ): Boolean = !File(rawPath).isAbsolute && !resolveFile(baseDir, rawPath).isDirectory

        private fun resolveFlutterSdkDirectory(
            project: Project,
            settingsDir: File,
            parentLocalPropertiesFile: File?,
            parentLocalProperties: () -> Properties,
            isolatedProjectsActive: Boolean
        ): File {
            // Gradle's `ProjectPropertySettingBuildLoader` also copies `-P` and `gradle.properties`
            // entries into `project.extensions.extraProperties`. Treat `extraProperties` as a
            // project-local override only when it differs from `providers.gradleProperty` so
            // shared `-Pflutter.sdk` / `gradle.properties` paths still resolve against `settingsDir`.
            val gradlePath = project.providers.gradleProperty(PROP_FLUTTER_SDK).orNull
            val extra = project.extensions.extraProperties
            if (extra.has(PROP_FLUTTER_SDK)) {
                val extraPath = extra.get(PROP_FLUTTER_SDK) as? String
                if (extraPath != null && extraPath != gradlePath) {
                    return resolveFile(project.projectDir, extraPath).absoluteFile.normalize()
                }
            }

            if (gradlePath != null) {
                return resolveSharedSdkDirectory(settingsDir, project.projectDir, gradlePath)
            }

            if (!isolatedProjectsActive) {
                val inheritedPath = project.findProperty(PROP_FLUTTER_SDK) as? String
                if (inheritedPath != null) {
                    return resolveSharedSdkDirectory(settingsDir, project.projectDir, inheritedPath)
                }
            }

            val localPropertiesPath = parentLocalProperties().getProperty(PROP_FLUTTER_SDK)
            if (localPropertiesPath != null) {
                val baseDir = parentLocalPropertiesFile?.parentFile ?: settingsDir
                return resolveFile(baseDir, localPropertiesPath).absoluteFile.normalize()
            }

            val envPath = project.providers.environmentVariable(ENV_FLUTTER_ROOT).orNull
            if (envPath != null) {
                return resolveSharedSdkDirectory(settingsDir, project.projectDir, envPath)
            }

            throw GradleException(FLUTTER_SDK_NOT_FOUND_MESSAGE)
        }

        // Resolve shared SDK inputs (`-Pflutter.sdk`, inherited `rootProject.ext["flutter.sdk"]`,
        // and `FLUTTER_ROOT`) against `settingsDir` so settings and project phases agree. If a
        // relative path does not exist under `settingsDir`, fall back to `projectDir` to preserve
        // compatibility with legacy app-relative overrides such as `-Pflutter.sdk=../../sdk`.
        private fun resolveSharedSdkDirectory(
            settingsDir: File,
            projectDir: File,
            rawPath: String
        ): File {
            val primary = resolveFile(settingsDir, rawPath).absoluteFile.normalize()
            if (
                File(rawPath).isAbsolute ||
                primary.isDirectory ||
                settingsDir.absoluteFile.normalize() == projectDir.absoluteFile.normalize()
            ) {
                return primary
            }
            val projectRelative = resolveFile(projectDir, rawPath).absoluteFile.normalize()
            return if (projectRelative.isDirectory) projectRelative else primary
        }

        private fun isIsolatedProjectsActive(project: Project): Boolean =
            if (project is ProjectInternal) {
                project
                    .serviceOf<BuildFeatures>()
                    .isolatedProjects.active
                    .getOrElse(false)
            } else {
                false
            }

        // Check `project.extensions.extraProperties` and `providers.gradleProperty` first, then
        // fall back to `project.findProperty` (configuration-cache tracked without materializing
        // `project.properties`) when Isolated Projects is inactive so inherited parent-project
        // extra properties such as `rootProject.ext["local-engine-repo"]` still apply. Under
        // Isolated Projects, probing a parent project's dynamic scope is prohibited by Gradle.
        private fun readProjectProperty(
            project: Project,
            name: String,
            isolatedProjectsActive: Boolean
        ): String? {
            val extra = project.extensions.extraProperties
            if (extra.has(name)) {
                val value = extra.get(name) as? String
                if (value != null) {
                    return value
                }
            }
            return project.providers.gradleProperty(name).orNull
                ?: if (isolatedProjectsActive) null else project.findProperty(name) as? String
        }

        private fun readEngineRealm(
            providers: ProviderFactory,
            baseDirectory: Directory,
            flutterRoot: File
        ): String {
            val engineRealmFile =
                Paths.get(flutterRoot.absolutePath, "bin", "cache", "engine.realm").toFile()
            return readRequiredFileUtf8(providers, baseDirectory, engineRealmFile).trim()
        }

        private fun formatHostedRepositoryUrl(
            providers: ProviderFactory,
            engineRealm: String
        ): String {
            val hostedRepository: String =
                providers.environmentVariable(FlutterPluginConstants.FLUTTER_STORAGE_BASE_URL).orNull
                    ?: FlutterPluginConstants.DEFAULT_MAVEN_HOST
            val realmPrefix = if (engineRealm.isEmpty()) "" else "$engineRealm/"
            return "$hostedRepository/${realmPrefix}download.flutter.io"
        }

        // Decode `asBytes` as UTF-8 instead of calling `asText`, because Gradle's
        // `FileTextValueSource` delegates to `Charset.defaultCharset()` (which is not UTF-8 on
        // JDK 17 on Windows).
        internal fun readPropertiesUtf8(
            providers: ProviderFactory,
            baseDirectory: Directory,
            propertiesFile: File
        ): Properties {
            val bytes =
                providers.fileContents(baseDirectory.file(propertiesFile.absolutePath)).asBytes.orNull
                    ?: return Properties()
            return Properties().apply {
                StringReader(String(bytes, StandardCharsets.UTF_8)).use(::load)
            }
        }

        private fun readRequiredFileUtf8(
            providers: ProviderFactory,
            baseDirectory: Directory,
            file: File
        ): String {
            val bytes =
                providers.fileContents(baseDirectory.file(file.absolutePath)).asBytes.orNull
                    ?: throw GradleException("Could not read required Flutter engine file: ${file.absolutePath}")
            return String(bytes, StandardCharsets.UTF_8)
        }
    }
}
