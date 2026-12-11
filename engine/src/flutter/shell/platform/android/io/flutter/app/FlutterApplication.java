// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.app;

import android.app.Application;
import android.content.Context;
import io.flutter.embedding.engine.loader.FlutterStartupPrewarmer;

/**
 * Default {@link Application} class for Flutter Android apps. Initiates background startup
 * pre-warming during {@link #attachBaseContext(Context)} so native library loading, engine
 * initialization, GPU context setup, and system-settings queries overlap with OS process and
 * activity bring-up.
 */
public class FlutterApplication extends Application {
  @Override
  protected void attachBaseContext(Context base) {
    super.attachBaseContext(base);
    FlutterStartupPrewarmer.onApplicationAttach(this);
  }
}
