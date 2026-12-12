// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.app.UiModeManager;
import android.content.ContentResolver;
import android.content.Context;
import android.os.Build;
import android.os.Process;
import android.os.SystemClock;
import android.provider.Settings;
import android.text.format.DateFormat;
import android.view.accessibility.AccessibilityManager;
import android.view.textservice.SpellCheckerInfo;
import android.view.textservice.TextServicesManager;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import io.flutter.FlutterInjector;
import io.flutter.util.TraceSection;
import java.util.List;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Coordinates one-shot background prefetch of synchronous Binder-backed system and accessibility
 * settings during {@link FlutterActivityAndFragmentDelegate#onAttach(Context)}.
 *
 * <p>Because {@code onAttach} executes 15–25 ms before {@link FlutterView#attachToFlutterEngine}
 * (while the main thread runs {@code FlutterLoader}, {@code Shell::Create}, and Dart isolate
 * startup), prefetching read-only system settings on the executor service eliminates synchronous
 * Binder IPCs from the cold-start main thread without requiring a custom {@code Application} class
 * or manifest changes, and imposes zero overhead on background-only process launches.
 */
public final class StartupSettingsPrefetcher {
  private static final String GBOARD_PACKAGE_NAME = "com.google.android.inputmethod.latin";

  /** Immutable snapshot of read-only system settings fetched during Activity/Fragment attach. */
  public static final class Snapshot {
    public final boolean accessibilityEnabled;
    public final boolean touchExplorationEnabled;
    public final boolean disableAnimations;
    public final boolean invertColors;
    public final boolean highContrast;
    public final boolean brieflyShowPassword;
    public final boolean use24HourFormat;
    public final boolean nativeSpellCheckServiceDefined;

    Snapshot(
        boolean accessibilityEnabled,
        boolean touchExplorationEnabled,
        boolean disableAnimations,
        boolean invertColors,
        boolean highContrast,
        boolean brieflyShowPassword,
        boolean use24HourFormat,
        boolean nativeSpellCheckServiceDefined) {
      this.accessibilityEnabled = accessibilityEnabled;
      this.touchExplorationEnabled = touchExplorationEnabled;
      this.disableAnimations = disableAnimations;
      this.invertColors = invertColors;
      this.highContrast = highContrast;
      this.brieflyShowPassword = brieflyShowPassword;
      this.use24HourFormat = use24HourFormat;
      this.nativeSpellCheckServiceDefined = nativeSpellCheckServiceDefined;
    }
  }

  private static final class PendingPrefetch {
    final Context appContext;
    final Future<Snapshot> future;
    final long startedAtMs;

    PendingPrefetch(@NonNull Context appContext, @NonNull Future<Snapshot> future, long startedAtMs) {
      this.appContext = appContext;
      this.future = future;
      this.startedAtMs = startedAtMs;
    }
  }

  private static final long MAX_SNAPSHOT_AGE_MS = 2000L;
  private static final long CONSUME_TIMEOUT_MS = 50L;

  private static final AtomicReference<PendingPrefetch> pendingPrefetch =
      new AtomicReference<>(null);

  private StartupSettingsPrefetcher() {}

  /**
   * Starts a one-shot background prefetch of read-only system settings for the attaching UI
   * component. Skipped when tests have installed a custom {@link FlutterInjector}.
   */
  static void start(@NonNull Context context) {
    if (FlutterInjector.isInstanceOverridden()) {
      return;
    }
    final Context appContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    final long nowMs = SystemClock.elapsedRealtime();
    final PendingPrefetch existing = pendingPrefetch.get();
    if (existing != null && (nowMs - existing.startedAtMs) <= MAX_SNAPSHOT_AGE_MS) {
      return;
    }
    try {
      final Future<Snapshot> future =
          FlutterInjector.instance().executorService().submit(() -> fetchSnapshot(appContext));
      final PendingPrefetch next = new PendingPrefetch(appContext, future, nowMs);
      if (!pendingPrefetch.compareAndSet(existing, next)) {
        future.cancel(false);
      }
    } catch (Throwable ignored) {
    }
  }

  /**
   * Consumes the pending one-shot settings snapshot if one was started recently for this
   * application context, or returns {@code null} in tests, when stale, or on subsequent attaches.
   */
  @Nullable
  static Snapshot consume(@Nullable Context context) {
    if (context == null || FlutterInjector.isInstanceOverridden()) {
      return null;
    }
    final PendingPrefetch pending = pendingPrefetch.getAndSet(null);
    if (pending == null) {
      return null;
    }
    if ((SystemClock.elapsedRealtime() - pending.startedAtMs) > MAX_SNAPSHOT_AGE_MS) {
      return null;
    }
    final Context appContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    if (pending.appContext != appContext) {
      return null;
    }
    try {
      return pending.future.get(CONSUME_TIMEOUT_MS, TimeUnit.MILLISECONDS);
    } catch (InterruptedException e) {
      Thread.currentThread().interrupt();
      return null;
    } catch (TimeoutException e) {
      pending.future.cancel(false);
      return null;
    } catch (Throwable ignored) {
      return null;
    }
  }

  @Nullable
  private static Snapshot fetchSnapshot(@NonNull Context appContext) {
    final int prevPriority = Process.getThreadPriority(Process.myTid());
    try (TraceSection e = TraceSection.scoped("StartupSettingsPrefetcher#fetchSnapshot")) {
      try {
        Process.setThreadPriority(Process.THREAD_PRIORITY_MORE_FAVORABLE);
      } catch (Throwable ignored) {
      }
      AccessibilityManager am =
          (AccessibilityManager) appContext.getSystemService(Context.ACCESSIBILITY_SERVICE);
      if (am == null) {
        return null;
      }
      boolean a11yEnabled = am.isEnabled();
      boolean touchExplorationEnabled = am.isTouchExplorationEnabled();

      ContentResolver cr = appContext.getContentResolver();
      if (cr == null) {
        return null;
      }
      boolean disableAnimations =
          Settings.Global.getFloat(cr, Settings.Global.TRANSITION_ANIMATION_SCALE, 1.0f) == 0.0f;
      boolean invertColors =
          Settings.Secure.getInt(cr, Settings.Secure.ACCESSIBILITY_DISPLAY_INVERSION_ENABLED, 0)
              == 1;
      boolean brieflyShowPassword =
          Settings.System.getInt(cr, Settings.System.TEXT_SHOW_PASSWORD, 1) == 1;

      boolean highContrast = false;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
        highContrast = Api34Impl.isHighContrast(appContext);
      }

      boolean use24HourFormat = DateFormat.is24HourFormat(appContext);

      boolean nativeSpellCheckServiceDefined = false;
      try {
        TextServicesManager tsm =
            (TextServicesManager)
                appContext.getSystemService(Context.TEXT_SERVICES_MANAGER_SERVICE);
        if (tsm != null) {
          if (Build.VERSION.SDK_INT >= API_LEVELS.API_31) {
            nativeSpellCheckServiceDefined = Api31Impl.isGboardSpellCheckerEnabled(tsm);
          } else {
            nativeSpellCheckServiceDefined = true;
          }
        }
      } catch (Throwable ignored) {
      }

      return new Snapshot(
          a11yEnabled,
          touchExplorationEnabled,
          disableAnimations,
          invertColors,
          highContrast,
          brieflyShowPassword,
          use24HourFormat,
          nativeSpellCheckServiceDefined);
    } catch (Throwable ignored) {
      return null;
    } finally {
      try {
        Process.setThreadPriority(prevPriority);
      } catch (Throwable ignored) {
      }
    }
  }

  @RequiresApi(API_LEVELS.API_31)
  private static class Api31Impl {
    static boolean isGboardSpellCheckerEnabled(@NonNull TextServicesManager tsm) {
      List<SpellCheckerInfo> enabledInfos = tsm.getEnabledSpellCheckerInfos();
      boolean gboardEnabled = false;
      if (enabledInfos != null) {
        for (SpellCheckerInfo info : enabledInfos) {
          if (GBOARD_PACKAGE_NAME.equals(info.getPackageName())) {
            gboardEnabled = true;
            break;
          }
        }
      }
      return tsm.isSpellCheckerEnabled() && gboardEnabled;
    }
  }

  @RequiresApi(API_LEVELS.API_34)
  private static class Api34Impl {
    static boolean isHighContrast(@NonNull Context context) {
      UiModeManager umm = (UiModeManager) context.getSystemService(Context.UI_MODE_SERVICE);
      return umm != null && umm.getContrast() > 0.0f;
    }
  }
}
