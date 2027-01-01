// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import org.gradle.api.GradleException
import org.gradle.api.model.ObjectFactory
import org.gradle.api.provider.ProviderFactory
import java.io.File
import java.nio.charset.StandardCharsets

/**
 * Metadata for an Android plugin entry parsed from `.flutter-plugins-dependencies`.
 *
 * The JSON schema is produced by `_createPluginMapOfPlatform` in
 * `packages/flutter_tools/lib/src/flutter_plugins.dart`.
 */
internal data class AndroidPluginMetadata(
    val name: String,
    val path: String,
    val dependencies: List<String>,
    val devDependency: Boolean,
    val nativeBuild: Boolean = true
)

/**
 * Reads and parses Android plugin metadata from `<flutterSourceDirectory>/.flutter-plugins-dependencies`.
 *
 * This replaces the dynamic `apply(from = ".../native_plugin_loader.gradle.kts")` + reflection path
 * (`NativePluginLoaderReflectionBridge`) inside the compiled Flutter Gradle plugins.
 *
 * Why this cannot be a Gradle execution-time task (https://github.com/flutter/flutter/issues/184419):
 *  - [FlutterAppPluginLoaderPlugin] runs during Gradle's initialization phase (settings evaluation)
 *    and must call `settings.include(":<name>")` and assign `projectDir` before any `Project` or
 *    `Task` instances exist.
 *  - `PluginHandler` runs during project configuration to locate those included projects, attach
 *    the `flutter` extension, and declare Gradle project dependencies.
 *  - Plugin discovery does not access any AGP DSL APIs.
 *
 * Files are read via [ProviderFactory.fileContents] as raw bytes and decoded explicitly as UTF-8 so
 * Gradle's configuration cache tracks `.flutter-plugins-dependencies` (including its absence) as a
 * configuration input and decoding is independent of the JVM's default charset (notably on Windows
 * with JDK 17). Unlike a task output, `.flutter-plugins-dependencies` is generated ahead of Gradle
 * invocation by `flutter pub get`, so evaluating `.orNull` during settings/project configuration is
 * intentional and required.
 *
 * This object is intentionally stateless: Gradle daemons retain loaded plugin classes across builds,
 * so a static cache would serve stale plugin lists after `.flutter-plugins-dependencies` changes.
 *
 * Note: `packages/flutter_tools/gradle/src/main/scripts/native_plugin_loader.gradle.kts` is still
 * retained solely for `packages/flutter_tools/gradle/module_plugin_loader.gradle`, which legacy
 * add-to-app hosts apply via `gradle.apply from:` before `includeBuild` puts compiled plugin
 * classes on the classpath (https://github.com/flutter/flutter/issues/166461).
 */
internal object NativePluginLoader {
    // Must match _kFlutterPluginsHasNativeBuildKey in
    // packages/flutter_tools/lib/src/flutter_plugins.dart.
    const val NATIVE_BUILD_KEY: String = "native_build"

    const val FLUTTER_PLUGINS_DEPENDENCIES_FILE: String = ".flutter-plugins-dependencies"

    /**
     * Returns the Android plugins under [flutterSourceDirectory] that require a native build
     * (`native_build` is `true`, `null`, or omitted), or an empty list when
     * `.flutter-plugins-dependencies` does not exist or contains no `plugins.android` entry.
     *
     * @throws GradleException if `.flutter-plugins-dependencies` exists but is not a regular file
     *   (for example, a directory).
     */
    fun getPlugins(
        providers: ProviderFactory,
        objects: ObjectFactory,
        flutterSourceDirectory: File
    ): List<AndroidPluginMetadata> {
        val dependenciesFile =
            File(flutterSourceDirectory, FLUTTER_PLUGINS_DEPENDENCIES_FILE)
                .toPath()
                .toAbsolutePath()
                .normalize()
                .toFile()
        val dependenciesFileProperty = objects.fileProperty().fileValue(dependenciesFile)
        val rawBytes: ByteArray? = providers.fileContents(dependenciesFileProperty).asBytes.orNull
        if (rawBytes == null) {
            if (dependenciesFile.exists()) {
                val kind = if (dependenciesFile.isDirectory) "a directory" else "a non-regular file"
                throw GradleException(
                    "Expected a regular file at ${dependenciesFile.path}, but found $kind."
                )
            }
            return emptyList()
        }
        return parsePlugins(rawBytes.toString(StandardCharsets.UTF_8))
    }

    /**
     * Parses the JSON text of `.flutter-plugins-dependencies` and returns only the Android plugins
     * that require a native build.
     */
    internal fun parsePlugins(jsonText: String): List<AndroidPluginMetadata> {
        val root: JsonElement = Json.parseToJsonElement(jsonText)
        val meta: JsonObject =
            root as? JsonObject ?: error("Parsed JSON is not a Map<String, Any>: $root")
        val pluginsMap: JsonObject =
            meta["plugins"] as? JsonObject ?: error("Metadata 'plugins' is not a Map: $meta")
        val androidPluginsElement: JsonElement? = pluginsMap["android"]
        if (androidPluginsElement == null || androidPluginsElement is JsonNull) {
            return emptyList()
        }
        val androidPlugins: JsonArray =
            androidPluginsElement as? JsonArray
                ?: error("Metadata 'plugins.android' is not a List: $meta")

        return androidPlugins.mapNotNull { entry ->
            parseAndroidPlugin(entry).takeIf { it.nativeBuild }
        }
    }

    private fun parseAndroidPlugin(entry: JsonElement): AndroidPluginMetadata {
        val androidPlugin: JsonObject =
            entry as? JsonObject ?: error("androidPlugin is not a Map: $entry")

        // The property types are defined in _createPluginMapOfPlatform in
        // packages/flutter_tools/lib/src/flutter_plugins.dart.
        val name: String = requireJsonString(androidPlugin, "name")
        val path: String = requireJsonString(androidPlugin, "path")
        val dependenciesArray: JsonArray =
            androidPlugin["dependencies"] as? JsonArray
                ?: error("androidPlugin 'dependencies' is not a List: $androidPlugin")
        val dependencies: List<String> =
            dependenciesArray.map { dependency ->
                (dependency as? JsonPrimitive)?.takeIf { it.isString }?.content
                    ?: error("androidPlugin 'dependencies' entry is not a String: $dependency in $androidPlugin")
            }
        val devDependency: Boolean = requireJsonBoolean(androidPlugin, "dev_dependency")

        // Skip plugins that have no native build (such as a Dart-only implementation of a
        // federated plugin). Default to true when omitted or null.
        val nativeBuildElement: JsonElement? = androidPlugin[NATIVE_BUILD_KEY]
        val nativeBuild: Boolean =
            if (nativeBuildElement == null || nativeBuildElement is JsonNull) {
                true
            } else {
                requireJsonBoolean(androidPlugin, NATIVE_BUILD_KEY)
            }

        return AndroidPluginMetadata(
            name = name,
            path = path,
            dependencies = dependencies,
            devDependency = devDependency,
            nativeBuild = nativeBuild
        )
    }

    private fun requireJsonString(
        androidPlugin: JsonObject,
        key: String
    ): String =
        (androidPlugin[key] as? JsonPrimitive)?.takeIf { it.isString }?.content
            ?: error("androidPlugin '$key' is not a String: $androidPlugin")

    private fun requireJsonBoolean(
        androidPlugin: JsonObject,
        key: String
    ): Boolean =
        (androidPlugin[key] as? JsonPrimitive)
            ?.takeIf { !it.isString }
            ?.content
            ?.toBooleanStrictOrNull()
            ?: error("androidPlugin '$key' is not a Boolean: $androidPlugin")
}
