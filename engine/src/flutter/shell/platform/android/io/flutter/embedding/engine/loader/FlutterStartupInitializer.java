// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.loader;

import android.content.Context;
import androidx.annotation.NonNull;
import androidx.startup.Initializer;
import java.util.Collections;
import java.util.List;

/**
 * Jetpack App Startup {@link Initializer} that triggers {@link
 * FlutterStartupPrewarmer#onApplicationAttach(Context)} during {@code bindApplication} (before
 * {@code Application.onCreate()} and {@code Activity.onCreate()}) for Flutter apps that declare a
 * custom {@code android.app.Application} subclass instead of {@link
 * io.flutter.app.FlutterApplication}.
 *
 * <p>Registered automatically in the existing {@code androidx.startup.InitializationProvider} by
 * the Flutter Gradle plugin for app projects, incurring zero extra {@code ContentProvider}
 * registration overhead. Idempotent with {@link io.flutter.app.FlutterApplication}.
 */
public final class FlutterStartupInitializer implements Initializer<Boolean> {
  @NonNull
  @Override
  public Boolean create(@NonNull Context context) {
    FlutterStartupPrewarmer.onApplicationAttach(context);
    return Boolean.TRUE;
  }

  @NonNull
  @Override
  public List<Class<? extends Initializer<?>>> dependencies() {
    return Collections.emptyList();
  }
}
