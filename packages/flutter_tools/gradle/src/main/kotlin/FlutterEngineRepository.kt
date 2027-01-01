// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import org.gradle.api.GradleException
import org.gradle.api.InvalidUserCodeException
import org.gradle.api.IsolatedAction
import org.gradle.api.Project
import org.gradle.api.artifacts.dsl.RepositoryHandler
import org.gradle.api.artifacts.repositories.MavenArtifactRepository
import org.gradle.api.initialization.Settings
import org.gradle.api.initialization.resolve.RepositoriesMode
import org.gradle.api.plugins.ExtensionAware
import java.io.File
import java.net.URI

/**
 * Registers the Flutter engine Maven repository without calling `rootProject.allprojects` or
 * walking cross-project configurations/dependencies, while respecting Gradle's [RepositoriesMode]
 * and staying compatible with Isolated Projects.
 *
 * - During settings evaluation ([configureSettings], and the matching hook in
 *   `module_plugin_loader.gradle` for add-to-app hosts), an `io.flutter`-content-scoped Maven
 *   repository is always registered in `settings.dependencyResolutionManagement.repositories`, and
 *   both the configured [RepositoriesMode] and normalized repository URI are recorded on
 *   `settings.gradle.extensions.extraProperties`.
 * - Under [RepositoriesMode.PREFER_SETTINGS] and [RepositoriesMode.FAIL_ON_PROJECT_REPOS], no
 *   project-level `repositories` container is touched.
 * - Under [RepositoriesMode.PREFER_PROJECT], projects that leave `project.repositories` empty
 *   inherit the settings repository automatically. For projects that declare their own
 *   `project.repositories` (which causes Gradle to ignore settings repositories for that project),
 *   settings installs a strictly project-local `gradle.lifecycle.afterProject` [IsolatedAction]
 *   that appends the `io.flutter`-scoped repository when `project.repositories` is non-empty, or
 *   attaches a live `project.repositories.whenObjectAdded` listener when it is still empty so a
 *   repository added later (for example, by a sibling plugin calling
 *   `rootProject.allprojects { repositories { ... } }` after the project finishes evaluating) also
 *   triggers registration without inspecting configurations or dependencies.
 * - If a project resolves a different normalized engine repository URI than settings recorded (for
 *   example, via `rootProject.ext["local-engine-repo"]`), configuration always fails fast so every
 *   project in the build resolves from a single settings-visible engine repository (preventing
 *   split hosted/local resolution or silent `+` routing to the hosted repo).
 */
internal object FlutterEngineRepository {
    internal const val FLUTTER_ENGINE_GROUP = "io.flutter"
    internal const val PROP_REPOSITORIES_MODE = "flutter.internal.repositoriesMode"
    internal const val PROP_SETTINGS_REPOSITORY_URI = "flutter.internal.settingsRepositoryUri"
    internal const val PROP_AFTER_PROJECT_HOOK_REGISTERED = "flutter.internal.afterProjectHookRegistered"
    internal const val PROP_OWNED_REPOSITORY = "flutter.internal.engineRepository"

    /**
     * Registers the `io.flutter`-scoped Maven repository returned by [resolveRepositoryUri] in
     * `settings.dependencyResolutionManagement.repositories`, records the build's
     * [RepositoriesMode] and normalized URI on `settings.gradle.extensions.extraProperties`, and
     * under [RepositoriesMode.PREFER_PROJECT] registers a project-local
     * `gradle.lifecycle.afterProject` hook for projects that declare their own repositories.
     *
     * Must be called before Gradle locks `dependencyResolutionManagement` (for example, inside
     * `settings.gradle.settingsEvaluated`).
     */
    fun configureSettings(
        settings: Settings,
        resolveRepositoryUri: () -> URI
    ) {
        val extra = settings.gradle.extensions.extraProperties
        if (extra.has(PROP_REPOSITORIES_MODE) && extra.has(PROP_SETTINGS_REPOSITORY_URI)) {
            return
        }
        val drm = settings.dependencyResolutionManagement
        val mode: RepositoriesMode = drm.repositoriesMode.get()
        val repositoryUri = resolveRepositoryUri()
        val normalizedUri = normalizeRepositoryUri(repositoryUri)
        addMavenRepositoryIfAbsent(drm.repositories, repositoryUri)

        extra.set(PROP_REPOSITORIES_MODE, mode.name)
        extra.set(PROP_SETTINGS_REPOSITORY_URI, normalizedUri)
        if (mode == RepositoriesMode.PREFER_PROJECT && !extra.has(PROP_AFTER_PROJECT_HOOK_REGISTERED)) {
            settings.gradle.lifecycle.afterProject(
                AppendFlutterEngineRepositoryAction(repositoryUri.toString())
            )
            extra.set(PROP_AFTER_PROJECT_HOOK_REGISTERED, true)
        }
    }

    /**
     * Ensures [project] resolves the Flutter engine Maven repository at [repositoryUri] during
     * [project]'s evaluation using strictly project-local repository operations.
     */
    fun configureProject(
        project: Project,
        repositoryUri: URI
    ) {
        val recordedMode = getRecordedRepositoriesMode(project)
        val settingsUri = getRecordedSettingsRepositoryUri(project)
        val normalizedTarget = normalizeRepositoryUri(repositoryUri)

        if (settingsUri != null && normalizedTarget != settingsUri) {
            throw settingsRepositoryMismatchException(project, settingsUri, normalizedTarget, recordedMode)
        }

        if (recordedMode != null && recordedMode != RepositoriesMode.PREFER_PROJECT) {
            return
        }

        if (settingsUri != null) {
            // If `project` already declared repositories (for example, via `allprojects` in the
            // root build script), append immediately so callers inspecting `project.repositories`
            // during evaluation observe it; `afterProject` deduplicates the Flutter-owned entry.
            if (project.repositories.isNotEmpty()) {
                addMavenRepositoryIfAbsent(project.repositories, repositoryUri)
            }
            return
        }

        addProjectRepositoryWithHint(project, repositoryUri, recordedMode)
    }

    /**
     * Same as [configureProject] for callers already running inside an `afterEvaluate` callback
     * where [project]'s build script has finished declaring its repositories.
     */
    fun configureEvaluatedProject(
        project: Project,
        repositoryUri: URI
    ) {
        val recordedMode = getRecordedRepositoriesMode(project)
        val settingsUri = getRecordedSettingsRepositoryUri(project)
        val normalizedTarget = normalizeRepositoryUri(repositoryUri)

        if (settingsUri != null && normalizedTarget != settingsUri) {
            throw settingsRepositoryMismatchException(project, settingsUri, normalizedTarget, recordedMode)
        }

        if (recordedMode != null && recordedMode != RepositoriesMode.PREFER_PROJECT) {
            return
        }

        if (settingsUri != null) {
            // Settings already registered this exact URI under PREFER_PROJECT and installed the
            // project-local `afterProject` hook for projects declaring their own repositories.
            return
        }

        addProjectRepositoryWithHint(project, repositoryUri, recordedMode)
    }

    /**
     * Adds a Flutter-owned Maven repository pointing to [repositoryUri] (scoped to
     * [FLUTTER_ENGINE_GROUP]) to [repositories] unless a Flutter-owned [MavenArtifactRepository]
     * already points to the same normalized URI.
     *
     * User-declared repositories with the same URL (and any content filters on them) are left
     * untouched and do not suppress registration, because a user entry may exclude
     * [FLUTTER_ENGINE_GROUP]. Leaves the repository's default Gradle name (`"maven"`, uniquified
     * by Gradle if already taken) untouched so callers that look up the default Maven entry (such
     * as `engine_dependency_proxy_test.dart`) continue to find it.
     */
    internal fun addMavenRepositoryIfAbsent(
        repositories: RepositoryHandler,
        repositoryUri: URI
    ): Boolean {
        val normalizedTarget = normalizeRepositoryUri(repositoryUri)
        val alreadyPresent =
            repositories.any { repository ->
                repository is MavenArtifactRepository &&
                    isFlutterOwnedRepository(repository) &&
                    repository.url?.let(::normalizeRepositoryUri) == normalizedTarget
            }
        if (alreadyPresent) {
            return false
        }
        repositories.maven {
            url = repositoryUri
            content {
                includeGroup(FLUTTER_ENGINE_GROUP)
            }
            // Mark ownership before `maven {}` inserts the repository into the container so live
            // `whenObjectAdded` listeners recognize Flutter-owned entries immediately.
            if (this is ExtensionAware) {
                extensions.extraProperties.set(PROP_OWNED_REPOSITORY, true)
            }
        }
        return true
    }

    internal fun normalizeRepositoryUri(uri: URI): String {
        val normalized =
            if (
                uri.scheme.equals("file", ignoreCase = true) &&
                !uri.isOpaque &&
                uri.authority.isNullOrEmpty() &&
                uri.rawQuery == null &&
                uri.rawFragment == null
            ) {
                File(uri)
                    .toPath()
                    .normalize()
                    .toUri()
                    .toString()
            } else {
                uri.normalize().toString()
            }
        return normalized.trimEnd('/')
    }

    internal fun getRecordedRepositoriesMode(project: Project): RepositoriesMode? {
        val extra = project.gradle.extensions.extraProperties
        if (!extra.has(PROP_REPOSITORIES_MODE)) {
            return null
        }
        val raw = extra.get(PROP_REPOSITORIES_MODE) as? String ?: return null
        return RepositoriesMode.entries.firstOrNull { it.name == raw }
    }

    internal fun getRecordedSettingsRepositoryUri(project: Project): String? {
        val extra = project.gradle.extensions.extraProperties
        if (!extra.has(PROP_SETTINGS_REPOSITORY_URI)) {
            return null
        }
        return extra.get(PROP_SETTINGS_REPOSITORY_URI) as? String
    }

    private fun isFlutterOwnedRepository(repository: Any): Boolean {
        val extra = (repository as? ExtensionAware)?.extensions?.extraProperties ?: return false
        return extra.has(PROP_OWNED_REPOSITORY) && extra.get(PROP_OWNED_REPOSITORY) == true
    }

    private fun addProjectRepositoryWithHint(
        project: Project,
        repositoryUri: URI,
        recordedMode: RepositoriesMode?
    ) {
        try {
            addMavenRepositoryIfAbsent(project.repositories, repositoryUri)
        } catch (e: InvalidUserCodeException) {
            if (recordedMode == null) {
                // Keep cause unset so Gradle prints this hint instead of unwrapping to `e` alone;
                // attach `e` as suppressed to retain its stack trace under `--stacktrace`.
                throw InvalidUserCodeException(
                    "${e.message}\n" +
                        "To use RepositoriesMode.FAIL_ON_PROJECT_REPOS with Flutter, apply the " +
                        "'dev.flutter.flutter-plugin-loader' plugin (or 'include_flutter.groovy' " +
                        "for add-to-app modules) in settings.gradle(.kts)."
                ).apply { addSuppressed(e) }
            }
            throw e
        }
    }

    private fun settingsRepositoryMismatchException(
        project: Project,
        settingsUri: String,
        requestedUri: String,
        recordedMode: RepositoriesMode?
    ): GradleException {
        val modeDetail = recordedMode?.name ?: RepositoriesMode.PREFER_PROJECT.name
        return GradleException(
            "Flutter engine Maven repository mismatch for project '${project.path}': " +
                "settings registered '$settingsUri', but this project resolved '$requestedUri' " +
                "(RepositoriesMode.$modeDetail). Pass overrides such as 'local-engine-repo' or " +
                "'flutter.sdk' via a Gradle property (-P) or gradle.properties so they are " +
                "visible during settings evaluation."
        )
    }

    private class AppendFlutterEngineRepositoryAction(
        private val repositoryUriString: String
    ) : IsolatedAction<Project> {
        override fun execute(target: Project) {
            if (target.state.failure != null) {
                return
            }
            val repositoryUri = URI(repositoryUriString)
            if (target.repositories.isNotEmpty()) {
                addMavenRepositoryIfAbsent(target.repositories, repositoryUri)
            } else {
                // Keep a live project-local listener while `target.repositories` is empty so a
                // repository added later (including inside `afterEvaluate` or by a plugin evaluated
                // after `target` via `rootProject.allprojects { repositories { ... } }`) also
                // receives the Flutter engine repository once settings repositories stop applying.
                target.repositories.whenObjectAdded {
                    if (target.state.failure == null && !isFlutterOwnedRepository(this)) {
                        addMavenRepositoryIfAbsent(target.repositories, repositoryUri)
                    }
                }
            }
        }
    }
}
