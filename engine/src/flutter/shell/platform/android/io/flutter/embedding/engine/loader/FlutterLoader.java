// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.engine.loader;

import static io.flutter.Build.API_LEVELS;

import android.app.ActivityManager;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.hardware.HardwareBuffer;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.system.Os;
import android.system.OsConstants;
import android.util.DisplayMetrics;
import android.view.Display;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;
import io.flutter.BuildConfig;
import io.flutter.FlutterInjector;
import io.flutter.Log;
import io.flutter.embedding.android.WindowInfoRepositoryCallbackAdapterWrapper;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.flags.FlutterEngineFlags;
import io.flutter.util.HandlerCompat;
import io.flutter.util.PathUtils;
import io.flutter.util.TraceSection;
import io.flutter.view.VsyncWaiter;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Future;
import java.util.concurrent.FutureTask;
import java.util.concurrent.atomic.AtomicBoolean;
import org.json.JSONArray;
import org.json.JSONException;

/** Finds Flutter resources in an application APK and also loads Flutter's native library. */
public class FlutterLoader {
  private static final String TAG = "FlutterLoader";

  // Flags to only be set internally by default. Match values in flutter::switches.
  private static final String SNAPSHOT_ASSET_PATH_KEY = "snapshot-asset-path";
  private static final String AOT_VMSERVICE_SHARED_LIBRARY_NAME =
      "aot-vmservice-shared-library-name";

  // Resource names used for components of the precompiled snapshot.
  private static final String DEFAULT_LIBRARY = "libflutter.so";
  private static final String DEFAULT_KERNEL_BLOB = "kernel_blob.bin";
  private static final String VMSERVICE_SNAPSHOT_LIBRARY = "libvmservice_snapshot.so";
  private static final String VMSERVICE_SNAPSHOT_KERNEL = "vmservice_snapshot.dill";

  // The manifest metadata key for engine flags specified via the command line
  // that are injected into the application merged manifest to be loaded here in the
  // Flutter Android embedding.
  //
  // The key is set in the custom Gradle task found in
  // packages/flutter_tools/gradle/src/main/kotlin/tasks/GenerateEngineFlagsManifestTask.kt.
  // The command line flags set there are later loaded by ensureInitializationComplete.
  private static final String ANDROID_ENGINE_SHELL_ARGS_KEY =
      "io.flutter.app.androidEngineShellArgs";

  /**
   * Reads the {@code io.flutter.app.androidEngineShellArgs} metadata from the application manifest
   * and parses it into a List of Strings.
   *
   * @param applicationMetaData The application's metadata bundle.
   * @return A List of shell arguments if present and valid, otherwise null.
   */
  @Nullable
  public static List<String> getManifestEngineShellArgs(@Nullable Bundle applicationMetaData) {
    if (applicationMetaData == null) {
      return null;
    }
    String androidEngineShellArgsValue =
        applicationMetaData.getString(ANDROID_ENGINE_SHELL_ARGS_KEY);
    if (androidEngineShellArgsValue != null && !androidEngineShellArgsValue.isEmpty()) {
      try {
        JSONArray shellArgsJson = new JSONArray(androidEngineShellArgsValue);
        List<String> parsedArgs = new ArrayList<>();
        for (int i = 0; i < shellArgsJson.length(); i++) {
          parsedArgs.add(shellArgsJson.getString(i));
        }
        return parsedArgs;
      } catch (JSONException e) {
        Log.e(
            TAG,
            "Exception parsing shell arguments "
                + androidEngineShellArgsValue
                + " from manifest: "
                + e);
      }
    }
    return null;
  }

  private static FlutterLoader instance;

  private boolean enableSoftwareRendering = false;

  /**
   * Creates a {@code FlutterLoader} that uses a default constructed {@link FlutterJNI} and {@link
   * ExecutorService}.
   */
  public FlutterLoader() {
    this(FlutterInjector.instance().getFlutterJNIFactory().provideFlutterJNI());
  }

  /**
   * Creates a {@code FlutterLoader} that uses a default constructed {@link ExecutorService}.
   *
   * @param flutterJNI The {@link FlutterJNI} instance to use for loading the libflutter.so C++
   *     library, setting up the font manager, and calling into C++ initialization.
   */
  public FlutterLoader(@NonNull FlutterJNI flutterJNI) {
    this(flutterJNI, FlutterInjector.instance().executorService());
  }

  /**
   * Creates a {@code FlutterLoader} with the specified {@link FlutterJNI}.
   *
   * @param flutterJNI The {@link FlutterJNI} instance to use for loading the libflutter.so C++
   *     library, setting up the font manager, and calling into C++ initialization.
   * @param executorService The {@link ExecutorService} to use when creating new threads.
   */
  public FlutterLoader(@NonNull FlutterJNI flutterJNI, @NonNull ExecutorService executorService) {
    this.flutterJNI = flutterJNI;
    this.executorService = executorService;
  }

  @VisibleForTesting boolean initialized = false;
  private static final AtomicBoolean hardwareBufferPrewarmStarted = new AtomicBoolean(false);
  @Nullable private static volatile Boolean cachedMoreThanTwoFastCores;
  private final Object initLock = new Object();
  private static final AtomicBoolean preDlopenPrefetchStarted = new AtomicBoolean(false);
  private static final long COLD_PAGE_CACHE_MIN_MAJOR_FAULTS = 4L;
  private static final int PRE_DLOPEN_PREFETCH_MAX_BYTES = 4 * 1024 * 1024;
  private static final int PRE_DLOPEN_PREFETCH_CHUNK_BYTES = 256 * 1024;
  @Nullable private volatile Settings settings;
  private long initStartTimestampMillis;
  private FlutterApplicationInfo flutterApplicationInfo;
  private FlutterJNI flutterJNI;
  private ExecutorService executorService;

  private static class InitResult {
    final String appStoragePath;
    final String engineCachesPath;
    final String dataDirPath;
    @Nullable final FlutterApplicationInfo flutterApplicationInfo;
    final long totalMemBytes;
    final boolean preInitializedInRelease;
    final boolean preInitializedSoftwareRendering;

    private InitResult(String appStoragePath, String engineCachesPath, String dataDirPath) {
      this(appStoragePath, engineCachesPath, dataDirPath, null, -1L, false, false);
    }

    private InitResult(
        String appStoragePath,
        String engineCachesPath,
        String dataDirPath,
        @Nullable FlutterApplicationInfo flutterApplicationInfo,
        long totalMemBytes,
        boolean preInitializedInRelease,
        boolean preInitializedSoftwareRendering) {
      this.appStoragePath = appStoragePath;
      this.engineCachesPath = engineCachesPath;
      this.dataDirPath = dataDirPath;
      this.flutterApplicationInfo = flutterApplicationInfo;
      this.totalMemBytes = totalMemBytes;
      this.preInitializedInRelease = preInitializedInRelease;
      this.preInitializedSoftwareRendering = preInitializedSoftwareRendering;
    }
  }

  @Nullable Future<InitResult> initResultFuture;
  private final AtomicBoolean preloadStarted = new AtomicBoolean(false);
  @Nullable private volatile Future<InitResult> preloadFuture;
  @Nullable private volatile FlutterApplicationInfo preloadedApplicationInfo;
  private volatile float preloadedRefreshRateFps = -1.0f;

  /**
   * Starts asynchronous native library loading, manifest/memory/path lookup, and (in release
   * builds) default-argument {@code FlutterMain::Init} + DartVM + Impeller context pre-warming
   * from {@link FlutterStartupPrewarmer} during application process birth.
   */
  void preloadAsync(@NonNull Context appContext) {
    final long preloadStartMillis = SystemClock.uptimeMillis();
    final FutureTask<InitResult> task = createPreloadTaskIfUnstarted(appContext, preloadStartMillis);
    if (task != null) {
      executorService.execute(task);
    }
  }

  /**
   * Runs the same one-shot pre-warming sequence as {@link #preloadAsync(Context)} synchronously on
   * the caller's background worker thread, publishing {@link #preloadFuture} under {@link
   * #initLock} before running so {@link #startInitialization(Context, Settings)} can adopt it
   * without racing into duplicate initialization.
   */
  void preloadSyncIfUnstarted(@NonNull Context appContext) {
    final long preloadStartMillis = SystemClock.uptimeMillis();
    final FutureTask<InitResult> task = createPreloadTaskIfUnstarted(appContext, preloadStartMillis);
    if (task != null) {
      task.run();
    }
  }

  @Nullable
  private FutureTask<InitResult> createPreloadTaskIfUnstarted(
      @NonNull Context appContext, long preloadStartMillis) {
    synchronized (initLock) {
      if (this.settings != null || !preloadStarted.compareAndSet(false, true)) {
        return null;
      }
      final FutureTask<InitResult> task =
          new FutureTask<>(() -> runPreloadTask(appContext, preloadStartMillis));
      preloadFuture = task;
      return task;
    }
  }

  private InitResult runPreloadTask(@NonNull Context appContext, long preloadStartMillis) {
    try (TraceSection e = TraceSection.scoped("FlutterLoader preloadAsync")) {
                // Load libflutter.so FIRST on a high-priority thread so its INIT_ARRAY
                // constructors finish before ActivityThread.activityStart() calls dlopen(),
                // preventing bionic g_dl_mutex stalls on the main thread.
                try {
                  Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
                } catch (Throwable ignored) {
                }
                boolean fastLoaded = false;
                try {
                  maybePrefetchLibFlutterBeforeDlopen(appContext);
                  flutterJNI.loadLibrary(appContext);
                  fastLoaded = true;
                } catch (UnsatisfiedLinkError ignored) {
                  // Fall back below after loading ApplicationInfo so full diagnostics run.
                } finally {
                  try {
                    Process.setThreadPriority(Process.THREAD_PRIORITY_MORE_FAVORABLE);
                  } catch (Throwable ignored) {
                  }
                }

                ApplicationInfo appInfo =
                    FlutterStartupPrewarmer.getCachedApplicationInfo(appContext);
                if (appInfo == null) {
                  appInfo = ApplicationInfoLoader.getApplicationInfo(appContext);
                  FlutterStartupPrewarmer.setCachedApplicationInfo(appContext, appInfo);
                }
                FlutterApplicationInfo appFlutterInfo = ApplicationInfoLoader.load(appInfo);
                preloadedApplicationInfo = appFlutterInfo;

                if (!fastLoaded) {
                  loadNativeLibrary(appContext, appFlutterInfo);
                }

                final String appStoragePath = PathUtils.getFilesDir(appContext);
                final String engineCachesPath = PathUtils.getCacheDirectory(appContext);
                final String dataDirPath = PathUtils.getDataDirectory(appContext);

                long totalMemBytes = -1L;
                try {
                  long physPages = Os.sysconf(OsConstants._SC_PHYS_PAGES);
                  long pageSize = Os.sysconf(OsConstants._SC_PAGE_SIZE);
                  if (physPages > 0 && pageSize > 0) {
                    totalMemBytes = physPages * pageSize;
                  }
                } catch (Throwable ignored) {
                  // Fall back to ActivityManager below.
                }
                if (totalMemBytes <= 0) {
                  try {
                    ActivityManager activityManager =
                        (ActivityManager) appContext.getSystemService(Context.ACTIVITY_SERVICE);
                    if (activityManager != null) {
                      ActivityManager.MemoryInfo memInfo = new ActivityManager.MemoryInfo();
                      activityManager.getMemoryInfo(memInfo);
                      totalMemBytes = memInfo.totalMem;
                    }
                  } catch (Throwable ignored) {
                  }
                }

                boolean preInitialized = false;
                boolean softwareRendering = false;
                if (BuildConfig.RELEASE) {
                  try {
                    List<String> shellArgs = new ArrayList<>();
                    softwareRendering =
                        collectShellArgs(
                            appContext,
                            appInfo.metaData,
                            appFlutterInfo,
                            engineCachesPath,
                            dataDirPath,
                            null,
                            null,
                            true,
                            totalMemBytes,
                            shellArgs);
                    long initTimeMillis = SystemClock.uptimeMillis() - preloadStartMillis;
                    flutterJNI.init(
                        appContext,
                        shellArgs.toArray(new String[0]),
                        null,
                        appStoragePath,
                        engineCachesPath,
                        initTimeMillis,
                        Build.VERSION.SDK_INT);
                    // Launch prewarmEngine on a dedicated high-priority startup thread so both
                    // PrewarmThreadHost and the spawned impeller-prewarm thread inherit urgent
                    // display priority at birth (avoiding nice-0 birth preemption and ensuring
                    // PrewarmThreadHost starts before AndroidShellHolder runs on main).
                    Thread prewarmThread =
                        new Thread(
                            () -> {
                              try {
                                Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
                              } catch (Throwable ignored) {
                              }
                              flutterJNI.prewarmEngine(Build.VERSION.SDK_INT);
                            },
                            "flutter-prewarm");
                    prewarmThread.setPriority(Thread.MAX_PRIORITY);
                    prewarmThread.start();
                    preInitialized = true;
                  } catch (Throwable throwable) {
                    Log.w(
                        TAG,
                        "Release pre-initialization fell back to on-demand init: " + throwable);
                  }
                }

                try {
                  float fps = FlutterStartupPrewarmer.getCachedRefreshRateFps(appContext);
                  if (fps <= 0.0f) {
                    final DisplayManager dm =
                        (DisplayManager) appContext.getSystemService(Context.DISPLAY_SERVICE);
                    if (dm != null) {
                      final Display primaryDisplay = dm.getDisplay(Display.DEFAULT_DISPLAY);
                      if (primaryDisplay != null) {
                        fps = primaryDisplay.getRefreshRate();
                      }
                    }
                  }
                  if (fps > 0.0f) {
                    preloadedRefreshRateFps = fps;
                    flutterJNI.setRefreshRateFPS(fps);
                  }
                } catch (Throwable ignored) {
                }

                flutterJNI.updateRefreshRate();
                executorService.execute(
                    () -> {
                      hasMoreThanTwoFastCores();
                      final int prevFontPriority = Process.getThreadPriority(Process.myTid());
                      try {
                        Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND);
                        flutterJNI.prefetchDefaultFontManager();
                      } finally {
                        try {
                          Process.setThreadPriority(prevFontPriority);
                        } catch (Throwable ignored) {
                        }
                      }
                    });

                return new InitResult(
                    appStoragePath,
                    engineCachesPath,
                    dataDirPath,
                    appFlutterInfo,
                    totalMemBytes,
                    preInitialized,
                    softwareRendering);
    } finally {
      try {
        Process.setThreadPriority(Process.THREAD_PRIORITY_DEFAULT);
      } catch (Throwable ignored) {
      }
    }
  }

  private void loadNativeLibrary(
      @NonNull Context appContext, @NonNull FlutterApplicationInfo appInfo) {
    try {
      flutterJNI.loadLibrary(appContext);
    } catch (UnsatisfiedLinkError unsatisfiedLinkError) {
      String couldntFindVersion = "couldn't find \"libflutter.so\"";
      String notFoundVersion = "dlopen failed: library \"libflutter.so\" not found";

      if (unsatisfiedLinkError.toString().contains(couldntFindVersion)
          || unsatisfiedLinkError.toString().contains(notFoundVersion)) {
        String cpuArch = System.getProperty("os.arch");
        File nativeLibsDir = getFileFromPath(appInfo.nativeLibraryDir);
        String[] nativeLibsContents = nativeLibsDir.list();

        List<String> splitAndSourceDirs = new ArrayList<>();
        String[] abis = Build.SUPPORTED_ABIS;
        for (String abi : abis) {
          String libPathSuffix = "!" + File.separator + "lib" + File.separator + abi;

          String[] splitSourceDirs = appContext.getApplicationInfo().splitSourceDirs;
          List<String> splitLibPaths = new ArrayList<>();
          if (splitSourceDirs != null) {
            for (String splitSourceDir : splitSourceDirs) {
              splitLibPaths.add(splitSourceDir + libPathSuffix);
            }
            splitAndSourceDirs.addAll(splitLibPaths);
          }

          String baseApkPath = appContext.getApplicationInfo().sourceDir;
          if (baseApkPath != null && !baseApkPath.isEmpty()) {
            String baseApkLibDir = baseApkPath + libPathSuffix;
            splitAndSourceDirs.add(baseApkLibDir);
          }
        }

        throw new UnsupportedOperationException(
            "Could not load libflutter.so this is possibly because the application"
                + " is running on an architecture that Flutter Android does not support (e.g. x86)"
                + " see https://docs.flutter.dev/deployment/android#what-are-the-supported-target-architectures"
                + " for more detail.\n"
                + "App is using cpu architecture: "
                + cpuArch
                + ", and the native libraries directory (with path "
                + nativeLibsDir.getAbsolutePath()
                + ") "
                + (nativeLibsDir.exists()
                    ? "contains the following files: " + Arrays.toString(nativeLibsContents)
                    : "does not exist")
                + (splitAndSourceDirs.isEmpty()
                    ? ""
                    : ", and the split and source libraries directory (with path(s) "
                        + splitAndSourceDirs
                        + ")")
                + ".",
            unsatisfiedLinkError);
      }

      throw unsatisfiedLinkError;
    }
  }

  /**
   * Starts initialization of the native system.
   *
   * @param applicationContext The Android application context.
   */
  public void startInitialization(@NonNull Context applicationContext) {
    startInitialization(applicationContext, new Settings());
  }

  /**
   * Starts initialization of the native system.
   *
   * <p>This loads the Flutter engine's native library to enable subsequent JNI calls. This also
   * starts locating and unpacking Dart resources packaged in the app's APK.
   *
   * <p>Calling this method multiple times has no effect.
   *
   * @param applicationContext The Android application context.
   * @param settings Configuration settings.
   */
  public void startInitialization(@NonNull Context applicationContext, @NonNull Settings settings) {
    // Do not run startInitialization more than once.
    if (this.settings != null) {
      return;
    }
    if (Looper.myLooper() != Looper.getMainLooper()) {
      throw new IllegalStateException("startInitialization must be called on the main thread");
    }

    try (TraceSection e = TraceSection.scoped("FlutterLoader#startInitialization")) {
      // Ensure that the context is actually the application context.
      final Context appContext = applicationContext.getApplicationContext();

      final Future<InitResult> existingPreload;
      synchronized (initLock) {
        if (this.settings != null) {
          return;
        }
        this.settings = settings;
        existingPreload = preloadFuture;
      }

      initStartTimestampMillis = SystemClock.uptimeMillis();
      if (existingPreload != null) {
        FlutterApplicationInfo preloaded = preloadedApplicationInfo;
        flutterApplicationInfo =
            preloaded != null ? preloaded : ApplicationInfoLoader.load(appContext);

        float fps = preloadedRefreshRateFps;
        if (fps <= 0.0f) {
          fps = FlutterStartupPrewarmer.getCachedRefreshRateFps(appContext);
        }
        final DisplayManager dm =
            (DisplayManager) appContext.getSystemService(Context.DISPLAY_SERVICE);
        VsyncWaiter waiter =
            VsyncWaiter.getInstance(dm, flutterJNI, fps, /*deferDisplayListener=*/ true);
        waiter.init();

        initResultFuture = existingPreload;
        return;
      }

      flutterApplicationInfo = ApplicationInfoLoader.load(appContext);

      final DisplayManager dm =
          (DisplayManager) appContext.getSystemService(Context.DISPLAY_SERVICE);
      VsyncWaiter waiter = VsyncWaiter.getInstance(dm, flutterJNI);
      waiter.init();

      // Use a background thread for initialization tasks that require disk access.
      Callable<InitResult> initTask =
          new Callable<InitResult>() {
            @Override
            public InitResult call() {
              try (TraceSection e = TraceSection.scoped("FlutterLoader initTask")) {
                ResourceExtractor resourceExtractor = initResources(appContext);

                maybePrefetchLibFlutterBeforeDlopen(appContext);
                loadNativeLibrary(appContext, flutterApplicationInfo);

                flutterJNI.updateRefreshRate();

                // Prefetch the default font manager as soon as possible on a background thread.
                // It helps to reduce time cost of engine setup that blocks the platform thread.
                executorService.execute(() -> flutterJNI.prefetchDefaultFontManager());

                if (resourceExtractor != null) {
                  resourceExtractor.waitForCompletion();
                }

                return new InitResult(
                    PathUtils.getFilesDir(appContext),
                    PathUtils.getCacheDirectory(appContext),
                    PathUtils.getDataDirectory(appContext));
              }
            }
          };
      initResultFuture = executorService.submit(initTask);
    }
  }

  /**
   * Blocks until initialization of the native system has completed.
   *
   * <p>Calling this method multiple times has no effect.
   *
   * @param applicationContext The Android application context.
   * @param args Flags sent to the Flutter runtime.
   */
  public void ensureInitializationComplete(
      @NonNull Context applicationContext, @Nullable String[] args) {
    ensureInitializationComplete(applicationContext, args, BuildConfig.RELEASE);
  }

  /**
   * Blocks until initialization of the native system has completed.
   *
   * <p>Calling this method multiple times has no effect.
   *
   * @param applicationContext The Android application context.
   * @param args Flags sent to the Flutter runtime.
   * @param isRelease Whether or not the Flutter component is running in release mode.
   */
  @VisibleForTesting
  void ensureInitializationComplete(
      @NonNull Context applicationContext, @Nullable String[] args, @NonNull boolean isRelease) {
    if (initialized) {
      return;
    }
    if (Looper.myLooper() != Looper.getMainLooper()) {
      throw new IllegalStateException(
          "ensureInitializationComplete must be called on the main thread");
    }
    if (settings == null) {
      throw new IllegalStateException(
          "ensureInitializationComplete must be called after startInitialization");
    }

    try (TraceSection e = TraceSection.scoped("FlutterLoader#ensureInitializationComplete")) {
      InitResult result = initResultFuture.get();
      if (flutterApplicationInfo == null && result.flutterApplicationInfo != null) {
        flutterApplicationInfo = result.flutterApplicationInfo;
      }

      if (result.preInitializedInRelease
          && isRelease
          && (args == null || args.length == 0)
          && settings.getLogTag() == null) {
        enableSoftwareRendering = result.preInitializedSoftwareRendering;
        initialized = true;
        return;
      }

      ApplicationInfo applicationInfo =
          FlutterStartupPrewarmer.getCachedApplicationInfo(applicationContext);
      if (applicationInfo == null) {
        applicationInfo =
            applicationContext
                .getPackageManager()
                .getApplicationInfo(
                    applicationContext.getPackageName(), PackageManager.GET_META_DATA);
      }

      List<String> shellArgs = new ArrayList<>();
      enableSoftwareRendering =
          collectShellArgs(
              applicationContext,
              applicationInfo.metaData,
              flutterApplicationInfo,
              result.engineCachesPath,
              result.dataDirPath,
              args,
              settings.getLogTag(),
              isRelease,
              result.totalMemBytes,
              shellArgs);

      String kernelPath = null;
      if (BuildConfig.DEBUG || BuildConfig.JIT_RELEASE) {
        String snapshotAssetPath =
            result.dataDirPath + File.separator + flutterApplicationInfo.flutterAssetsDir;
        kernelPath = snapshotAssetPath + File.separator + DEFAULT_KERNEL_BLOB;
      }

      long initTimeMillis = SystemClock.uptimeMillis() - initStartTimestampMillis;

      flutterJNI.init(
          applicationContext,
          shellArgs.toArray(new String[0]),
          kernelPath,
          result.appStoragePath,
          result.engineCachesPath,
          initTimeMillis,
          Build.VERSION.SDK_INT);

      initialized = true;
      WindowInfoRepositoryCallbackAdapterWrapper.preload(applicationContext);
    } catch (Exception e) {
      Log.e(TAG, "Flutter initialization failed.", e);
      throw new RuntimeException(e);
    }
  }

  private boolean collectShellArgs(
      @NonNull Context applicationContext,
      @Nullable Bundle applicationMetaData,
      @NonNull FlutterApplicationInfo appInfo,
      @NonNull String engineCachesPath,
      @NonNull String dataDirPath,
      @Nullable String[] args,
      @Nullable String logTag,
      boolean isRelease,
      long cachedTotalMemBytes,
      @NonNull List<String> shellArgs) {
    boolean softwareRendering = false;
    // Add engine flags for which defaults set internally take precedent.
    shellArgs.add("--icu-symbol-prefix=_binary_icudtl_dat");
    shellArgs.add(
        "--icu-native-lib-path=" + appInfo.nativeLibraryDir + File.separator + DEFAULT_LIBRARY);

    boolean oldGenHeapSizeSet = false;
    boolean isLeakVMSet = false;

    if (applicationMetaData != null) {
      for (FlutterEngineFlags.Flag flag : FlutterEngineFlags.ALL_FLAGS) {
        String metadataKey = flag.metadataKey;
        if (!applicationMetaData.containsKey(metadataKey)) {
          continue;
        }

        if (flag == FlutterEngineFlags.TEST_FLAG) {
          Log.w(
              TAG,
              "For testing purposes only: test flag specified in the manifest was loaded by the FlutterLoader.");
          continue;
        } else if (FlutterEngineFlags.isDisabled(flag)) {
          throw new IllegalArgumentException(
              metadataKey
                  + " is disabled and no longer allowed. Please remove this flag from your application manifest.");
        } else if (FlutterEngineFlags.getReplacementFlagIfDeprecated(flag) != null) {
          Log.w(
              TAG,
              "If you are trying to specify "
                  + metadataKey
                  + " in your application manifest, please make sure to use the new metadata key name: "
                  + FlutterEngineFlags.getReplacementFlagIfDeprecated(flag).metadataKey);
        } else if (!flag.allowedInRelease && isRelease) {
          Log.e(
              TAG,
              "Flag with metadata key "
                  + metadataKey
                  + " is not allowed in release builds and will be ignored if specified in the application manifest or via the command line.");
          continue;
        }

        if (flag == FlutterEngineFlags.OLD_GEN_HEAP_SIZE) {
          oldGenHeapSizeSet = true;
        } else if (flag == FlutterEngineFlags.LEAK_VM) {
          isLeakVMSet = true;
        } else if (flag == FlutterEngineFlags.ENABLE_SOFTWARE_RENDERING) {
          softwareRendering =
              applicationMetaData.getBoolean(
                  FlutterEngineFlags.ENABLE_SOFTWARE_RENDERING.metadataKey, false);
        } else if (flag == FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME
            || flag == FlutterEngineFlags.DEPRECATED_AOT_SHARED_LIBRARY_NAME) {
          String aotSharedLibraryPath = applicationMetaData.getString(metadataKey);
          if (aotSharedLibraryPath == null) {
            Log.e(
                TAG,
                "Flag "
                    + metadataKey
                    + " was specified with an empty path. Please specify a path to the desired AOT shared library.");
          } else {
            maybeAddAotSharedLibraryNameArg(applicationContext, aotSharedLibraryPath, shellArgs);
          }
          continue;
        }

        String arg = flag.engineArgument;
        if (flag.hasCommandLineValue()) {
          Object valueObj = applicationMetaData.get(metadataKey);
          String value = valueObj != null ? valueObj.toString() : null;
          if (value == null) {
            Log.e(
                TAG,
                "Flag with metadata key "
                    + metadataKey
                    + " requires a value, but no value was found. Please specify a value.");
            continue;
          }
          shellArgs.add(arg + value);
          continue;
        }

        if (applicationMetaData.getBoolean(metadataKey, false)) {
          shellArgs.add(arg);
        }
      }

      if (isRelease) {
        List<String> parsedArgs = getManifestEngineShellArgs(applicationMetaData);
        if (parsedArgs != null) {
          for (String arg : parsedArgs) {
            FlutterEngineFlags.Flag flag = FlutterEngineFlags.getFlagByEngineArgument(arg);
            if (flag == null) {
              shellArgs.add(arg);
              continue;
            } else if (flag.equals(FlutterEngineFlags.TEST_FLAG)) {
              Log.w(
                  TAG,
                  "For testing purposes only: test flag specified on the command line was loaded by the FlutterLoader.");
              continue;
            } else if (!flag.allowedInRelease) {
              Log.e(
                  TAG, "Flag " + arg + " is not allowed in release builds and will be ignored.");
              continue;
            } else if (flag.equals(FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME)
                || flag.equals(FlutterEngineFlags.DEPRECATED_AOT_SHARED_LIBRARY_NAME)) {
              String aotSharedLibraryPath = arg.substring(flag.engineArgument.length());
              maybeAddAotSharedLibraryNameArg(applicationContext, aotSharedLibraryPath, shellArgs);
              continue;
            }

            shellArgs.add(arg);
          }
        }
      }
    }

    if (args != null) {
      for (String arg : args) {
        FlutterEngineFlags.Flag flag = FlutterEngineFlags.getFlagByEngineArgument(arg);
        if (flag == null) {
          shellArgs.add(arg);
          continue;
        } else if (flag.equals(FlutterEngineFlags.TEST_FLAG)) {
          Log.w(
              TAG,
              "For testing purposes only: test flag specified on the command line was loaded by the FlutterLoader.");
          continue;
        } else if (flag.equals(FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME)
            || flag.equals(FlutterEngineFlags.DEPRECATED_AOT_SHARED_LIBRARY_NAME)) {
          String aotSharedLibraryPath =
              arg.substring(FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME.engineArgument.length());
          maybeAddAotSharedLibraryNameArg(applicationContext, aotSharedLibraryPath, shellArgs);
          continue;
        } else if (!flag.allowedInRelease && isRelease) {
          Log.e(
              TAG,
              "Command line argument "
                  + arg
                  + " is not allowed in release builds and will be ignored if specified in the application manifest or via the command line.");
          continue;
        }

        shellArgs.add(arg);
      }
    }

    if (BuildConfig.DEBUG || BuildConfig.JIT_RELEASE) {
      String snapshotAssetPath = dataDirPath + File.separator + appInfo.flutterAssetsDir;
      shellArgs.add("--" + SNAPSHOT_ASSET_PATH_KEY + "=" + snapshotAssetPath);
      shellArgs.add(FlutterEngineFlags.VM_SNAPSHOT_DATA.engineArgument + appInfo.vmSnapshotData);
      shellArgs.add(
          FlutterEngineFlags.ISOLATE_SNAPSHOT_DATA.engineArgument + appInfo.isolateSnapshotData);
    } else {
      shellArgs.add(
          FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME.engineArgument + appInfo.aotSharedLibraryName);
      shellArgs.add(
          FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME.engineArgument
              + appInfo.nativeLibraryDir
              + File.separator
              + appInfo.aotSharedLibraryName);
      if (BuildConfig.PROFILE) {
        shellArgs.add("--" + AOT_VMSERVICE_SHARED_LIBRARY_NAME + "=" + VMSERVICE_SNAPSHOT_LIBRARY);
      }
    }

    shellArgs.add("--cache-dir-path=" + engineCachesPath);
    if (appInfo.domainNetworkPolicy != null) {
      shellArgs.add("--domain-network-policy=" + appInfo.domainNetworkPolicy);
    }
    if (logTag != null) {
      shellArgs.add("--log-tag=" + logTag);
    }

    if (!oldGenHeapSizeSet) {
      long totalMem = cachedTotalMemBytes;
      if (totalMem <= 0) {
        // Default to half of total memory. Read via Os.sysconf() to avoid a
        // synchronous ActivityManager.getMemoryInfo() Binder IPC on startup.
        try {
          long physPages = Os.sysconf(OsConstants._SC_PHYS_PAGES);
          long pageSize = Os.sysconf(OsConstants._SC_PAGE_SIZE);
          if (physPages > 0 && pageSize > 0) {
            totalMem = physPages * pageSize;
          }
        } catch (Throwable ignored) {
          // Fall back to ActivityManager below.
        }
      }
      if (totalMem <= 0) {
        ActivityManager activityManager =
            (ActivityManager) applicationContext.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo memInfo = new ActivityManager.MemoryInfo();
        activityManager.getMemoryInfo(memInfo);
        totalMem = memInfo.totalMem;
      }
      int oldGenHeapSizeMegaBytes = (int) (totalMem / 1e6 / 2);
      shellArgs.add(FlutterEngineFlags.OLD_GEN_HEAP_SIZE.engineArgument + oldGenHeapSizeMegaBytes);
    }

    DisplayMetrics displayMetrics = applicationContext.getResources().getDisplayMetrics();
    int screenWidth = displayMetrics.widthPixels;
    int screenHeight = displayMetrics.heightPixels;
    int resourceCacheMaxBytesThreshold = screenWidth * screenHeight * 12 * 4;
    shellArgs.add("--resource-cache-max-bytes-threshold=" + resourceCacheMaxBytesThreshold);

    shellArgs.add("--prefetched-default-font-manager");

    if (!isLeakVMSet) {
      shellArgs.add(FlutterEngineFlags.LEAK_VM.engineArgument + "true");
    }
    return softwareRendering;
  }

  private void maybePrefetchLibFlutterBeforeDlopen(@NonNull Context appContext) {
    if (readProcessMajorFaults() < COLD_PAGE_CACHE_MIN_MAJOR_FAULTS
        || !preDlopenPrefetchStarted.compareAndSet(false, true)) {
      return;
    }
    executorService.execute(
        () -> {
          boolean hwuiPrefetched = false;
          try (TraceSection e = TraceSection.scoped("FlutterLoader#prefetchLibFlutterPreDlopen")) {
            hwuiPrefetched = prefetchLibFlutterPrefix(appContext);
          } catch (Throwable ignored) {
            // Best-effort cold-disk readahead; dlopen succeeds regardless.
          }
          if (!hwuiPrefetched) {
            prefetchHwuiShaderCaches(appContext);
          }
        });
  }

  private static void prefetchHwuiShaderCaches(@NonNull Context appContext) {
    final List<File> dirs = new ArrayList<>(4);
    final Set<String> seenDirs = new HashSet<>(4);
    try {
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_24) {
        final Context deCtx = appContext.createDeviceProtectedStorageContext();
        if (deCtx != null) {
          final File deCache = deCtx.getCacheDir();
          if (deCache != null && seenDirs.add(deCache.getPath())) {
            dirs.add(deCache);
          }
          final File deCodeCache = deCtx.getCodeCacheDir();
          if (deCodeCache != null && seenDirs.add(deCodeCache.getPath())) {
            dirs.add(deCodeCache);
          }
        }
      }
    } catch (Throwable ignored) {
    }
    try {
      final File codeCache = appContext.getCodeCacheDir();
      if (codeCache != null && seenDirs.add(codeCache.getPath())) {
        dirs.add(codeCache);
      }
      final File cache = appContext.getCacheDir();
      if (cache != null && seenDirs.add(cache.getPath())) {
        dirs.add(cache);
      }
    } catch (Throwable ignored) {
    }
    if (dirs.isEmpty()) {
      return;
    }
    final String[] names = {
      "com.android.skia.shaders_cache",
      "com.android.opengl.shaders_cache",
    };
    byte[] buf = null;
    try (TraceSection e = TraceSection.scoped("FlutterLoader#prefetchHwuiShaderCaches")) {
      for (File dir : dirs) {
        for (String name : names) {
          final File cacheFile = new File(dir, name);
          if (!cacheFile.isFile() || cacheFile.length() <= 0) {
            continue;
          }
          if (buf == null) {
            buf = new byte[128 * 1024];
          }
          int remaining = PRE_DLOPEN_PREFETCH_MAX_BYTES;
          try (FileInputStream fis = new FileInputStream(cacheFile)) {
            while (remaining > 0) {
              final int n = fis.read(buf, 0, Math.min(buf.length, remaining));
              if (n <= 0) {
                break;
              }
              remaining -= n;
            }
          } catch (IOException ignored) {
          }
        }
      }
    } catch (Throwable ignored) {
      // Best-effort cold-disk readahead; HWUI loads caches lazily on miss.
    }
  }

  private static long readProcessMajorFaults() {
    byte[] buf = new byte[512];
    int len;
    try (FileInputStream fis = new FileInputStream("/proc/self/stat")) {
      len = fis.read(buf);
    } catch (Throwable ignored) {
      return 0L;
    }
    if (len <= 0) {
      return 0L;
    }
    // Field 2 is "(comm)" which may contain spaces; find the last ')'.
    int rparen = -1;
    for (int i = len - 1; i >= 0; i--) {
      if (buf[i] == ')') {
        rparen = i;
        break;
      }
    }
    if (rparen < 0 || rparen + 2 >= len) {
      return 0L;
    }
    // Fields after ") ": 0=state(3), ..., 9=majflt(12).
    int field = 0;
    int i = rparen + 2;
    while (i < len && field < 9) {
      while (i < len && buf[i] != ' ') {
        i++;
      }
      while (i < len && buf[i] == ' ') {
        i++;
      }
      field++;
    }
    if (field != 9 || i >= len) {
      return 0L;
    }
    long val = 0L;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
      val = val * 10L + (buf[i] - '0');
      i++;
    }
    return val;
  }

  private static int readLe16(byte[] b, int off) {
    return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
  }

  private static long readLe32(byte[] b, int off) {
    return (b[off] & 0xFFL)
        | ((b[off + 1] & 0xFFL) << 8)
        | ((b[off + 2] & 0xFFL) << 16)
        | ((b[off + 3] & 0xFFL) << 24);
  }

  private static long readLe64(byte[] b, int off) {
    return readLe32(b, off) | (readLe32(b, off + 4) << 32);
  }

  private static void prefetchFileRange(
      RandomAccessFile raf, long baseOff, long relOff, long len, long entrySize, byte[] buf)
      throws IOException {
    if (relOff < 0L || len <= 0L || relOff >= entrySize) {
      return;
    }
    long remaining = Math.min(len, entrySize - relOff);
    raf.seek(baseOff + relOff);
    while (remaining > 0L) {
      int n = raf.read(buf, 0, (int) Math.min(buf.length, remaining));
      if (n <= 0) {
        break;
      }
      remaining -= n;
    }
  }

  private static void prefetchElfColdRegions(
      RandomAccessFile raf,
      long baseOff,
      long entrySize,
      @NonNull Context appContext)
      throws IOException {
    final byte[] buf = new byte[PRE_DLOPEN_PREFETCH_CHUNK_BYTES];
    long relroOff = 0L;
    long relroLen = 0L;
    long ehOff = 0L;
    long textOff = 0L;
    long textSize = 0L;

    if (entrySize >= 64L) {
      byte[] ehdr = new byte[64];
      raf.seek(baseOff);
      raf.readFully(ehdr);
      if (ehdr[0] == 0x7F
          && ehdr[1] == 'E'
          && ehdr[2] == 'L'
          && ehdr[3] == 'F'
          && ehdr[4] == 2) {
        long phoff = readLe64(ehdr, 32);
        long shoff = readLe64(ehdr, 40);
        int phentsize = readLe16(ehdr, 54);
        int phnum = readLe16(ehdr, 56);
        int shentsize = readLe16(ehdr, 58);
        int shnum = readLe16(ehdr, 60);
        if (phentsize == 56
            && phnum > 0
            && phnum <= 64
            && phoff >= 0L
            && phoff + (long) phnum * 56L <= entrySize) {
          byte[] ph = new byte[phnum * 56];
          raf.seek(baseOff + phoff);
          raf.readFully(ph);
          for (int i = 0; i < phnum; i++) {
            int o = i * 56;
            long pType = readLe32(ph, o);
            long pOffset = readLe64(ph, o + 8);
            long pFilesz = readLe64(ph, o + 32);
            if (pType == 0x6474e552L && pFilesz > 0L) {
              long pltPad = Math.min(pOffset, 16L * 1024L);
              relroOff = pOffset - pltPad;
              relroLen = pFilesz + pltPad + 64L * 1024L;
            } else if (pType == 0x6474e550L) {
              ehOff = pOffset;
            }
          }
        }
        if (shentsize == 64
            && shnum > 0
            && shnum <= 256
            && shoff > 0L
            && shoff + (long) shnum * 64L <= entrySize) {
          byte[] sh = new byte[shnum * 64];
          raf.seek(baseOff + shoff);
          raf.readFully(sh);
          for (int i = 0; i < shnum; i++) {
            int o = i * 64;
            long shType = readLe32(sh, o + 4);
            long shFlags = readLe64(sh, o + 8);
            long shOffset = readLe64(sh, o + 24);
            long shSize = readLe64(sh, o + 32);
            if (shType == 1L && (shFlags & 6L) == 6L && shSize > textSize) {
              textOff = shOffset;
              textSize = shSize;
            }
          }
        }
        if (textSize == 0L && ehOff > 0L && ehOff + 1536L * 1024L < entrySize) {
          textOff = ehOff + 1536L * 1024L;
          textSize = entrySize - textOff;
        }
      }
    }

    final long hdrLen = 192L * 1024L;
    final long ctorChunk = 128L * 1024L;
    // 1. .plt + RELRO + .data at tail of image (written by BIND_NOW under g_dl_mutex while
    //    dlopen concurrently faults ELF headers/relocs from offset 0).
    prefetchFileRange(raf, baseOff, relroOff, relroLen, entrySize, buf);
    // 2. ELF headers, symbol/hash tables, and dynamic relocations (if we beat dlopen).
    prefetchFileRange(raf, baseOff, 0L, hdrLen, entrySize, buf);
    // 3. Band 0 .init_array constructors + earliest JNI_OnLoad entry code.
    if (textSize > 0L) {
      prefetchFileRange(raf, baseOff, textOff, Math.min(textSize, ctorChunk), entrySize, buf);
    }
    // 4. .rodata up to PT_GNU_EH_FRAME (read synchronously by global constructors while holding
    //    g_dl_mutex; stopping at ehOff skips .eh_frame_hdr/.eh_frame completely).
    if (ehOff > hdrLen) {
      final long rodataMax = 4L * 1024L * 1024L;
      prefetchFileRange(raf, baseOff, hdrLen, Math.min(ehOff - hdrLen, rodataMax), entrySize, buf);
    }
    // 5. Tiny HWUI shader cache (device-protected storage on API 24+).
    prefetchHwuiShaderCaches(appContext);
    // 6. Remainder of Band 1 hot .text prefix (skipping .eh_frame completely).
    if (textSize > ctorChunk) {
      final long hotTextMax = 3072L * 1024L;
      prefetchFileRange(
          raf,
          baseOff,
          textOff + ctorChunk,
          Math.min(textSize, hotTextMax) - ctorChunk,
          entrySize,
          buf);
    }
  }

  private static boolean prefetchLibFlutterPrefix(@NonNull Context appContext) {
    final ApplicationInfo info = appContext.getApplicationInfo();
    if (info == null) {
      return false;
    }
    if (info.nativeLibraryDir != null) {
      File extracted = new File(info.nativeLibraryDir, DEFAULT_LIBRARY);
      if (extracted.isFile()) {
        try (RandomAccessFile raf = new RandomAccessFile(extracted, "r")) {
          prefetchElfColdRegions(raf, 0L, raf.length(), appContext);
          return true;
        } catch (IOException ignored) {
          return false;
        }
      }
    }

    final String[] abis =
        Process.is64Bit() ? Build.SUPPORTED_64_BIT_ABIS : Build.SUPPORTED_32_BIT_ABIS;
    if (abis == null || abis.length == 0) {
      return false;
    }
    final String primaryEntry = "lib/" + abis[0] + "/" + DEFAULT_LIBRARY;

    List<String> apkPaths = new ArrayList<>();
    if (info.sourceDir != null && !info.sourceDir.isEmpty()) {
      apkPaths.add(info.sourceDir);
    }
    if (info.splitSourceDirs != null) {
      Collections.addAll(apkPaths, info.splitSourceDirs);
    }

    for (String apkPath : apkPaths) {
      if (prefetchApkEntryPrefix(apkPath, primaryEntry, appContext)) {
        return true;
      }
    }
    return false;
  }

  private static boolean prefetchApkEntryPrefix(
      @NonNull String apkPath,
      @NonNull String target,
      @NonNull Context appContext) {
    try (RandomAccessFile raf = new RandomAccessFile(apkPath, "r")) {
      final long fileSize = raf.length();
      if (fileSize < 22L) {
        return false;
      }
      long cdSize = 0L;
      long cdOffset = 0L;
      boolean foundEocd = false;
      byte[] eocd = new byte[22];
      raf.seek(fileSize - 22L);
      raf.readFully(eocd);
      if (readLe32(eocd, 0) == 0x06054b50L && readLe16(eocd, 20) == 0) {
        cdSize = readLe32(eocd, 12);
        cdOffset = readLe32(eocd, 16);
        foundEocd = true;
      }
      if (!foundEocd
          || cdSize == 0L
          || cdSize > 4L * 1024L * 1024L
          || cdOffset == 0xFFFFFFFFL
          || cdOffset + cdSize > fileSize) {
        return false;
      }
      byte[] cd = new byte[(int) cdSize];
      raf.seek(cdOffset);
      raf.readFully(cd);

      int pos = 0;
      while (pos + 46 <= cd.length) {
        if (readLe32(cd, pos) != 0x02014b50L) {
          break;
        }
        int method = readLe16(cd, pos + 10);
        long compSize = readLe32(cd, pos + 20);
        int nameLen = readLe16(cd, pos + 28);
        int extraLen = readLe16(cd, pos + 30);
        int commentLen = readLe16(cd, pos + 32);
        long lfhOffset = readLe32(cd, pos + 42);
        int entryTotal = 46 + nameLen + extraLen + commentLen;
        if (pos + entryTotal > cd.length) {
          break;
        }
        if (method == 0
            && compSize > 0L
            && nameLen == target.length()
            && target.equals(new String(cd, pos + 46, nameLen, StandardCharsets.UTF_8))
            && lfhOffset != 0xFFFFFFFFL
            && lfhOffset + 30L <= fileSize) {
          byte[] lfh = new byte[30];
          raf.seek(lfhOffset);
          raf.readFully(lfh);
          if (readLe32(lfh, 0) != 0x04034b50L) {
            return false;
          }
          long dataOffset = lfhOffset + 30L + readLe16(lfh, 26) + readLe16(lfh, 28);
          if (dataOffset + compSize > fileSize) {
            return false;
          }
          prefetchElfColdRegions(raf, dataOffset, compSize, appContext);
          return true;
        }
        pos += entryTotal;
      }
    } catch (IOException ignored) {
    }
    return false;
  }

  /**
   * Asynchronously warms Android's process-global {@code GraphicBufferAllocator} HAL connection
   * and vendor {@code mapper.*.so} shared library on a background thread.
   *
   * <p>Called after {@code libflutter.so} and {@code libapp.so} have loaded so {@code dlopen()}
   * inside the vendor mapper does not contend on {@code g_dl_mutex} with engine startup, while
   * finishing ahead of Impeller's first swapchain {@code AHardwareBuffer_allocate()} on the raster
   * thread. Allocating and immediately closing a 1x1 {@link HardwareBuffer} retains zero memory.
   */
  public static void prewarmHardwareBufferAllocator() {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_28
        || FlutterInjector.isInstanceOverridden()
        || !hardwareBufferPrewarmStarted.compareAndSet(false, true)) {
      return;
    }
    FlutterInjector.instance()
        .executorService()
        .execute(
            () -> {
              final int prevPriority = Process.getThreadPriority(Process.myTid());
              try (TraceSection e =
                  TraceSection.scoped("FlutterLoader#prewarmHardwareBufferAllocator")) {
                try {
                  Process.setThreadPriority(Process.THREAD_PRIORITY_DEFAULT);
                } catch (Throwable ignored) {
                }
                long usage =
                    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE
                        | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT
                        | HardwareBuffer.USAGE_COMPOSER_OVERLAY;
                if (Build.VERSION.SDK_INT >= API_LEVELS.API_29
                    && !HardwareBuffer.isSupported(1, 1, HardwareBuffer.RGBA_8888, 1, usage)) {
                  usage =
                      HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE
                          | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT;
                }
                try (HardwareBuffer buffer =
                    HardwareBuffer.create(1, 1, HardwareBuffer.RGBA_8888, 1, usage)) {
                  // Closed immediately; only process-wide allocator/mapper initialization persists.
                }
              } catch (Throwable ignored) {
                // Best-effort startup optimization; fallback is lazy init on first allocation.
              } finally {
                try {
                  Process.setThreadPriority(prevPriority);
                } catch (Throwable ignored) {
                }
              }
            });
  }

  /**
   * Returns whether the device exposes more than two non-LITTLE CPU cores, or a homogeneous or
   * all-big topology whose minimum peak frequency is at least 2.8 GHz.
   *
   * <p>Used to avoid running heavy synchronous prewarm work concurrently with GPU context startup
   * on 2+6 mid-range/budget SoCs where both compete for the only two fast cores.
   */
  public static boolean hasMoreThanTwoFastCores() {
    final Boolean cached = cachedMoreThanTwoFastCores;
    if (cached != null) {
      return cached;
    }
    final int cpuCount = Runtime.getRuntime().availableProcessors();
    if (cpuCount <= 2) {
      cachedMoreThanTwoFastCores = false;
      return false;
    }
    long minFreq = Long.MAX_VALUE;
    long maxFreq = Long.MIN_VALUE;
    final long[] freqs = new long[cpuCount];
    int readable = 0;
    final byte[] buf = new byte[32];
    for (int i = 0; i < cpuCount; i++) {
      long freq = -1;
      try (FileInputStream fis =
          new FileInputStream("/sys/devices/system/cpu/cpu" + i + "/cpufreq/cpuinfo_max_freq")) {
        final int n = fis.read(buf);
        long val = 0;
        boolean sawDigit = false;
        for (int j = 0; j < n; j++) {
          final byte b = buf[j];
          if (b >= '0' && b <= '9') {
            val = val * 10 + (b - '0');
            sawDigit = true;
          } else if (sawDigit) {
            break;
          }
        }
        if (sawDigit && val > 0) {
          freq = val;
        }
      } catch (IOException | SecurityException ignored) {
      }
      freqs[i] = freq;
      if (freq > 0) {
        readable++;
        if (freq < minFreq) {
          minFreq = freq;
        }
        if (freq > maxFreq) {
          maxFreq = freq;
        }
      }
    }
    final boolean result;
    if (readable <= 2) {
      result = false;
    } else if (maxFreq == minFreq || minFreq >= 2_800_000L) {
      // Treat homogeneous topologies and all-big topologies (e.g., Snapdragon 8 Elite
      // 2x4.47 GHz + 6x3.53 GHz) as having >2 fast cores; freqs[i] > minFreq alone
      // misclassifies 2+6 all-big chips as having only 2 fast cores.
      result = true;
    } else {
      int fastCount = 0;
      for (int i = 0; i < cpuCount; i++) {
        if (freqs[i] > minFreq) {
          fastCount++;
        }
      }
      result = fastCount > 2;
    }
    cachedMoreThanTwoFastCores = result;
    return result;
  }

  @VisibleForTesting
  public static void setMoreThanTwoFastCoresForTesting(@Nullable Boolean value) {
    cachedMoreThanTwoFastCores = value;
  }

  /**
   * Adds the AOT shared library name argument to the shell args if the provided path is safe.
   *
   * <p>If the path is safe, it will be added to the beginning of the arguments list of arguments.
   * The earlier specified path takes precedence over any later specified paths for the AOT shared
   * library name argument.
   */
  private void maybeAddAotSharedLibraryNameArg(
      @NonNull Context applicationContext,
      @NonNull String aotSharedLibraryPath,
      @NonNull List<String> shellArgs) {
    String safeAotSharedLibraryName = null;
    try {
      safeAotSharedLibraryName =
          getSafeAotSharedLibraryName(applicationContext, aotSharedLibraryPath);
    } catch (IOException exception) {
      Log.e(
          TAG,
          "Error while validating AOT shared library name flag: " + aotSharedLibraryPath,
          exception);
    }

    if (safeAotSharedLibraryName != null) {
      shellArgs.add(
          0, FlutterEngineFlags.AOT_SHARED_LIBRARY_NAME.engineArgument + safeAotSharedLibraryName);
    } else {
      // If the library path is not safe, we will skip adding this argument.
      Log.e(
          TAG,
          "Skipping unsafe AOT shared library name flag: "
              + aotSharedLibraryPath
              + ". Please ensure that the library is vetted and placed in your application's internal storage.");
    }
  }

  /**
   * Returns whether software rendering is enabled.
   *
   * <p>{@link #ensureInitializationComplete} must be called first in order to retrieve this value.
   * Otherwise, this will return false.
   */
  public boolean getSofwareRenderingEnabledViaManifest() {
    return enableSoftwareRendering;
  }

  /**
   * Returns the canonical path to the AOT shared library that the engine will use to load the
   * application's Dart code if it lives within a path we consider safe, which is a path within the
   * application's internal storage. Otherwise, returns null.
   *
   * <p>If the library lives within the application's internal storage, this means that the
   * application developer either explicitly placed the library there or set the Android Gradle
   * Plugin jniLibs packaging option {@code useLegacyPackaging} to true; see
   * https://developer.android.com/build/releases/past-releases/agp-4-2-0-release-notes#compress-native-libs-dsl
   * for more information.
   */
  private String getSafeAotSharedLibraryName(
      @NonNull Context applicationContext, @NonNull String aotSharedLibraryPath)
      throws IOException {
    // Canocalize path for safety analysis.
    File aotSharedLibraryFile = getFileFromPath(aotSharedLibraryPath);

    String aotSharedLibraryPathCanonicalPath;
    try {
      aotSharedLibraryPathCanonicalPath = aotSharedLibraryFile.getCanonicalPath();
    } catch (IOException e) {
      Log.e(
          TAG,
          "External path "
              + aotSharedLibraryFile.getPath()
              + " is not a valid path. Please ensure this shared AOT library exists.");
      return null;
    }

    // Check if library lives within application's internal storage.
    File internalStorageDirectory = applicationContext.getApplicationContext().getFilesDir();
    String internalStorageDirectoryPathCanonicalPath = internalStorageDirectory.getCanonicalPath();
    boolean livesWithinInternalStorage =
        aotSharedLibraryPathCanonicalPath.startsWith(
            internalStorageDirectoryPathCanonicalPath + File.separator);
    boolean isSoFile = aotSharedLibraryPathCanonicalPath.endsWith(".so");

    if (livesWithinInternalStorage && isSoFile) {
      return aotSharedLibraryPathCanonicalPath;
    }
    // If the library does not live within the application's internal storage, we will not use it.
    Log.e(
        TAG,
        "External path "
            + aotSharedLibraryPathCanonicalPath
            + " rejected; not overriding aot-shared-library-name.");
    return null;
  }

  @VisibleForTesting
  File getFileFromPath(String path) {
    return new File(path);
  }

  /**
   * Same as {@link #ensureInitializationComplete(Context, String[])} but waiting on a background
   * thread, then invoking {@code callback} on the {@code callbackHandler}.
   */
  public void ensureInitializationCompleteAsync(
      @NonNull Context applicationContext,
      @Nullable String[] args,
      @NonNull Handler callbackHandler,
      @NonNull Runnable callback) {
    if (Looper.myLooper() != Looper.getMainLooper()) {
      throw new IllegalStateException(
          "ensureInitializationComplete must be called on the main thread");
    }
    if (settings == null) {
      throw new IllegalStateException(
          "ensureInitializationComplete must be called after startInitialization");
    }
    if (initialized) {
      callbackHandler.post(callback);
      return;
    }
    executorService.execute(
        () -> {
          InitResult result;
          try {
            result = initResultFuture.get();
          } catch (Exception e) {
            Log.e(TAG, "Flutter initialization failed.", e);
            throw new RuntimeException(e);
          }
          HandlerCompat.createAsyncHandler(Looper.getMainLooper())
              .post(
                  () -> {
                    ensureInitializationComplete(applicationContext.getApplicationContext(), args);
                    callbackHandler.post(callback);
                  });
        });
  }

  /** Returns whether the FlutterLoader has finished loading the native library. */
  public boolean initialized() {
    return initialized;
  }

  /** Extract assets out of the APK that need to be cached as uncompressed files on disk. */
  private ResourceExtractor initResources(@NonNull Context applicationContext) {
    ResourceExtractor resourceExtractor = null;
    if (BuildConfig.DEBUG || BuildConfig.JIT_RELEASE) {
      final String dataDirPath = PathUtils.getDataDirectory(applicationContext);
      final String packageName = applicationContext.getPackageName();
      final PackageManager packageManager = applicationContext.getPackageManager();
      final AssetManager assetManager = applicationContext.getResources().getAssets();
      resourceExtractor =
          new ResourceExtractor(dataDirPath, packageName, packageManager, assetManager);

      // In debug/JIT mode these assets will be written to disk and then
      // mapped into memory so they can be provided to the Dart VM.
      resourceExtractor
          .addResource(fullAssetPathFrom(flutterApplicationInfo.vmSnapshotData))
          .addResource(fullAssetPathFrom(flutterApplicationInfo.isolateSnapshotData))
          .addResource(fullAssetPathFrom(DEFAULT_KERNEL_BLOB))
          .addResource(fullAssetPathFrom(VMSERVICE_SNAPSHOT_KERNEL));

      resourceExtractor.start();
    }
    return resourceExtractor;
  }

  @NonNull
  public String findAppBundlePath() {
    return flutterApplicationInfo.flutterAssetsDir;
  }

  /**
   * Returns the file name for the given asset. The returned file name can be used to access the
   * asset in the APK through the {@link android.content.res.AssetManager} API.
   *
   * @param asset the name of the asset. The name can be hierarchical
   * @return the filename to be used with {@link android.content.res.AssetManager}
   */
  @NonNull
  public String getLookupKeyForAsset(@NonNull String asset) {
    return fullAssetPathFrom(asset);
  }

  /**
   * Returns the file name for the given asset which originates from the specified packageName. The
   * returned file name can be used to access the asset in the APK through the {@link
   * android.content.res.AssetManager} API.
   *
   * @param asset the name of the asset. The name can be hierarchical
   * @param packageName the name of the package from which the asset originates
   * @return the file name to be used with {@link android.content.res.AssetManager}
   */
  @NonNull
  public String getLookupKeyForAsset(@NonNull String asset, @NonNull String packageName) {
    return getLookupKeyForAsset("packages" + File.separator + packageName + File.separator + asset);
  }

  /** Returns the configuration on whether flutter engine should automatically register plugins. */
  @NonNull
  public boolean automaticallyRegisterPlugins() {
    return flutterApplicationInfo.automaticallyRegisterPlugins;
  }

  @NonNull
  private String fullAssetPathFrom(@NonNull String filePath) {
    return flutterApplicationInfo.flutterAssetsDir + File.separator + filePath;
  }

  public static class Settings {
    private String logTag;

    @Nullable
    public String getLogTag() {
      return logTag;
    }

    /**
     * Set the tag associated with Flutter app log messages.
     *
     * @param tag Log tag.
     */
    public void setLogTag(String tag) {
      logTag = tag;
    }
  }
}
