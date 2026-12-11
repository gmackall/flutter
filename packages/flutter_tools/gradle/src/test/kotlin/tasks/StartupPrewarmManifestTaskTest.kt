// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package com.flutter.gradle.tasks

import groovy.util.Node
import groovy.xml.XmlParser
import java.io.File
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull
import kotlin.test.assertTrue

/**
 * Tests for [StartupPrewarmManifestTaskHelper].
 */
class StartupPrewarmManifestTaskTest {
    private val defaultPackage = "dev.flutter.example"

    private fun createTempManifest(content: String): File {
        val file = File.createTempFile("StartupPrewarmManifest", ".xml")
        file.deleteOnExit()
        file.writeText(content.trimIndent())
        return file
    }

    private fun createTempOut(): File {
        val file = File.createTempFile("StartupPrewarmManifestOut", ".xml")
        file.deleteOnExit()
        return file
    }

    private fun parseApp(file: File): Node {
        val manifest = XmlParser(false, false).parse(file)
        return manifest.children().filterIsInstance<Node>().first { it.name() == "application" }
    }

    @Test
    fun prependsInitializerIntoExistingInitializationProviderForCustomApp() {
        val input =
            createTempManifest(
                """
                <?xml version="1.0" encoding="utf-8"?>
                <manifest xmlns:android="http://schemas.android.com/apk/res/android"
                    package="$defaultPackage">
                    <application android:name="com.example.CustomApp" android:label="Custom">
                        <provider
                            android:name="androidx.startup.InitializationProvider"
                            android:authorities="$defaultPackage.androidx-startup"
                            android:exported="false">
                            <meta-data
                                android:name="androidx.lifecycle.ProcessLifecycleInitializer"
                                android:value="androidx.startup" />
                        </provider>
                    </application>
                </manifest>
                """
            )
        val output = createTempOut()

        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(input, output)

        val app = parseApp(output)
        val provider =
            app.children().filterIsInstance<Node>().first {
                it.name() == "provider" &&
                    it.attribute("android:name") == StartupPrewarmManifestTaskHelper.ANDROIDX_STARTUP_PROVIDER
            }
        val metas = provider.children().filterIsInstance<Node>().filter { it.name() == "meta-data" }
        assertEquals(2, metas.size)
        assertEquals(
            StartupPrewarmManifestTaskHelper.FLUTTER_STARTUP_INITIALIZER,
            metas[0].attribute("android:name")
        )
        assertEquals(
            StartupPrewarmManifestTaskHelper.ANDROIDX_STARTUP_VALUE,
            metas[0].attribute("android:value")
        )
    }

    @Test
    fun skipsWhenUsingFlutterApplication() {
        val input =
            createTempManifest(
                """
                <?xml version="1.0" encoding="utf-8"?>
                <manifest xmlns:android="http://schemas.android.com/apk/res/android"
                    package="$defaultPackage">
                    <application android:name="io.flutter.app.FlutterApplication">
                        <provider
                            android:name="androidx.startup.InitializationProvider"
                            android:authorities="$defaultPackage.androidx-startup"
                            android:exported="false">
                            <meta-data
                                android:name="androidx.lifecycle.ProcessLifecycleInitializer"
                                android:value="androidx.startup" />
                        </provider>
                    </application>
                </manifest>
                """
            )
        val output = createTempOut()

        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(input, output)

        val app = parseApp(output)
        val provider =
            app.children().filterIsInstance<Node>().first {
                it.name() == "provider" &&
                    it.attribute("android:name") == StartupPrewarmManifestTaskHelper.ANDROIDX_STARTUP_PROVIDER
            }
        val metas = provider.children().filterIsInstance<Node>().filter { it.name() == "meta-data" }
        assertEquals(1, metas.size)
        assertEquals("androidx.lifecycle.ProcessLifecycleInitializer", metas[0].attribute("android:name"))
    }

    @Test
    fun skipsWhenOptedOutViaMetadata() {
        val input =
            createTempManifest(
                """
                <?xml version="1.0" encoding="utf-8"?>
                <manifest xmlns:android="http://schemas.android.com/apk/res/android"
                    package="$defaultPackage">
                    <application android:name="com.example.CustomApp">
                        <meta-data
                            android:name="io.flutter.embedding.android.DisableStartupPrewarm"
                            android:value="true" />
                        <provider
                            android:name="androidx.startup.InitializationProvider"
                            android:authorities="$defaultPackage.androidx-startup"
                            android:exported="false" />
                    </application>
                </manifest>
                """
            )
        val output = createTempOut()

        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(input, output)

        val app = parseApp(output)
        val provider =
            app.children().filterIsInstance<Node>().first {
                it.name() == "provider" &&
                    it.attribute("android:name") == StartupPrewarmManifestTaskHelper.ANDROIDX_STARTUP_PROVIDER
            }
        assertTrue(provider.children().isEmpty())
    }

    @Test
    fun injectsFallbackProviderWhenInitializationProviderAbsent() {
        val input =
            createTempManifest(
                """
                <?xml version="1.0" encoding="utf-8"?>
                <manifest xmlns:android="http://schemas.android.com/apk/res/android"
                    package="$defaultPackage">
                    <application android:name="com.example.CustomApp" />
                </manifest>
                """
            )
        val output = createTempOut()

        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(input, output)

        val app = parseApp(output)
        val fallback =
            app.children().filterIsInstance<Node>().find {
                it.name() == "provider" &&
                    it.attribute("android:name") == StartupPrewarmManifestTaskHelper.FLUTTER_STARTUP_FALLBACK_PROVIDER
            }
        assertEquals("$defaultPackage.flutter-startup-init", fallback?.attribute("android:authorities"))
        assertEquals("false", fallback?.attribute("android:exported"))
    }

    @Test
    fun idempotentWhenInitializerAlreadyRegistered() {
        val input =
            createTempManifest(
                """
                <?xml version="1.0" encoding="utf-8"?>
                <manifest xmlns:android="http://schemas.android.com/apk/res/android"
                    package="$defaultPackage">
                    <application android:name="com.example.CustomApp">
                        <provider
                            android:name="androidx.startup.InitializationProvider"
                            android:authorities="$defaultPackage.androidx-startup"
                            android:exported="false">
                            <meta-data
                                android:name="io.flutter.embedding.engine.loader.FlutterStartupInitializer"
                                android:value="androidx.startup" />
                        </provider>
                    </application>
                </manifest>
                """
            )
        val output = createTempOut()

        StartupPrewarmManifestTaskHelper.processStartupPrewarmManifest(input, output)

        val app = parseApp(output)
        val provider = app.children().filterIsInstance<Node>().first { it.name() == "provider" }
        val metas = provider.children().filterIsInstance<Node>().filter { it.name() == "meta-data" }
        assertEquals(1, metas.size)
        assertNull(
            app.children().filterIsInstance<Node>().find {
                it.name() == "provider" &&
                    it.attribute("android:name") == StartupPrewarmManifestTaskHelper.FLUTTER_STARTUP_FALLBACK_PROVIDER
            }
        )
    }
}
