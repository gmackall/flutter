// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.loader;

import static io.flutter.Build.API_LEVELS;

import android.app.Application;
import android.app.UiModeManager;
import android.content.ContentResolver;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Process;
import android.os.UserManager;
import android.provider.Settings;
import android.text.format.DateFormat;
import android.view.Display;
import android.view.accessibility.AccessibilityManager;
import android.view.autofill.AutofillManager;
import android.view.textservice.SpellCheckerInfo;
import android.view.textservice.TextServicesManager;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import io.flutter.FlutterInjector;
import io.flutter.embedding.android.WindowInfoRepositoryCallbackAdapterWrapper;
import io.flutter.util.TraceSection;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Coordinates one-shot, application-birth startup pre-warming on background threads.
 *
 * <p>Invoked from {@link io.flutter.app.FlutterApplication#attachBaseContext(Context)} during
 * {@code bindApplication} (5–11 ms before {@code FlutterActivity.onCreate}), overlapping native
 * library loading, engine/VM/GPU context initialization, and synchronous Android system-service
 * binder queries with OS process/activity bring-up.
 */
public final class FlutterStartupPrewarmer {
  private static final String GBOARD_PACKAGE_NAME = "com.google.android.inputmethod.latin";

  /** Immutable snapshot of system settings pre-fetched on a background thread during cold start. */
  public static final class SettingsSnapshot {
    public final boolean accessibilityEnabled;
    public final boolean touchExplorationEnabled;
    public final boolean disableAnimations;
    public final boolean invertColors;
    public final boolean highContrast;
    public final boolean brieflyShowPassword;
    public final boolean use24HourFormat;
    public final boolean nativeSpellCheckServiceDefined;

    SettingsSnapshot(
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

  private static final AtomicBoolean started = new AtomicBoolean(false);
  private static final AtomicBoolean settingsConsumed = new AtomicBoolean(false);
  private static final AtomicBoolean inputPrewarmed = new AtomicBoolean(false);
  private static final AtomicReference<AssetManager> cachedPackageAssets =
      new AtomicReference<>(null);
  @Nullable private static volatile Context prewarmedAppContext;
  @Nullable private static volatile ApplicationInfo cachedApplicationInfo;
  @Nullable private static volatile Future<SettingsSnapshot> settingsFuture;
  private static volatile float cachedRefreshRateFps = -1.0f;
  @Nullable private static volatile Boolean cachedHasHingeSensor;

  private FlutterStartupPrewarmer() {}

  /** Returns true if application-birth pre-warming has already begun. */
  public static boolean isStarted() {
    return started.get();
  }

  /** Returns the pre-fetched primary display refresh rate in FPS, or {@code -1f} if unavailable. */
  public static float getCachedRefreshRateFps(@Nullable Context context) {
    if (!matchesPrewarmedContext(context)) {
      return -1.0f;
    }
    return cachedRefreshRateFps;
  }

  /**
   * Begins one-shot background pre-warming at application process attach time. Safe to call
   * multiple times; skips if tests have installed a custom {@link FlutterInjector}.
   */
  public static void onApplicationAttach(@NonNull Context context) {
    if (FlutterInjector.isInstanceOverridden()) {
      return;
    }
    final Context appContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_28 && !Api28Impl.isMainProcess(appContext)) {
      return;
    }
    // Skip pre-warming during Direct Boot while credential-encrypted storage is locked.
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_24 && !Api24Impl.isUserUnlocked(appContext)) {
      return;
    }
    if (!started.compareAndSet(false, true)) {
      return;
    }
    prewarmedAppContext = appContext;

    final ExecutorService executor = FlutterInjector.instance().executorService();

    // 1. Pre-boot FlutterLoader + libflutter.so + FlutterMain::Init + DartVM + Impeller Context.
    FlutterInjector.instance().flutterLoader().preloadAsync(appContext);

    // 2. Pre-warm Jetpack WindowManager extensions off-thread only on foldable hardware with a
    //    hinge sensor. On non-foldable devices, loading androidx.window.extensions.jar during
    //    cold start holds ART's ClassLinker classes lock and stalls Activity.onCreate(); those
    //    devices probe off-thread right after the first frame is displayed.
    if (hasHardwareHingeSensor(appContext)) {
      WindowInfoRepositoryCallbackAdapterWrapper.preload(appContext);
    }

    // 3. Pre-fetch synchronous Binder-backed settings needed by FlutterView.attachToFlutterEngine
    //    and AccessibilityBridge.
    settingsFuture = executor.submit(() -> prefetchSettingsAndAssets(appContext));
  }

  /**
   * Returns true if this device declares a hardware hinge-angle sensor (foldable hardware).
   * Cached after the first query.
   */
  public static boolean hasHardwareHingeSensor(@NonNull Context context) {
    final Boolean cached = cachedHasHingeSensor;
    if (cached != null) {
      return cached;
    }
    boolean result = false;
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_30) {
      try {
        final PackageManager pm = context.getPackageManager();
        result = pm != null && pm.hasSystemFeature(PackageManager.FEATURE_SENSOR_HINGE_ANGLE);
      } catch (Throwable ignored) {
        result = false;
      }
    }
    cachedHasHingeSensor = result;
    return result;
  }

  /**
   * Pre-warms InputMethodManager and AutofillManager service proxies at background priority after
   * the first frame has rendered, avoiding InputMethodManager lock contention during cold start
   * and restoring the pooled executor thread's original priority on exit.
   */
  public static void prewarmInputServicesPostFirstFrame(@NonNull Context context) {
    if (FlutterInjector.isInstanceOverridden() || !inputPrewarmed.compareAndSet(false, true)) {
      return;
    }
    final Context appContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    FlutterInjector.instance()
        .executorService()
        .execute(
            () -> {
              final int prevPriority = Process.getThreadPriority(Process.myTid());
              try {
                Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
                appContext.getSystemService(Context.INPUT_METHOD_SERVICE);
                if (Build.VERSION.SDK_INT >= API_LEVELS.API_26) {
                  Api26Impl.prewarmAutofillManager(appContext);
                }
              } catch (Throwable ignored) {
              } finally {
                try {
                  Process.setThreadPriority(prevPriority);
                } catch (Throwable ignored) {
                }
              }
            });
  }

  static void setCachedApplicationInfo(
      @NonNull Context appContext, @NonNull ApplicationInfo appInfo) {
    if (matchesPrewarmedContext(appContext)) {
      cachedApplicationInfo = appInfo;
    }
  }

  /** Returns the pre-fetched {@link ApplicationInfo} if available for this application context. */
  @Nullable
  public static ApplicationInfo getCachedApplicationInfo(@Nullable Context context) {
    if (!matchesPrewarmedContext(context)) {
      return null;
    }
    return cachedApplicationInfo;
  }

  /**
   * Consumes the one-shot pre-fetched {@link AssetManager} from {@code createPackageContext} if
   * ready and no {@code DeferredComponentManager} is installed.
   */
  @Nullable
  public static AssetManager consumePackageAssets(@Nullable Context context) {
    if (!matchesPrewarmedContext(context)
        || FlutterInjector.instance().deferredComponentManager() != null) {
      return null;
    }
    return cachedPackageAssets.getAndSet(null);
  }

  /**
   * Consumes the one-shot pre-fetched system settings snapshot for the initial cold-start attach.
   * Returns {@code null} on subsequent attaches, unit tests, or if pre-warming did not run.
   */
  @Nullable
  public static SettingsSnapshot consumeSettingsSnapshot(@Nullable Context context) {
    final Future<SettingsSnapshot> future = settingsFuture;
    if (future == null
        || !matchesPrewarmedContext(context)
        || !settingsConsumed.compareAndSet(false, true)) {
      return null;
    }
    try {
      return future.get();
    } catch (Throwable throwable) {
      return null;
    }
  }

  private static boolean matchesPrewarmedContext(@Nullable Context context) {
    final Context prewarmed = prewarmedAppContext;
    if (prewarmed == null || context == null || FlutterInjector.isInstanceOverridden()) {
      return false;
    }
    return context == prewarmed || context.getApplicationContext() == prewarmed;
  }

  @Nullable
  private static SettingsSnapshot prefetchSettingsAndAssets(@NonNull Context appContext) {
    try (TraceSection e = TraceSection.scoped("FlutterStartupPrewarmer#prefetchSettings")) {
      // Query AccessibilityManager first while still in bindApplication, well before
      // FlutterView.<init> / AccessibilityBridge queries AccessibilityManager on the main thread.
      boolean a11yEnabled = false;
      boolean touchExplorationEnabled = false;
      try {
        AccessibilityManager am =
            (AccessibilityManager) appContext.getSystemService(Context.ACCESSIBILITY_SERVICE);
        if (am != null) {
          a11yEnabled = am.isEnabled();
          touchExplorationEnabled = am.isTouchExplorationEnabled();
        }
      } catch (Throwable ignored) {
      }

      // Pre-fetch primary display refresh rate in parallel with libflutter.so dlopen so
      // FlutterLoader.preloadAsync() and VsyncWaiter.getInstance() avoid a synchronous
      // DisplayManager Binder IPC on the main thread.
      if (cachedRefreshRateFps <= 0.0f) {
        try {
          DisplayManager dm =
              (DisplayManager) appContext.getSystemService(Context.DISPLAY_SERVICE);
          if (dm != null) {
            Display primaryDisplay = dm.getDisplay(Display.DEFAULT_DISPLAY);
            if (primaryDisplay != null) {
              cachedRefreshRateFps = primaryDisplay.getRefreshRate();
            }
          }
        } catch (Throwable ignored) {
        }
      }

      ContentResolver cr = appContext.getContentResolver();
      boolean disableAnimations = false;
      boolean invertColors = false;
      boolean brieflyShowPassword = true;
      if (cr != null) {
        try {
          disableAnimations =
              Settings.Global.getFloat(cr, Settings.Global.TRANSITION_ANIMATION_SCALE, 1.0f)
                  == 0.0f;
        } catch (Throwable ignored) {
        }
        try {
          invertColors =
              Settings.Secure.getInt(
                      cr, Settings.Secure.ACCESSIBILITY_DISPLAY_INVERSION_ENABLED, 0)
                  == 1;
        } catch (Throwable ignored) {
        }
        try {
          brieflyShowPassword =
              Settings.System.getInt(cr, Settings.System.TEXT_SHOW_PASSWORD, 1) == 1;
        } catch (Throwable ignored) {
        }
      }

      boolean highContrast = false;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
        try {
          highContrast = Api34Impl.isHighContrast(appContext);
        } catch (Throwable ignored) {
        }
      }

      boolean use24HourFormat = false;
      try {
        use24HourFormat = DateFormat.is24HourFormat(appContext);
      } catch (Throwable ignored) {
      }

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

      return new SettingsSnapshot(
          a11yEnabled,
          touchExplorationEnabled,
          disableAnimations,
          invertColors,
          highContrast,
          brieflyShowPassword,
          use24HourFormat,
          nativeSpellCheckServiceDefined);
    } catch (Throwable throwable) {
      return null;
    }
  }

  @RequiresApi(API_LEVELS.API_24)
  private static class Api24Impl {
    static boolean isUserUnlocked(@NonNull Context context) {
      if (context.isDeviceProtectedStorage()) {
        return false;
      }
      final UserManager userManager =
          (UserManager) context.getSystemService(Context.USER_SERVICE);
      return userManager == null || userManager.isUserUnlocked();
    }
  }

  @RequiresApi(API_LEVELS.API_26)
  private static class Api26Impl {
    static void prewarmAutofillManager(@NonNull Context context) {
      context.getSystemService(AutofillManager.class);
    }
  }

  @RequiresApi(API_LEVELS.API_28)
  private static class Api28Impl {
    static boolean isMainProcess(@NonNull Context context) {
      String processName = Application.getProcessName();
      return processName == null || processName.equals(context.getPackageName());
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
