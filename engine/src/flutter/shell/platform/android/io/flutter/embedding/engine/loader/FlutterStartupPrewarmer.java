// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.loader;

import static io.flutter.Build.API_LEVELS;

import android.app.ActivityManager;
import android.app.Application;
import android.app.ApplicationStartInfo;
import android.app.UiModeManager;
import android.content.ComponentName;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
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
import androidx.annotation.VisibleForTesting;
import io.flutter.FlutterInjector;
import io.flutter.embedding.android.FlutterActivity;
import io.flutter.embedding.android.FlutterEngineProvider;
import io.flutter.embedding.android.ViewportMetricsMemo;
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

  private static final int GATE_ALLOW = 1;
  private static final int GATE_DENY = -1;
  private static final int GATE_UNKNOWN = 0;

  private static final class SystemServiceSettings {
    final boolean accessibilityEnabled;
    final boolean touchExplorationEnabled;
    final boolean highContrast;
    final boolean nativeSpellCheckServiceDefined;

    SystemServiceSettings(
        boolean accessibilityEnabled,
        boolean touchExplorationEnabled,
        boolean highContrast,
        boolean nativeSpellCheckServiceDefined) {
      this.accessibilityEnabled = accessibilityEnabled;
      this.touchExplorationEnabled = touchExplorationEnabled;
      this.highContrast = highContrast;
      this.nativeSpellCheckServiceDefined = nativeSpellCheckServiceDefined;
    }
  }

  private static final class ContentSettings {
    final boolean disableAnimations;
    final boolean invertColors;
    final boolean brieflyShowPassword;
    final boolean use24HourFormat;

    ContentSettings(
        boolean disableAnimations,
        boolean invertColors,
        boolean brieflyShowPassword,
        boolean use24HourFormat) {
      this.disableAnimations = disableAnimations;
      this.invertColors = invertColors;
      this.brieflyShowPassword = brieflyShowPassword;
      this.use24HourFormat = use24HourFormat;
    }
  }

  private static final AtomicBoolean attachDispatched = new AtomicBoolean(false);
  private static final AtomicBoolean started = new AtomicBoolean(false);
  private static final AtomicBoolean contentSettingsStarted = new AtomicBoolean(false);
  private static final AtomicBoolean settingsConsumed = new AtomicBoolean(false);
  private static final AtomicBoolean inputPrewarmed = new AtomicBoolean(false);
  private static final AtomicReference<AssetManager> cachedPackageAssets =
      new AtomicReference<>(null);
  @Nullable private static volatile Context prewarmedAppContext;
  @Nullable private static volatile ApplicationInfo cachedApplicationInfo;
  @Nullable private static volatile Future<SystemServiceSettings> systemSettingsFuture;
  @Nullable private static volatile Future<ContentSettings> contentSettingsFuture;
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
   * Begins one-shot background pre-warming at application process attach time if this process was
   * started for a foreground Flutter activity launch. Safe to call multiple times; skips if tests
   * have installed a custom {@link FlutterInjector}.
   *
   * <p>All Binder-backed gate checks (Direct Boot lock state, foreground activity start reason,
   * add-to-app target activity inspection) run off the main thread on the Flutter executor so
   * {@code bindApplication} incurs zero synchronous IPC overhead. Background starts (broadcast
   * receivers, content providers, services, jobs, or native-only add-to-app activities) bail out
   * before loading {@code libflutter.so} or starting the Dart VM / Impeller context.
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
    if (!attachDispatched.compareAndSet(false, true)) {
      return;
    }

    final ExecutorService executor = FlutterInjector.instance().executorService();
    executor.execute(() -> runGatedPrewarm(appContext, executor));
  }

  @VisibleForTesting
  static void runGatedPrewarm(@NonNull Context appContext, @NonNull ExecutorService executor) {
    try (TraceSection e = TraceSection.scoped("FlutterStartupPrewarmer#runGatedPrewarm")) {
      // Skip pre-warming during Direct Boot while credential-encrypted storage is locked.
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_24 && !Api24Impl.isUserUnlocked(appContext)) {
        return;
      }
      // Only pre-warm for foreground Flutter activity launches; skip background starts
      // (BroadcastReceiver, ContentProvider, Service, Job) and native-only add-to-app activities.
      if (!isForegroundFlutterLaunch(appContext)) {
        return;
      }
      if (!started.compareAndSet(false, true)) {
        return;
      }
      prewarmedAppContext = appContext;

      // 1. Pre-fetch non-ContentProvider system-service settings needed by
      //    FlutterView.attachToFlutterEngine and AccessibilityBridge.
      //    SettingsProvider queries are intentionally deferred until Activity.onCreate
      //    (prefetchContentSettingsAsync) so bindApplication never contends with
      //    ActivityManagerService.mGlobalLock or Settings$ContentProviderHolder.
      systemSettingsFuture = executor.submit(() -> prefetchSystemServiceSettings(appContext));

      // 2. Pre-boot FlutterLoader + libflutter.so + FlutterMain::Init + DartVM + Impeller Context
      //    directly on this worker thread (no extra thread handoff), synchronized against
      //    FlutterLoader.startInitialization() to prevent duplicate init races.
      FlutterInjector.instance().flutterLoader().preloadSyncIfUnstarted(appContext);
    }
  }

  @VisibleForTesting
  static boolean isForegroundFlutterLaunch(@NonNull Context appContext) {
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_35) {
      final int startInfoDecision = Api35Impl.evaluateCurrentProcessStart(appContext);
      if (startInfoDecision != GATE_UNKNOWN) {
        return startInfoDecision == GATE_ALLOW;
      }
    }
    return isForegroundMemoryState();
  }

  @VisibleForTesting
  static boolean isForegroundMemoryState() {
    try {
      final ActivityManager.RunningAppProcessInfo procInfo =
          new ActivityManager.RunningAppProcessInfo();
      ActivityManager.getMyMemoryState(procInfo);
      return isForegroundProcessInfo(procInfo);
    } catch (Throwable ignored) {
      return false;
    }
  }

  @VisibleForTesting
  static boolean isForegroundProcessInfo(@NonNull ActivityManager.RunningAppProcessInfo procInfo) {
    // Require strict IMPORTANCE_FOREGROUND (100) AND REASON_UNKNOWN (0):
    // - Background ContentProvider queries on some devices report IMPORTANCE_VISIBLE (200),
    //   and foreground services report IMPORTANCE_FOREGROUND_SERVICE (125).
    // - PROCESS_STATE_BOUND_TOP (another foreground app binding our Service or querying our
    //   ContentProvider) maps to IMPORTANCE_FOREGROUND (100) with importanceReasonCode set to
    //   REASON_SERVICE_IN_USE (2) or REASON_PROVIDER_IN_USE (1); reject those too.
    return procInfo.importance == ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND
        && procInfo.importanceReasonCode
            == ActivityManager.RunningAppProcessInfo.REASON_UNKNOWN;
  }

  @VisibleForTesting
  static boolean isFlutterActivityComponent(
      @NonNull Context appContext, @NonNull ComponentName component) {
    final String className = component.getClassName();
    if (className == null || className.isEmpty()) {
      return true;
    }
    final ClassLoader loader = appContext.getClassLoader();
    if (loader == null) {
      return true;
    }
    final Boolean directMatch = isFlutterActivityClassName(className, loader);
    if (directMatch != null) {
      return directMatch;
    }
    // ClassNotFoundException may indicate an <activity-alias>; resolve its targetActivity.
    try {
      final PackageManager pm = appContext.getPackageManager();
      if (pm != null) {
        final ActivityInfo activityInfo = pm.getActivityInfo(component, 0);
        if (activityInfo != null && activityInfo.targetActivity != null) {
          String targetActivity = activityInfo.targetActivity;
          if (targetActivity.startsWith(".")) {
            targetActivity = component.getPackageName() + targetActivity;
          }
          final Boolean aliasMatch = isFlutterActivityClassName(targetActivity, loader);
          if (aliasMatch != null) {
            return aliasMatch;
          }
        }
      }
    } catch (Throwable ignored) {
    }
    // Confirmed Activity launch whose class could not be inspected (e.g., split APK / proxy);
    // fail open so valid Flutter launchers are not silently degraded.
    return true;
  }

  @Nullable
  private static Boolean isFlutterActivityClassName(
      @NonNull String className, @NonNull ClassLoader loader) {
    try {
      final Class<?> cls = Class.forName(className, false, loader);
      return FlutterActivity.class.isAssignableFrom(cls)
          || FlutterEngineProvider.class.isAssignableFrom(cls);
    } catch (ClassNotFoundException ignored) {
      return null;
    } catch (Throwable ignored) {
      return true;
    }
  }

  @VisibleForTesting
  static void resetForTesting() {
    attachDispatched.set(false);
    started.set(false);
    contentSettingsStarted.set(false);
    settingsConsumed.set(false);
    inputPrewarmed.set(false);
    cachedPackageAssets.set(null);
    prewarmedAppContext = null;
    cachedApplicationInfo = null;
    systemSettingsFuture = null;
    contentSettingsFuture = null;
    cachedRefreshRateFps = -1.0f;
    cachedHasHingeSensor = null;
  }

  /**
   * Begins asynchronous pre-fetching of ContentResolver-backed {@link Settings} values once
   * {@code Activity.onCreate} has started (after {@code Activity.attach}/{@code PhoneWindow} have
   * acquired {@code SettingsProvider} and {@code ActivityManagerService.mGlobalLock} has been
   * released). Safe to call multiple times; no-op if application-birth pre-warming did not run.
   */
  public static void prefetchContentSettingsAsync(@Nullable Context context) {
    if (!matchesPrewarmedContext(context) || !contentSettingsStarted.compareAndSet(false, true)) {
      return;
    }
    final Context appContext =
        context.getApplicationContext() != null ? context.getApplicationContext() : context;
    contentSettingsFuture =
        FlutterInjector.instance()
            .executorService()
            .submit(() -> prefetchContentSettings(appContext));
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
    final Future<SystemServiceSettings> sysFuture = systemSettingsFuture;
    if (sysFuture == null
        || !matchesPrewarmedContext(context)
        || !settingsConsumed.compareAndSet(false, true)) {
      return null;
    }
    try {
      final SystemServiceSettings sys = sysFuture.get();
      if (sys == null) {
        return null;
      }
      final Future<ContentSettings> contentFuture = contentSettingsFuture;
      final ContentSettings content;
      if (contentFuture != null) {
        content = contentFuture.get();
      } else {
        final Context appContext =
            context.getApplicationContext() != null ? context.getApplicationContext() : context;
        content = prefetchContentSettings(appContext);
      }
      if (content == null) {
        return null;
      }
      return new SettingsSnapshot(
          sys.accessibilityEnabled,
          sys.touchExplorationEnabled,
          content.disableAnimations,
          content.invertColors,
          sys.highContrast,
          content.brieflyShowPassword,
          content.use24HourFormat,
          sys.nativeSpellCheckServiceDefined);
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
  private static SystemServiceSettings prefetchSystemServiceSettings(@NonNull Context appContext) {
    try (TraceSection e = TraceSection.scoped("FlutterStartupPrewarmer#prefetchSystemSettings")) {
      // Pre-fetch primary display refresh rate FIRST during bindApplication so
      // DisplayManagerGlobal's local display cache is warm before FlutterLoader.preloadAsync(),
      // VsyncWaiter.getInstance(), or HWUI RenderThread contend on DisplayManagerGlobal.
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

      // Query AccessibilityManager while still in bindApplication, well before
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

      boolean highContrast = false;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
        try {
          highContrast = Api34Impl.isHighContrast(appContext);
        } catch (Throwable ignored) {
        }
      }

      // Preload the remembered ViewportMetricsMemo on this existing worker thread (no extra
      // pthread_create) so FlutterActivityAndFragmentDelegate.onAttach() / predictViewportMetrics()
      // hits RAM immediately without cold-disk D-state or monitor contention on the main thread.
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
        try {
          ViewportMetricsMemo.preloadSync(appContext);
        } catch (Throwable ignored) {
        }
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

      // Pre-warm Jetpack WindowManager extensions off-thread only on foldable hardware with a
      // hinge sensor, and populate cachedHasHingeSensor before FlutterView.onAttachedToWindow().
      if (hasHardwareHingeSensor(appContext)) {
        WindowInfoRepositoryCallbackAdapterWrapper.preload(appContext);
      }

      return new SystemServiceSettings(
          a11yEnabled, touchExplorationEnabled, highContrast, nativeSpellCheckServiceDefined);
    } catch (Throwable throwable) {
      return null;
    }
  }

  @Nullable
  private static ContentSettings prefetchContentSettings(@NonNull Context appContext) {
    try (TraceSection e = TraceSection.scoped("FlutterStartupPrewarmer#prefetchContentSettings")) {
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

      boolean use24HourFormat = false;
      try {
        use24HourFormat = DateFormat.is24HourFormat(appContext);
      } catch (Throwable ignored) {
      }

      return new ContentSettings(
          disableAnimations, invertColors, brieflyShowPassword, use24HourFormat);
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

  @RequiresApi(API_LEVELS.API_35)
  @VisibleForTesting
  static class Api35Impl {
    static int evaluateCurrentProcessStart(@NonNull Context appContext) {
      try {
        final ActivityManager am =
            (ActivityManager) appContext.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) {
          return GATE_UNKNOWN;
        }
        final List<ApplicationStartInfo> reasons = am.getHistoricalProcessStartReasons(1);
        if (reasons == null || reasons.isEmpty()) {
          return GATE_UNKNOWN;
        }
        final String processName = Application.getProcessName();
        return evaluateStartInfo(
            reasons.get(0),
            Process.myPid(),
            processName != null ? processName : appContext.getPackageName(),
            appContext);
      } catch (Throwable ignored) {
        return GATE_UNKNOWN;
      }
    }

    @VisibleForTesting
    static boolean isForCurrentProcess(
        @NonNull ApplicationStartInfo startInfo, int myPid, @Nullable String currentProcessName) {
      final int infoPid = startInfo.getPid();
      if (myPid > 0 && infoPid == myPid) {
        return true;
      }
      if (infoPid > 0) {
        return false;
      }
      // On Android 15/16, AppStartInfoTracker creates the in-progress ApplicationStartInfo record
      // with pid == 0 before Zygote forks and updates pid asynchronously on its handler. Match by
      // exact process name while rejecting failed launches (STARTUP_STATE_ERROR stays pid == 0).
      if (startInfo.getStartupState() == ApplicationStartInfo.STARTUP_STATE_ERROR) {
        return false;
      }
      return currentProcessName != null
          && !currentProcessName.isEmpty()
          && currentProcessName.equals(startInfo.getProcessName());
    }

    @VisibleForTesting
    static int evaluateStartInfo(
        @Nullable ApplicationStartInfo startInfo,
        int myPid,
        @Nullable String currentProcessName,
        @NonNull Context appContext) {
      if (startInfo == null || !isForCurrentProcess(startInfo, myPid, currentProcessName)) {
        return GATE_UNKNOWN;
      }
      boolean confirmedActivity = false;
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_36) {
        final int startComponent = Api36Impl.getStartComponent(startInfo);
        if (startComponent == ApplicationStartInfo.START_COMPONENT_BROADCAST
            || startComponent == ApplicationStartInfo.START_COMPONENT_CONTENT_PROVIDER
            || startComponent == ApplicationStartInfo.START_COMPONENT_SERVICE) {
          return GATE_DENY;
        }
        confirmedActivity = (startComponent == ApplicationStartInfo.START_COMPONENT_ACTIVITY);
      }
      if (!confirmedActivity) {
        final int reason = startInfo.getReason();
        if (reason != ApplicationStartInfo.START_REASON_LAUNCHER
            && reason != ApplicationStartInfo.START_REASON_LAUNCHER_RECENTS
            && reason != ApplicationStartInfo.START_REASON_START_ACTIVITY) {
          return GATE_DENY;
        }
      }
      final Intent intent = startInfo.getIntent();
      final ComponentName component = intent != null ? intent.getComponent() : null;
      if (component == null) {
        return GATE_ALLOW;
      }
      return isFlutterActivityComponent(appContext, component) ? GATE_ALLOW : GATE_DENY;
    }
  }

  @RequiresApi(API_LEVELS.API_36)
  private static class Api36Impl {
    static int getStartComponent(@NonNull ApplicationStartInfo startInfo) {
      return startInfo.getStartComponent();
    }
  }
}
