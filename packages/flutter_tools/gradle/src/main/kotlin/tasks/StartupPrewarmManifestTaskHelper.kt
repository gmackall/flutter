// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import groovy.util.Node
import groovy.util.NodeList
import groovy.xml.XmlNodePrinter
import groovy.xml.XmlParser
import java.io.File
import java.io.PrintWriter

/**
 * Stateless object containing the manifest transformation logic for [StartupPrewarmManifestTask].
 */
object StartupPrewarmManifestTaskHelper {
    private const val MANIFEST_NAME_KEY = "android:name"
    private const val MANIFEST_VALUE_KEY = "android:value"
    private const val MANIFEST_AUTHORITIES_KEY = "android:authorities"
    private const val MANIFEST_EXPORTED_KEY = "android:exported"
    private const val MANIFEST_ENABLED_KEY = "android:enabled"
    private const val MANIFEST_INIT_ORDER_KEY = "android:initOrder"
    private const val TOOLS_NODE_KEY = "tools:node"

    internal const val FLUTTER_APPLICATION_CLASS = "io.flutter.app.FlutterApplication"
    internal const val DISABLE_PREWARM_METADATA_NAME =
        "io.flutter.embedding.android.DisableStartupPrewarm"
    internal const val ANDROIDX_STARTUP_PROVIDER = "androidx.startup.InitializationProvider"
    internal const val ANDROIDX_STARTUP_VALUE = "androidx.startup"
    internal const val FLUTTER_STARTUP_INITIALIZER =
        "io.flutter.embedding.engine.loader.FlutterStartupInitializer"
    internal const val FLUTTER_STARTUP_FALLBACK_PROVIDER =
        "io.flutter.embedding.engine.loader.FlutterStartupInitProvider"

    /**
     * Transforms [manifestFile] and writes the result to [updatedManifest].
     *
     * Rules:
     * 1. If `<application>` uses `io.flutter.app.FlutterApplication`, leave the manifest untouched
     *    because `FlutterApplication.attachBaseContext()` already invokes `FlutterStartupPrewarmer`.
     * 2. If the app explicitly opts out via
     *    `<meta-data android:name="io.flutter.embedding.android.DisableStartupPrewarm" android:value="true" />`,
     *    leave the manifest untouched.
     * 3. If the existing `androidx.startup.InitializationProvider` is present and enabled, prepend
     *    a `<meta-data>` entry for `FlutterStartupInitializer` as its first child so pre-warming
     *    runs inside the already-installed App Startup provider with zero extra ContentProvider
     *    overhead.
     * 4. Otherwise (the app removed or disabled `InitializationProvider`), register the lightweight
     *    fallback `FlutterStartupInitProvider` with `android:exported="false"` and high `initOrder`.
     */
    fun processStartupPrewarmManifest(
        manifestFile: File,
        updatedManifest: File
    ) {
        val manifest: Node = XmlParser(false, false).parse(manifestFile)
        val applicationNode: Node? =
            manifest.children().filterIsInstance<Node>().find { node ->
                node.name() == "application"
            }
        if (applicationNode == null) {
            manifestFile.copyTo(updatedManifest, overwrite = true)
            return
        }

        val appName = applicationNode.attribute(MANIFEST_NAME_KEY)?.toString()
        if (appName == FLUTTER_APPLICATION_CLASS) {
            manifestFile.copyTo(updatedManifest, overwrite = true)
            return
        }

        val optOutNode =
            applicationNode.children().filterIsInstance<Node>().find { node ->
                node.name() == "meta-data" &&
                    node.attribute(MANIFEST_NAME_KEY)?.toString() == DISABLE_PREWARM_METADATA_NAME &&
                    node.attribute(MANIFEST_VALUE_KEY)?.toString().equals("true", ignoreCase = true)
            }
        if (optOutNode != null) {
            manifestFile.copyTo(updatedManifest, overwrite = true)
            return
        }

        val providers =
            applicationNode.children().filterIsInstance<Node>().filter { node ->
                node.name() == "provider"
            }

        // Skip if fallback provider is already declared.
        if (providers.any { it.attribute(MANIFEST_NAME_KEY)?.toString() == FLUTTER_STARTUP_FALLBACK_PROVIDER }) {
            manifestFile.copyTo(updatedManifest, overwrite = true)
            return
        }

        val startupProvider: Node? =
            providers.find { provider ->
                provider.attribute(MANIFEST_NAME_KEY)?.toString() == ANDROIDX_STARTUP_PROVIDER &&
                    provider.attribute(TOOLS_NODE_KEY)?.toString() != "remove" &&
                    !provider.attribute(MANIFEST_ENABLED_KEY)?.toString().equals("false", ignoreCase = true)
            }

        if (startupProvider != null) {
            val alreadyRegistered =
                startupProvider.children().filterIsInstance<Node>().any { child ->
                    child.name() == "meta-data" &&
                        child.attribute(MANIFEST_NAME_KEY)?.toString() == FLUTTER_STARTUP_INITIALIZER
                }
            if (alreadyRegistered) {
                manifestFile.copyTo(updatedManifest, overwrite = true)
                return
            }
            val metaNode =
                Node(
                    null,
                    "meta-data",
                    mutableMapOf(
                        MANIFEST_NAME_KEY to FLUTTER_STARTUP_INITIALIZER,
                        MANIFEST_VALUE_KEY to ANDROIDX_STARTUP_VALUE
                    )
                )
            @Suppress("UNCHECKED_CAST")
            val children = startupProvider.children() as NodeList
            children.add(0, metaNode)
        } else {
            val packageName = manifest.attribute("package")?.toString()
            if (packageName.isNullOrBlank()) {
                manifestFile.copyTo(updatedManifest, overwrite = true)
                return
            }
            applicationNode.appendNode(
                "provider",
                mapOf(
                    MANIFEST_NAME_KEY to FLUTTER_STARTUP_FALLBACK_PROVIDER,
                    MANIFEST_AUTHORITIES_KEY to "$packageName.flutter-startup-init",
                    MANIFEST_EXPORTED_KEY to "false",
                    MANIFEST_INIT_ORDER_KEY to "100"
                )
            )
        }

        updatedManifest.printWriter().use { writer: PrintWriter ->
            writer.println("""<?xml version="1.0" encoding="utf-8"?>""")
            XmlNodePrinter(writer).print(manifest)
        }
    }
}
