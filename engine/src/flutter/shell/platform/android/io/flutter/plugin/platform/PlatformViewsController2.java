// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static io.flutter.Build.API_LEVELS;

import android.content.Context;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.Message;
import android.util.SparseArray;
import android.view.AttachedSurfaceControl;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.MotionEvent.PointerCoords;
import android.view.MotionEvent.PointerProperties;
import android.view.Surface;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.UiThread;
import androidx.annotation.VisibleForTesting;
import io.flutter.Log;
import io.flutter.embedding.android.AndroidTouchProcessor;
import io.flutter.embedding.android.FlutterView;
import io.flutter.embedding.android.MotionEventTracker;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.FlutterOverlaySurface;
import io.flutter.embedding.engine.dart.DartExecutor;
import io.flutter.embedding.engine.mutatorsstack.*;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.systemchannels.PlatformViewCreationRequest;
import io.flutter.embedding.engine.systemchannels.PlatformViewTouch;
import io.flutter.embedding.engine.systemchannels.PlatformViewsChannel2;
import io.flutter.plugin.editing.TextInputPlugin;
import io.flutter.view.AccessibilityBridge;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;

/**
 * Manages platform views.
 *
 * <p>Each {@link io.flutter.embedding.engine.FlutterEngine} has a single platform views controller.
 * A platform views controller can be attached to at most one Flutter view.
 * [PlatformViewsController2] is intentionally a different class from [PlatformViewsController] in
 * order to separate out the complexity of the first 3 platform view implementations (Virtual
 * Display, Texture Layer, and Hybrid Composition). From the 4th platform view implementation,
 * Hybrid Composition++.
 */
public class PlatformViewsController2 implements PlatformViewsAccessibilityDelegate {
  private static final String TAG = "PlatformViewsController2";

  private PlatformViewRegistryImpl registry;
  private AndroidTouchProcessor androidTouchProcessor;
  private Context context;
  private FlutterView flutterView;
  private FlutterJNI flutterJNI = null;

  @Nullable private TextInputPlugin textInputPlugin;

  private PlatformViewsChannel2 platformViewsChannel;
  private final AccessibilityEventsDelegate accessibilityEventsDelegate;

  private final SparseArray<PlatformView> platformViews;
  private final SparseArray<FlutterMutatorView> platformViewParent;
  private final MotionEventTracker motionEventTracker;

  // Guarded by transactionLock: the raster thread appends to pendingRasterTransactions during a
  // frame and seals the frame's batch into pendingRasterFrames; the platform thread pops one
  // batch per swapTransactions() call.
  private final ArrayList<SurfaceControl.Transaction> pendingRasterTransactions;
  private final ArrayDeque<ArrayList<SurfaceControl.Transaction>> pendingRasterFrames =
      new ArrayDeque<>();
  private final Object transactionLock = new Object();

  // Platform-thread only: populated by swapTransactions(), drained by onEndFrame().
  private final ArrayList<SurfaceControl.Transaction> activeRasterTransactions;

  // Platform-thread only. Clips and overlay visibility share one transaction per frame.
  private SurfaceControl.Transaction pendingPlatformTransaction;
  private SurfaceControl.Transaction activePlatformTransaction;

  private static final class QueuedFrame {
    final ArrayList<Runnable> viewOps = new ArrayList<>();
    @Nullable SurfaceControl.Transaction platformTransaction;
    final ArrayList<SurfaceControl.Transaction> rasterTransactions = new ArrayList<>();
    boolean hasBackdropBlurs = false;
    @Nullable float[] backdropBlurs;
  }

  // Platform-thread only: defers a second frame that arrives before the current Choreographer
  // traversal has drawn the already-staged frame, so at most one frame is consumed per VSync.
  private final ArrayList<Runnable> pendingViewOps = new ArrayList<>();
  private boolean hasPendingBackdropBlurs = false;
  @Nullable private float[] pendingBackdropBlurs;
  private boolean hasActiveBackdropBlurs = false;
  @Nullable private float[] activeBackdropBlurs;
  @Nullable private QueuedFrame queuedFrame;
  private boolean frameStagedForTraversal = false;
  private boolean choreographerCallbackFired = false;
  @Nullable private Handler mainHandler;
  private final Runnable traversalCompleteRunnable =
      () -> {
        if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
          onTraversalComplete();
        }
      };
  private final Choreographer.FrameCallback traversalFrameCallback =
      frameTimeNanos -> {
        choreographerCallbackFired = true;
        if (mainHandler == null) {
          mainHandler = new Handler(Looper.getMainLooper());
        }
        Message msg = Message.obtain(mainHandler, traversalCompleteRunnable);
        msg.setAsynchronous(true);
        mainHandler.sendMessageAtFrontOfQueue(msg);
      };

  // Guarded by overlayLock: createOverlaySurface() may be called from the raster thread while
  // show/hide/destroyOverlaySurface(), commitActiveFrame(), and view attachment run on the UI
  // thread.
  // Lock order: SurfacePool::mutex_ -> overlayLock. Never call into the engine (FlutterJNI) or
  // block on the raster thread while holding overlayLock.
  private final Object overlayLock = new Object();
  @Nullable private Surface overlayerSurface = null;
  @Nullable private SurfaceControl overlaySurfaceControl = null;
  // The carrier SurfaceControl that currently owns overlaySurfaceControl, or null when unparented
  // or parented to the window's root SurfaceControl.
  @Nullable private SurfaceControl overlayCarrierParent = null;
  private boolean overlaySurfaceNeedsReparent = false;
  private boolean overlaySurfaceNeedsVisibilitySync = false;
  @Nullable private Boolean overlaySurfaceVisible = null;

  // Blurs BackdropFilters over platform views via SurfaceFlinger; see BackdropBlurCarrier.
  // Platform-thread only.
  private final BackdropBlurCarrier backdropBlurCarrier;
  private boolean needsBlurSupportReschedule = false;
  // Last FlutterMutatorView displayed in the currently executing frame's
  // composition order, used to avoid redundant bringToFront() layout churn
  // when platform-view z-order has not changed.
  @Nullable private FlutterMutatorView lastDisplayedParentView = null;

  private final HashSet<Integer> viewsWithPendingSurfaceCallback = new HashSet<>();

  public PlatformViewsController2() {
    accessibilityEventsDelegate = new AccessibilityEventsDelegate();
    platformViews = new SparseArray<>();
    platformViewParent = new SparseArray<>();
    pendingRasterTransactions = new ArrayList<>();
    activeRasterTransactions = new ArrayList<>();
    motionEventTracker = MotionEventTracker.getInstance();
    backdropBlurCarrier = createBackdropBlurCarrier(backdropBlurListener);
  }

  private final BackdropBlurCarrier.Listener backdropBlurListener =
      new BackdropBlurCarrier.Listener() {
        @Override
        public void onCarrierSurfaceCreated() {
          if (BackdropBlurCarrier.isSupported()) {
            onBlurCarrierSurfaceCreated();
          }
        }

        @Override
        public void onCarrierSurfaceDestroyed(@Nullable SurfaceControl destroyedSurfaceControl) {
          if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
            reparentOverlayToRootOrDetach(destroyedSurfaceControl);
          }
        }

        @Override
        public void onCrossWindowBlurEnabledChanged(boolean enabled) {
          if (flutterView != null && flutterJNI != null && flutterJNI.isAttached()) {
            flutterJNI.scheduleFrame();
          }
        }
      };

  @VisibleForTesting
  @NonNull
  BackdropBlurCarrier createBackdropBlurCarrier(@NonNull BackdropBlurCarrier.Listener listener) {
    return new BackdropBlurCarrier(listener);
  }

  public void setRegistry(@NonNull PlatformViewRegistry registry) {
    this.registry = (PlatformViewRegistryImpl) registry;
  }

  /** Whether the SurfaceControl swapchain mode is enabled. */
  public void setFlutterJNI(FlutterJNI flutterJNI) {
    this.flutterJNI = flutterJNI;
  }

  @Override
  public boolean usesVirtualDisplay(int id) {
    return false;
  }

  public PlatformView createFlutterPlatformView(@NonNull PlatformViewCreationRequest request) {
    final PlatformViewFactory viewFactory = registry.getFactory(request.viewType);
    if (viewFactory == null) {
      throw new IllegalStateException(
          "Trying to create a platform view of unregistered type: " + request.viewType);
    }

    Object createParams = null;
    if (request.params != null) {
      createParams = viewFactory.getCreateArgsCodec().decodeMessage(request.params);
    }
    final PlatformView platformView = viewFactory.create(context, request.viewId, createParams);

    // Configure the view to match the requested layout direction.
    final View embeddedView = platformView.getView();
    if (embeddedView == null) {
      throw new IllegalStateException(
          "PlatformView#getView() returned null, but an Android view reference was expected.");
    }
    embeddedView.setLayoutDirection(request.direction);
    platformViews.put(request.viewId, platformView);
    maybeInvokeOnFlutterViewAttached(platformView);
    return platformView;
  }

  /**
   * Translates an original touch event to have the same locations as the ones that Flutter
   * calculates (because original + flutter's - original = flutter's).
   *
   * @param originalEvent The saved original input event.
   * @param pointerCoords The coordinates that Flutter thinks the touch is happening at.
   */
  private static void translateMotionEvent(
      MotionEvent originalEvent, PointerCoords[] pointerCoords) {
    if (pointerCoords.length < 1) {
      return;
    }

    float xOffset = pointerCoords[0].x - originalEvent.getX();
    float yOffset = pointerCoords[0].y - originalEvent.getY();

    originalEvent.offsetLocation(xOffset, yOffset);
  }

  @VisibleForTesting
  public MotionEvent toMotionEvent(float density, PlatformViewTouch touch) {
    MotionEventTracker.MotionEventId motionEventId =
        MotionEventTracker.MotionEventId.from(touch.motionEventId);
    MotionEvent trackedEvent = motionEventTracker.pop(motionEventId);

    // Pointer coordinates in the tracked events are global to FlutterView
    // The framework converts them to be local to a widget, given that
    // motion events operate on local coords, we need to replace these in the tracked
    // event with their local counterparts.
    // Compute this early so it can be used as input to translateNonVirtualDisplayMotionEvent.
    PointerCoords[] pointerCoords =
        parsePointerCoordsList(touch.rawPointerCoords, density)
            .toArray(new PointerCoords[touch.pointerCount]);

    if (trackedEvent != null) {
      // We have the original event, deliver it after offsetting as it will pass the verifiable
      // input check.
      translateMotionEvent(trackedEvent, pointerCoords);
      return trackedEvent;
    }
    // We don't have a reference to the original MotionEvent.
    // In this case we manually recreate a MotionEvent to be delivered. This MotionEvent
    // will fail the verifiable input check.
    PointerProperties[] pointerProperties =
        parsePointerPropertiesList(touch.rawPointerPropertiesList)
            .toArray(new PointerProperties[touch.pointerCount]);

    return MotionEvent.obtain(
        touch.downTime.longValue(),
        touch.eventTime.longValue(),
        touch.action,
        touch.pointerCount,
        pointerProperties,
        pointerCoords,
        touch.metaState,
        touch.buttonState,
        touch.xPrecision,
        touch.yPrecision,
        touch.deviceId,
        touch.edgeFlags,
        touch.source,
        touch.flags);
  }

  /**
   * Attaches this platform views controller to its input and output channels.
   *
   * @param context The base context that will be passed to embedded views created by this
   *     controller. This should be the context of the Activity hosting the Flutter application.
   * @param dartExecutor The dart execution context, which is used to set up a system channel.
   */
  public void attach(@Nullable Context context, @NonNull DartExecutor dartExecutor) {
    if (this.context != null) {
      throw new AssertionError(
          "A PlatformViewsController can only be attached to a single output target.\n"
              + "attach was called while the PlatformViewsController was already attached.");
    }
    this.context = context;
    // TODO(gmackall): We should remove this channel once hcpp has been enabled on existing
    //  platform view widgets.
    platformViewsChannel = new PlatformViewsChannel2(dartExecutor);
    platformViewsChannel.setPlatformViewsHandler(channelHandler);
  }

  /**
   * Detaches this platform views controller.
   *
   * <p>This is typically called when a Flutter applications moves to run in the background, or is
   * destroyed. After calling this the platform views controller will no longer listen to it's
   * previous messenger, and will not maintain references to the texture registry, context, and
   * messenger passed to the previous attach call.
   */
  @UiThread
  public void detach() {
    if (platformViewsChannel != null) {
      platformViewsChannel.setPlatformViewsHandler(null);
    }
    destroyOverlaySurface();
    if (BackdropBlurCarrier.isSupported()) {
      backdropBlurCarrier.detachFromView();
    }
    needsBlurSupportReschedule = false;
    lastDisplayedParentView = null;
    platformViewsChannel = null;
    context = null;
  }

  /**
   * Attaches the controller to a {@link FlutterView}.
   *
   * <p>When {@link io.flutter.embedding.android.FlutterFragment} is used, this method is called
   * after the device rotates since the FlutterView is recreated after a rotation.
   */
  public void attachToView(@NonNull FlutterView newFlutterView) {
    if (flutterView != null && flutterView != newFlutterView) {
      if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
        detachOverlayFromCarrier();
      }
      if (BackdropBlurCarrier.isSupported()) {
        backdropBlurCarrier.detachFromView();
      }
      clearAllBackdropBlurs();
      needsBlurSupportReschedule = false;
      lastDisplayedParentView = null;
    }
    flutterView = newFlutterView;
    // If an overlay SurfaceControl already exists (e.g. created on the raster thread before view
    // attachment, or carried across a view swap), mark it for reparenting to the new view's root
    // SurfaceControl and schedule a frame so static UIs flush the reparent promptly.
    boolean scheduleOverlayReparentFrame = false;
    synchronized (overlayLock) {
      if (overlaySurfaceControl != null) {
        overlayCarrierParent = null;
        overlaySurfaceNeedsReparent = true;
        scheduleOverlayReparentFrame = true;
      }
    }
    if (scheduleOverlayReparentFrame && flutterJNI != null && flutterJNI.isAttached()) {
      flutterJNI.scheduleFrame();
    }
    // Add wrapper for platform views that are composed at the view hierarchy level.
    for (int index = 0; index < platformViewParent.size(); index++) {
      final FlutterMutatorView view = platformViewParent.valueAt(index);
      flutterView.addView(view);
    }
    // Notify platform views that they are now attached to a FlutterView.
    for (int index = 0; index < platformViews.size(); index++) {
      final PlatformView view = platformViews.valueAt(index);
      view.onFlutterViewAttached(flutterView);
    }
  }

  /**
   * Detaches the controller from {@link FlutterView}.
   *
   * <p>When {@link io.flutter.embedding.android.FlutterFragment} is used, this method is called
   * when the device rotates since the FlutterView is detached from the fragment. The next time the
   * fragment needs to be displayed, a new Flutter view is created, so attachToView is called again.
   */
  public void detachFromView() {
    // Remove wrapper for platform views that are composed at the view hierarchy level.
    for (int index = 0; index < platformViewParent.size(); index++) {
      final FlutterMutatorView view = platformViewParent.valueAt(index);
      flutterView.removeView(view);
    }

    destroyOverlaySurface();
    if (BackdropBlurCarrier.isSupported()) {
      backdropBlurCarrier.detachFromView();
    }
    flutterView = null;
    needsBlurSupportReschedule = false;

    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      dropTransactions();
    }

    // Notify that the platform view have been detached from FlutterView.
    for (int index = 0; index < platformViews.size(); index++) {
      final PlatformView view = platformViews.valueAt(index);
      view.onFlutterViewDetached();
    }
  }

  private void maybeInvokeOnFlutterViewAttached(PlatformView view) {
    if (flutterView == null) {
      Log.i(TAG, "null flutterView");
      // There is currently no FlutterView that we are attached to.
      return;
    }
    view.onFlutterViewAttached(flutterView);
  }

  @Override
  public void attachAccessibilityBridge(@NonNull AccessibilityBridge accessibilityBridge) {
    accessibilityEventsDelegate.setAccessibilityBridge(accessibilityBridge);
  }

  @Override
  public void detachAccessibilityBridge() {
    accessibilityEventsDelegate.setAccessibilityBridge(null);
  }

  /**
   * Attaches this controller to a text input plugin.
   *
   * <p>While a text input plugin is available, the platform views controller interacts with it to
   * facilitate delegation of text input connections to platform views.
   *
   * <p>A platform views controller should be attached to a text input plugin whenever it is
   * possible for the Flutter framework to receive text input.
   */
  public void attachTextInputPlugin(@NonNull TextInputPlugin textInputPlugin) {
    this.textInputPlugin = textInputPlugin;
  }

  /** Detaches this controller from the currently attached text input plugin. */
  public void detachTextInputPlugin() {
    textInputPlugin = null;
  }

  public PlatformViewRegistry getRegistry() {
    return registry;
  }

  /**
   * Invoked when the {@link io.flutter.embedding.engine.FlutterEngine} that owns this {@link
   * PlatformViewsController} detaches from JNI.
   */
  public void onDetachedFromJNI() {
    disposeAllViews();
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      detachOverlayFromCarrier();
    }
    if (BackdropBlurCarrier.isSupported()) {
      backdropBlurCarrier.detachFromView();
    }
    clearAllBackdropBlurs();
    needsBlurSupportReschedule = false;
  }

  public void onPreEngineRestart() {
    disposeAllViews();
    needsBlurSupportReschedule = false;
  }

  @Override
  @Nullable
  public View getPlatformViewById(int viewId) {
    final PlatformView platformView = platformViews.get(viewId);
    if (platformView == null) {
      return null;
    }
    return platformView.getView();
  }

  private void lockInputConnection(@NonNull VirtualDisplayController controller) {
    if (textInputPlugin == null) {
      return;
    }
    textInputPlugin.lockPlatformViewInputConnection();
    controller.onInputConnectionLocked();
  }

  private void unlockInputConnection(@NonNull VirtualDisplayController controller) {
    if (textInputPlugin == null) {
      return;
    }
    textInputPlugin.unlockPlatformViewInputConnection();
    controller.onInputConnectionUnlocked();
  }

  private static boolean validateDirection(int direction) {
    return direction == View.LAYOUT_DIRECTION_LTR || direction == View.LAYOUT_DIRECTION_RTL;
  }

  @SuppressWarnings("unchecked")
  private static List<PointerProperties> parsePointerPropertiesList(Object rawPropertiesList) {
    List<Object> rawProperties = (List<Object>) rawPropertiesList;
    List<PointerProperties> pointerProperties = new ArrayList<>();
    for (Object o : rawProperties) {
      pointerProperties.add(parsePointerProperties(o));
    }
    return pointerProperties;
  }

  @SuppressWarnings("unchecked")
  private static PointerProperties parsePointerProperties(Object rawProperties) {
    List<Object> propertiesList = (List<Object>) rawProperties;
    PointerProperties properties = new MotionEvent.PointerProperties();
    properties.id = (int) propertiesList.get(0);
    properties.toolType = (int) propertiesList.get(1);
    return properties;
  }

  @SuppressWarnings("unchecked")
  private static List<PointerCoords> parsePointerCoordsList(Object rawCoordsList, float density) {
    List<Object> rawCoords = (List<Object>) rawCoordsList;
    List<PointerCoords> pointerCoords = new ArrayList<>();
    for (Object o : rawCoords) {
      pointerCoords.add(parsePointerCoords(o, density));
    }
    return pointerCoords;
  }

  @SuppressWarnings("unchecked")
  private static PointerCoords parsePointerCoords(Object rawCoords, float density) {
    List<Object> coordsList = (List<Object>) rawCoords;
    PointerCoords coords = new MotionEvent.PointerCoords();
    coords.orientation = (float) (double) coordsList.get(0);
    coords.pressure = (float) (double) coordsList.get(1);
    coords.size = (float) (double) coordsList.get(2);
    coords.toolMajor = (float) ((double) coordsList.get(3) * density);
    coords.toolMinor = (float) ((double) coordsList.get(4) * density);
    coords.touchMajor = (float) ((double) coordsList.get(5) * density);
    coords.touchMinor = (float) ((double) coordsList.get(6) * density);
    coords.x = (float) ((double) coordsList.get(7) * density);
    coords.y = (float) ((double) coordsList.get(8) * density);
    return coords;
  }

  private float getDisplayDensity() {
    return context.getResources().getDisplayMetrics().density;
  }

  private int toPhysicalPixels(double logicalPixels) {
    return (int) Math.round(logicalPixels * getDisplayDensity());
  }

  private int toLogicalPixels(double physicalPixels, float displayDensity) {
    return (int) Math.round(physicalPixels / displayDensity);
  }

  private int toLogicalPixels(double physicalPixels) {
    return toLogicalPixels(physicalPixels, getDisplayDensity());
  }

  private void disposeAllViews() {
    while (platformViews.size() > 0) {
      final int viewId = platformViews.keyAt(0);
      // Dispose deletes the entry from platformViews and clears associated resources.
      channelHandler.dispose(viewId);
    }
    lastDisplayedParentView = null;
  }

  /**
   * Disposes a single
   *
   * @param viewId the PlatformView ID.
   */
  @VisibleForTesting
  public void disposePlatformView(int viewId) {
    channelHandler.dispose(viewId);
  }

  @VisibleForTesting
  FlutterMutatorView getPlatformViewParent(int viewId) {
    return platformViewParent.get(viewId);
  }

  /**
   * Initializes a platform view and adds it to the view hierarchy.
   *
   * @param viewId The view ID. This member is not intended for public use, and is only visible for
   *     testing.
   */
  @VisibleForTesting
  boolean initializePlatformViewIfNeeded(int viewId) {
    final PlatformView platformView = platformViews.get(viewId);
    if (platformView == null) {
      return false;
    }
    if (platformViewParent.get(viewId) != null) {
      return true;
    }
    final View embeddedView = platformView.getView();
    if (embeddedView == null) {
      throw new IllegalStateException(
          "PlatformView#getView() returned null, but an Android view reference was expected.");
    }
    if (embeddedView.getParent() != null) {
      throw new IllegalStateException(
          "The Android view returned from PlatformView#getView() was already added to a parent"
              + " view.");
    }
    final FlutterMutatorView parentView =
        new FlutterMutatorView(
            context, context.getResources().getDisplayMetrics().density, androidTouchProcessor);

    parentView.setOnDescendantFocusChangeListener(
        (view, hasFocus) -> {
          if (hasFocus) {
            platformViewsChannel.invokeViewFocused(viewId);
          } else if (textInputPlugin != null) {
            textInputPlugin.clearPlatformViewClient(viewId);
          }
        });

    platformViewParent.put(viewId, parentView);

    // Accessibility in the embedded view is initially disabled because if a Flutter app disabled
    // accessibility in the first frame, the embedding won't receive an update to disable
    // accessibility since the embedding never received an update to enable it.
    // The AccessibilityBridge keeps track of the accessibility nodes, and handles the deltas when
    // the framework sends a new a11y tree to the embedding.
    // To prevent races, the framework populate the SemanticsNode after the platform view has been
    // created.
    embeddedView.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);

    parentView.addView(embeddedView);
    flutterView.addView(parentView);
    return true;
  }

  public void attachToFlutterRenderer(@NonNull FlutterRenderer flutterRenderer) {
    androidTouchProcessor = new AndroidTouchProcessor(flutterRenderer, /*trackMotionEvents=*/ true);
  }

  /**
   * Called when a platform view id displayed in the current frame.
   *
   * @param viewId The ID of the platform view.
   * @param x The left position relative to {@code FlutterView}.
   * @param y The top position relative to {@code FlutterView}.
   * @param width The width of the platform view.
   * @param height The height of the platform view.
   * @param viewWidth The original width of the platform view before applying the mutator stack.
   * @param viewHeight The original height of the platform view before applying the mutator stack.
   * @param mutatorsStack The mutator stack. This member is not intended for public use, and is only
   *     visible for testing.
   */
  @RequiresApi(API_LEVELS.API_34)
  public void onDisplayPlatformView(
      int viewId,
      int x,
      int y,
      int width,
      int height,
      int viewWidth,
      int viewHeight,
      @NonNull FlutterMutatorsStack mutatorsStack) {
    flushCompletedTraversalIfNeeded();
    if (frameStagedForTraversal) {
      pendingViewOps.add(
          () ->
              applyDisplayPlatformView(
                  viewId, x, y, width, height, viewWidth, viewHeight, mutatorsStack));
      return;
    }
    applyDisplayPlatformView(viewId, x, y, width, height, viewWidth, viewHeight, mutatorsStack);
  }

  @RequiresApi(API_LEVELS.API_34)
  private void applyDisplayPlatformView(
      int viewId,
      int x,
      int y,
      int width,
      int height,
      int viewWidth,
      int viewHeight,
      @NonNull FlutterMutatorsStack mutatorsStack) {
    if (!initializePlatformViewIfNeeded(viewId)) {
      return;
    }

    final FlutterMutatorView parentView = platformViewParent.get(viewId);
    parentView.readyToDisplay(mutatorsStack, x, y, width, height);
    if (parentView.getVisibility() != View.VISIBLE) {
      parentView.setVisibility(View.VISIBLE);
    }
    if (flutterView != null && lastDisplayedParentView != null) {
      if (lastDisplayedParentView != parentView) {
        final int prevIndex = flutterView.indexOfChild(lastDisplayedParentView);
        final int currIndex = flutterView.indexOfChild(parentView);
        if (prevIndex >= 0 && currIndex >= 0 && currIndex <= prevIndex) {
          parentView.bringToFront();
        }
      }
    } else if (flutterView == null) {
      parentView.bringToFront();
    }
    lastDisplayedParentView = parentView;

    final View view = platformViews.get(viewId).getView();
    if (view != null) {
      final int gravity = Gravity.LEFT | Gravity.TOP;
      final ViewGroup.LayoutParams currentParams = view.getLayoutParams();
      if (!(currentParams instanceof FrameLayout.LayoutParams)
          || currentParams.width != viewWidth
          || currentParams.height != viewHeight
          || ((FrameLayout.LayoutParams) currentParams).gravity != gravity) {
        view.setLayoutParams(new FrameLayout.LayoutParams(viewWidth, viewHeight, gravity));
      }
      if (parentView.indexOfChild(view) != parentView.getChildCount() - 1) {
        view.bringToFront();
      }
      if (view instanceof SurfaceView) {
        maybeApplyClipToSurfaceView((SurfaceView) view, x, y, width, height, mutatorsStack, viewId);
      }
    }
  }

  @RequiresApi(API_LEVELS.API_34)
  private void maybeApplyClipToSurfaceView(
      SurfaceView surfaceView,
      int x,
      int y,
      int width,
      int height,
      FlutterMutatorsStack mutatorsStack,
      int viewId) {
    // 1. CALCULATE THE FINAL RECT (RECT, RRECT, PATH, TRANSFORM)
    // We start with the view's final on-screen bounds.
    RectF screenRectF = new RectF(x, y, x + width, y + height);
    Rect screenRect = new Rect();
    screenRectF.roundOut(screenRect);

    List<Path> clippingPaths = mutatorsStack.getFinalClippingPaths();

    if (clippingPaths != null && !clippingPaths.isEmpty()) {
      RectF pathBounds = new RectF();
      for (Path path : clippingPaths) {
        // Compute the axis-aligned bounding box of the path.
        path.computeBounds(pathBounds, true);

        // Round out to ensure we cover the pixels (ceil/floor logic).
        Rect pathRectInt = new Rect();
        pathBounds.roundOut(pathRectInt);

        // Intersect the current visible area with this clip.
        // If the path is a complex shape (star, rounded rect), this
        // constrains the surface to the bounding box of that shape.
        boolean anyIntersection = screenRect.intersect(pathRectInt);
        if (!anyIntersection) {
          screenRect.setEmpty();
          break;
        }
      }
    }

    // 2. CONVERT TO LOCAL SURFACE COORDINATES
    // SurfaceControl.setCrop expects coordinates relative to the Surface (0,0).
    // We shift the calculated screen-space rect by the view's origin (-x, -y).
    screenRect.offset(-x, -y);
    if (screenRect.width() < 0 || screenRect.height() < 0) {
      screenRect.setEmpty();
    }

    // 3. APPLY EITHER IN TIME, OR AS A CALLBACK
    // If the widget tree recently changed, the SurfaceControl will likely be null.
    // So apply via a SurfaceHolder.Callback(). Otherwise, apply via standard
    // transaction apis.
    float opacity = mutatorsStack.getFinalOpacity();
    SurfaceControl sc = surfaceView.getSurfaceControl();
    if (sc == null) {
      if (viewsWithPendingSurfaceCallback.contains(viewId)) {
        return;
      }
      viewsWithPendingSurfaceCallback.add(viewId);
      SurfaceHolder.Callback cb =
          createSurfaceClipCallback(surfaceView, opacity, screenRect, viewId);
      surfaceView.getHolder().addCallback(cb);
      return;
    }
    if (!sc.isValid()) {
      Log.i(
          TAG,
          "Skipping applying clip to SurfaceView: "
              + surfaceView.getId()
              + " because it has an invalid SurfaceControl.");
      return;
    }
    SurfaceControl.Transaction tx =
        platformTransaction().setAlpha(sc, opacity).setCrop(sc, screenRect);
  }

  @RequiresApi(API_LEVELS.API_34)
  private SurfaceHolder.Callback createSurfaceClipCallback(
      @NonNull final SurfaceView surfaceView,
      final float opacity,
      @NonNull final Rect screenRect,
      final int viewId) {
    return new SurfaceHolder.Callback() {
      @Override
      public void surfaceCreated(@NonNull SurfaceHolder holder) {
        SurfaceControl surfaceControl = surfaceView.getSurfaceControl();
        if (surfaceControl != null && surfaceControl.isValid()) {
          SurfaceControl.Transaction tx =
              platformTransaction()
                  .setAlpha(surfaceControl, opacity)
                  .setCrop(surfaceControl, screenRect);
        } else {
          Log.i(
              TAG,
              "Failed to apply clipping to SurfaceView: "
                  + surfaceView.getId()
                  + " - the SurfaceControl was null or invalid during surfaceCreated callback.");
        }
        // Because this transaction is created outside of the frame timing, we can't
        // guarantee there is another frame coming (if, say, the app has a static
        // layout). So we schedule one to ensure the crop is rendered properly.
        // See https://github.com/flutter/flutter/issues/175546.
        flutterJNI.scheduleFrame();
        viewsWithPendingSurfaceCallback.remove(viewId);
        surfaceView.getHolder().removeCallback(this);
      }

      @Override
      public void surfaceChanged(
          @NonNull SurfaceHolder holder, int format, int width, int height) {}

      @Override
      public void surfaceDestroyed(@NonNull SurfaceHolder holder) {
        viewsWithPendingSurfaceCallback.remove(viewId);
        surfaceView.getHolder().removeCallback(this);
      }
    };
  }

  public void hidePlatformView(int viewId) {
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      flushCompletedTraversalIfNeeded();
    }
    if (frameStagedForTraversal) {
      pendingViewOps.add(() -> applyHidePlatformView(viewId));
      return;
    }
    applyHidePlatformView(viewId);
  }

  private void applyHidePlatformView(int viewId) {
    if (!initializePlatformViewIfNeeded(viewId)) {
      return;
    }

    final FlutterMutatorView parentView = platformViewParent.get(viewId);
    if (parentView.getVisibility() != View.GONE) {
      parentView.setVisibility(View.GONE);
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  public void onEndFrame() {
    flushCompletedTraversalIfNeeded();
    if (frameStagedForTraversal) {
      if (queuedFrame == null) {
        queuedFrame = new QueuedFrame();
      }
      queuedFrame.viewOps.addAll(pendingViewOps);
      queuedFrame.viewOps.add(() -> lastDisplayedParentView = null);
      pendingViewOps.clear();
      if (activePlatformTransaction != null) {
        if (queuedFrame.platformTransaction == null) {
          queuedFrame.platformTransaction = activePlatformTransaction;
        } else {
          queuedFrame.platformTransaction =
              queuedFrame.platformTransaction.merge(activePlatformTransaction);
          activePlatformTransaction.close();
        }
        activePlatformTransaction = null;
      }
      queuedFrame.rasterTransactions.addAll(activeRasterTransactions);
      activeRasterTransactions.clear();
      if (hasPendingBackdropBlurs) {
        queuedFrame.hasBackdropBlurs = true;
        queuedFrame.backdropBlurs = pendingBackdropBlurs;
        hasPendingBackdropBlurs = false;
        pendingBackdropBlurs = null;
      }
      flushBlurSupportRescheduleIfNeeded();
      return;
    }

    commitActiveFrame();
    flushBlurSupportRescheduleIfNeeded();
  }

  @UiThread
  private void flushBlurSupportRescheduleIfNeeded() {
    if (!needsBlurSupportReschedule) {
      return;
    }
    needsBlurSupportReschedule = false;
    if (flutterView != null && flutterJNI != null && flutterJNI.isAttached()) {
      flutterJNI.scheduleFrame();
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void commitActiveFrame() {
    lastDisplayedParentView = null;
    final SurfaceControl.Transaction platformTx = activePlatformTransaction;
    activePlatformTransaction = null;

    // Use a fresh destination so cleanup cannot close a raster input still in native use.
    // Bypass newTransaction(), which tests may override to return an existing input.
    SurfaceControl.Transaction tx = new SurfaceControl.Transaction();
    if (platformTx != null) {
      tx = tx.merge(platformTx);
      platformTx.close();
    }
    for (SurfaceControl.Transaction rasterTx : activeRasterTransactions) {
      tx = tx.merge(rasterTx);
    }
    activeRasterTransactions.clear();

    final boolean commitHasBackdropBlurs = hasActiveBackdropBlurs;
    final float[] commitBackdropBlurs = activeBackdropBlurs;
    hasActiveBackdropBlurs = false;
    activeBackdropBlurs = null;

    // The view or its window may detach before this posted frame runs.
    final AttachedSurfaceControl rootSurfaceControl =
        flutterView == null ? null : flutterView.getRootSurfaceControl();
    if (rootSurfaceControl == null) {
      if (BackdropBlurCarrier.isSupported() && commitHasBackdropBlurs) {
        if (flutterView != null) {
          backdropBlurCarrier.prepareSanitizedBlurs(flutterView, commitBackdropBlurs);
          if (backdropBlurCarrier.hasCarrier()) {
            backdropBlurCarrier.syncBlurRegions(/*overlayParentedToCarrier=*/ false);
          }
        } else {
          backdropBlurCarrier.clearBlurRegions();
        }
      }
      if (platformTx != null) {
        synchronized (overlayLock) {
          if (overlaySurfaceControl != null && overlaySurfaceVisible != null) {
            overlaySurfaceNeedsVisibilitySync = true;
          }
        }
      }
      // Release the unapplied transaction and its owned fence FDs.
      tx.close();
      return;
    }

    if (BackdropBlurCarrier.isSupported() && commitHasBackdropBlurs) {
      backdropBlurCarrier.prepareSanitizedBlurs(flutterView, commitBackdropBlurs);
    }
    final SurfaceControl carrierSc =
        BackdropBlurCarrier.isSupported() ? backdropBlurCarrier.getValidSurfaceControl() : null;

    boolean overlayReadyOnCarrier = false;
    boolean movedOverlayToCarrier = false;
    SurfaceControl movedOverlaySc = null;
    SurfaceControl previousCarrierParent = null;
    synchronized (overlayLock) {
      if (overlaySurfaceControl != null) {
        if (carrierSc != null) {
          if (overlayCarrierParent != carrierSc || overlaySurfaceNeedsReparent) {
            previousCarrierParent = overlayCarrierParent;
            movedOverlaySc = overlaySurfaceControl;
            tx.reparent(overlaySurfaceControl, carrierSc)
                .setLayer(overlaySurfaceControl, BackdropBlurCarrier.OVERLAY_LAYER_Z);
            overlayCarrierParent = carrierSc;
            overlaySurfaceNeedsReparent = false;
            movedOverlayToCarrier = true;
          }
          overlayReadyOnCarrier = true;
        } else {
          if (overlayCarrierParent != null) {
            overlayCarrierParent = null;
            overlaySurfaceNeedsReparent = true;
          }
          tx = reparentOverlaySurfaceIfNeeded(tx, rootSurfaceControl);
        }
        if (overlaySurfaceNeedsVisibilitySync && overlaySurfaceVisible != null) {
          tx.setVisibility(overlaySurfaceControl, overlaySurfaceVisible);
          overlaySurfaceNeedsVisibilitySync = false;
        }
      }
    }

    flutterView.invalidate();
    final boolean applied = rootSurfaceControl.applyTransactionOnDraw(tx);
    tx.close();
    if (movedOverlayToCarrier && !applied) {
      synchronized (overlayLock) {
        if (overlaySurfaceControl == movedOverlaySc) {
          overlayCarrierParent = previousCarrierParent;
          overlaySurfaceNeedsReparent = true;
        }
      }
      overlayReadyOnCarrier = false;
    }
    if (BackdropBlurCarrier.isSupported() && backdropBlurCarrier.hasCarrier()) {
      backdropBlurCarrier.syncBlurRegions(overlayReadyOnCarrier);
    }
    if (movedOverlayToCarrier
        && !applied
        && backdropBlurCarrier.hasDesiredBlurs()
        && flutterJNI != null
        && flutterJNI.isAttached()) {
      flutterJNI.scheduleFrame();
    }
    // Defer the next frame until this Choreographer traversal finishes so its View mutations do
    // not overwrite this frame's layout before draw. If the traversal skips drawing (e.g. a
    // pre-draw listener cancels draw), the next commit merges into ViewRootImpl's still-pending
    // transaction (falling back to mailbox replacement).
    if (shouldDeferUntilNextTraversal()) {
      frameStagedForTraversal = true;
      choreographerCallbackFired = false;
      Choreographer.getInstance().postFrameCallback(traversalFrameCallback);
    }
  }

  @VisibleForTesting
  boolean shouldDeferUntilNextTraversal() {
    return flutterView != null && flutterView.isAttachedToWindow();
  }

  /**
   * Flushes a completed Choreographer traversal if the native ALooper callback for the next frame
   * runs inside {@code MessageQueue.nativePollOnce()} before the Java handler message posted by
   * {@link #traversalFrameCallback} is dispatched.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void flushCompletedTraversalIfNeeded() {
    if (frameStagedForTraversal && choreographerCallbackFired) {
      onTraversalComplete();
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void onTraversalComplete() {
    frameStagedForTraversal = false;
    choreographerCallbackFired = false;
    if (mainHandler != null) {
      mainHandler.removeCallbacks(traversalCompleteRunnable);
    }
    if (queuedFrame == null) {
      return;
    }
    final QueuedFrame next = queuedFrame;
    queuedFrame = null;

    final SurfaceControl.Transaction savedPendingPlatformTx = pendingPlatformTransaction;
    pendingPlatformTransaction = next.platformTransaction;

    for (Runnable op : next.viewOps) {
      op.run();
    }

    activePlatformTransaction = pendingPlatformTransaction;
    pendingPlatformTransaction = savedPendingPlatformTx;
    activeRasterTransactions.addAll(next.rasterTransactions);
    hasActiveBackdropBlurs = next.hasBackdropBlurs;
    activeBackdropBlurs = next.backdropBlurs;

    commitActiveFrame();
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  public void swapTransactions() {
    flushCompletedTraversalIfNeeded();
    // Do not close discarded raster inputs; native producers may still use them.
    activeRasterTransactions.clear();
    synchronized (transactionLock) {
      final ArrayList<SurfaceControl.Transaction> frameTransactions =
          pendingRasterFrames.pollFirst();
      if (frameTransactions != null) {
        activeRasterTransactions.addAll(frameTransactions);
      }
    }

    if (activePlatformTransaction != null) {
      // Discard a platform transaction whose onEndFrame() never ran.
      activePlatformTransaction.close();
      lastDisplayedParentView = null;
      synchronized (overlayLock) {
        if (overlaySurfaceControl != null && overlaySurfaceVisible != null) {
          overlaySurfaceNeedsVisibilitySync = true;
        }
      }
    }
    activePlatformTransaction = pendingPlatformTransaction;
    pendingPlatformTransaction = null;
  }

  /**
   * Discards the transaction state of the view that just detached.
   *
   * <p>Platform transactions are closed here: they only touch SurfaceControls that this detach
   * invalidates, including the overlay that {@link #destroyOverlaySurface()} just released, and
   * nothing outside the platform thread references them. Raster transactions are dropped without
   * closing them, because their native producers may still be writing into them.
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void dropTransactions() {
    frameStagedForTraversal = false;
    choreographerCallbackFired = false;
    pendingViewOps.clear();
    lastDisplayedParentView = null;
    clearAllBackdropBlurs();
    Choreographer.getInstance().removeFrameCallback(traversalFrameCallback);
    if (mainHandler != null) {
      mainHandler.removeCallbacks(traversalCompleteRunnable);
    }
    if (queuedFrame != null) {
      if (queuedFrame.platformTransaction != null) {
        queuedFrame.platformTransaction.close();
      }
      queuedFrame = null;
    }
    activeRasterTransactions.clear();
    synchronized (transactionLock) {
      // If platform tasks posted before detach run swapTransactions() after an immediate
      // re-attach seals new frames, batches can shift by one until those stale tasks drain.
      pendingRasterFrames.clear();
      pendingRasterTransactions.clear();
    }

    if (activePlatformTransaction != null) {
      activePlatformTransaction.close();
      activePlatformTransaction = null;
    }
    if (pendingPlatformTransaction != null) {
      pendingPlatformTransaction.close();
      pendingPlatformTransaction = null;
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private SurfaceControl.Transaction platformTransaction() {
    if (pendingPlatformTransaction == null) {
      pendingPlatformTransaction = newTransaction();
    }
    return pendingPlatformTransaction;
  }

  /**
   * Allocates a transaction for the raster thread without making it visible to the platform thread.
   *
   * <p>The native caller continues to write into the transaction after this returns (setting the
   * buffer and the completion callback). Publishing it here would let {@link #swapTransactions()}
   * and {@link #onEndFrame()} merge and close it while those writes are in flight. The caller must
   * call {@link #publishTransaction} once it is done writing.
   *
   * <p>This is only called when HCPP is active, which is gated on API 34+ in the engine (both
   * {@code kMinAPILevelHCPP} and the AHB swapchain's {@code CreateTransactionCB} require API 34+,
   * where {@code ASurfaceTransaction_fromJava} was introduced).
   */
  // Called from the raster thread through FlutterJNI.
  @RequiresApi(API_LEVELS.API_34)
  public SurfaceControl.Transaction createUnpublishedTransaction() {
    return newTransaction();
  }

  /**
   * Publishes a transaction returned by {@link #createUnpublishedTransaction()} now that the caller
   * has finished writing into it.
   *
   * <p>Like {@link #createUnpublishedTransaction()}, this is only reachable on API 34+ because HCPP
   * and the native transaction callback are gated on API 34+.
   */
  // Called from the raster thread through FlutterJNI.
  @RequiresApi(API_LEVELS.API_34)
  public void publishTransaction(SurfaceControl.Transaction tx) {
    if (tx == null) {
      return;
    }
    synchronized (transactionLock) {
      pendingRasterTransactions.add(tx);
    }
  }

  /**
   * Seals the transactions published through {@link #publishTransaction} during the current raster
   * frame into a single batch for the next {@link #swapTransactions()} call.
   *
   * <p>The raster thread may begin or complete the next frame before the platform thread runs the
   * task posted by {@code SubmitFlutterView}. Queuing one batch per raster frame keeps {@link
   * #swapTransactions()} from draining transactions that belong to a later frame.
   */
  // Called from the raster thread through FlutterJNI.
  @RequiresApi(API_LEVELS.API_34)
  public void sealFrameTransactions() {
    synchronized (transactionLock) {
      pendingRasterFrames.addLast(new ArrayList<>(pendingRasterTransactions));
      pendingRasterTransactions.clear();
    }
  }

  /** Allocates a transaction so tests can spy on the instance retained by the controller. */
  @VisibleForTesting
  @RequiresApi(API_LEVELS.API_34)
  SurfaceControl.Transaction newTransaction() {
    return new SurfaceControl.Transaction();
  }

  // Called from the raster thread (or UI thread) through FlutterJNI.
  @RequiresApi(API_LEVELS.API_34)
  public FlutterOverlaySurface createOverlaySurface(int width, int height) {
    synchronized (overlayLock) {
      if (overlayerSurface == null) {
        final SurfaceControl.Builder surfaceControlBuilder = new SurfaceControl.Builder();
        surfaceControlBuilder.setBufferSize(Math.max(1, width), Math.max(1, height));
        surfaceControlBuilder.setFormat(PixelFormat.RGBA_8888);
        surfaceControlBuilder.setName("Flutter Overlay Surface");
        surfaceControlBuilder.setOpaque(false);
        surfaceControlBuilder.setHidden(false);
        final SurfaceControl surfaceControl = surfaceControlBuilder.build();
        try {
          overlayerSurface = new Surface(surfaceControl);
        } catch (RuntimeException | Error e) {
          surfaceControl.release();
          throw e;
        }
        overlaySurfaceControl = surfaceControl;
        overlaySurfaceNeedsReparent = true;
      }

      return new FlutterOverlaySurface(0, overlayerSurface);
    }
  }

  public void destroyOverlaySurface() {
    final Surface surfaceToRelease;
    final SurfaceControl surfaceControlToRelease;
    synchronized (overlayLock) {
      surfaceToRelease = overlayerSurface;
      surfaceControlToRelease = overlaySurfaceControl;
      overlayerSurface = null;
      overlaySurfaceControl = null;
      overlayCarrierParent = null;
      overlaySurfaceNeedsReparent = false;
      overlaySurfaceNeedsVisibilitySync = false;
      overlaySurfaceVisible = null;
    }
    if (BackdropBlurCarrier.isSupported()) {
      backdropBlurCarrier.clearBlurRegions();
    }
    clearAllBackdropBlurs();
    needsBlurSupportReschedule = false;
    if (surfaceToRelease != null) {
      surfaceToRelease.release();
    }
    if (surfaceControlToRelease != null && Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      releaseOverlaySurfaceControl(surfaceControlToRelease);
    }
  }

  @RequiresApi(API_LEVELS.API_34)
  private void releaseOverlaySurfaceControl(@NonNull SurfaceControl surfaceControl) {
    final AttachedSurfaceControl rootSurfaceControl =
        flutterView == null ? null : flutterView.getRootSurfaceControl();
    if (rootSurfaceControl != null) {
      // Enqueue the unparent on ViewRootImpl's pending draw transaction so it stays ordered after
      // any not-yet-drawn reparent submitted via applyTransactionOnDraw().
      try (SurfaceControl.Transaction drawTx = new SurfaceControl.Transaction()) {
        if (rootSurfaceControl.applyTransactionOnDraw(drawTx.reparent(surfaceControl, null))) {
          flutterView.invalidate();
        }
      }
    }
    // Also apply an immediate unparent so an already-parented overlay is detached promptly even
    // when no further draw traversal runs (e.g. while stopped or detaching).
    try (SurfaceControl.Transaction immediateTx = new SurfaceControl.Transaction()) {
      immediateTx.reparent(surfaceControl, null).apply();
    }
    surfaceControl.release();
  }

  @RequiresApi(API_LEVELS.API_34)
  public void showOverlaySurface() {
    flushCompletedTraversalIfNeeded();
    if (frameStagedForTraversal) {
      pendingViewOps.add(this::applyShowOverlaySurface);
      return;
    }
    applyShowOverlaySurface();
  }

  @RequiresApi(API_LEVELS.API_34)
  private void applyShowOverlaySurface() {
    synchronized (overlayLock) {
      if (overlaySurfaceControl == null) {
        return;
      }
      overlaySurfaceVisible = Boolean.TRUE;
      overlaySurfaceNeedsVisibilitySync = false;
      SurfaceControl.Transaction tx = platformTransaction();
      tx.setVisibility(overlaySurfaceControl, /*visible=*/ true);
    }
  }

  // Must be called while holding overlayLock.
  @RequiresApi(API_LEVELS.API_34)
  @NonNull
  private SurfaceControl.Transaction reparentOverlaySurfaceIfNeeded(
      @NonNull SurfaceControl.Transaction tx, @NonNull AttachedSurfaceControl rootSurfaceControl) {
    if (!overlaySurfaceNeedsReparent || overlaySurfaceControl == null) {
      return tx;
    }
    try (SurfaceControl.Transaction reparentTx =
        rootSurfaceControl.buildReparentTransaction(overlaySurfaceControl)) {
      if (reparentTx != null) {
        reparentTx.setLayer(overlaySurfaceControl, BackdropBlurCarrier.OVERLAY_LAYER_Z);
        tx = tx.merge(reparentTx);
        overlaySurfaceNeedsReparent = false;
      }
    }
    return tx;
  }

  @RequiresApi(API_LEVELS.API_34)
  public void hideOverlaySurface() {
    flushCompletedTraversalIfNeeded();
    if (frameStagedForTraversal) {
      pendingViewOps.add(this::applyHideOverlaySurface);
      return;
    }
    applyHideOverlaySurface();
  }

  @RequiresApi(API_LEVELS.API_34)
  private void applyHideOverlaySurface() {
    synchronized (overlayLock) {
      if (overlaySurfaceControl == null) {
        return;
      }
      overlaySurfaceVisible = Boolean.FALSE;
      overlaySurfaceNeedsVisibilitySync = false;
      SurfaceControl.Transaction tx = platformTransaction();
      tx.setVisibility(overlaySurfaceControl, /*visible=*/ false);
    }
  }

  /**
   * Queues this frame's {@code BackdropFilter} blurs that cover platform views. Each blur is 14
   * floats in physical pixels (see {@link BackdropBlurCarrier#BLUR_FIELDS}). Participates in
   * per-traversal frame staging so a subsequent frame's blurs never overwrite an already-staged
   * frame, and returns whether native blur is currently available on this device.
   *
   * @param expectedSupported whether the engine sliced this frame assuming native blur is enabled
   *     (used to schedule a redraw when the actual state disagrees, without mirroring engine state
   *     in Java).
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  public boolean onBackdropBlurs(@NonNull float[] blurs, boolean expectedSupported) {
    flushCompletedTraversalIfNeeded();
    if (!BackdropBlurCarrier.isSupported()) {
      return false;
    }
    final float[] sanitized = backdropBlurCarrier.sanitizeBlurs(blurs);
    final boolean hasValidBlurs = sanitized != null && sanitized.length > 0;
    boolean supported;
    if (flutterView == null || flutterView.getContext() == null) {
      supported = false;
    } else {
      if (hasValidBlurs) {
        backdropBlurCarrier.ensureListenerAttached(flutterView);
      }
      supported =
          backdropBlurCarrier.isNativeBlurAvailable(flutterView, /*logIfDisabled=*/ hasValidBlurs);
      if (!hasValidBlurs && !expectedSupported && !supported) {
        // Attach the cross-window blur listener on probe frames while disabled so re-enabling
        // cross-window blur wakes a static screen even after detach/reattach.
        backdropBlurCarrier.ensureListenerAttached(flutterView);
        supported =
            backdropBlurCarrier.isNativeBlurAvailable(flutterView, /*logIfDisabled=*/ false);
      }
    }
    if (frameStagedForTraversal) {
      hasPendingBackdropBlurs = true;
      pendingBackdropBlurs = sanitized;
    } else {
      hasActiveBackdropBlurs = true;
      activeBackdropBlurs = sanitized;
    }
    if ((hasValidBlurs && !supported) || (supported && !expectedSupported)) {
      // Defer scheduleFrame() until onEndFrame() so the caller stores the returned flag before the
      // rescheduled frame can run.
      needsBlurSupportReschedule = true;
    }
    return supported;
  }

  private void clearAllBackdropBlurs() {
    hasPendingBackdropBlurs = false;
    pendingBackdropBlurs = null;
    hasActiveBackdropBlurs = false;
    activeBackdropBlurs = null;
    if (queuedFrame != null) {
      queuedFrame.hasBackdropBlurs = false;
      queuedFrame.backdropBlurs = null;
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_37)
  private void onBlurCarrierSurfaceCreated() {
    final SurfaceControl carrierSc = backdropBlurCarrier.getValidSurfaceControl();
    if (carrierSc == null || flutterView == null) {
      backdropBlurCarrier.syncBlurRegions(/*overlayParentedToCarrier=*/ false);
      return;
    }
    final SurfaceControl overlaySc;
    final boolean alreadyOnCarrier;
    synchronized (overlayLock) {
      overlaySc = overlaySurfaceControl;
      alreadyOnCarrier = overlaySc != null && overlayCarrierParent == carrierSc;
    }
    if (overlaySc == null) {
      backdropBlurCarrier.syncBlurRegions(/*overlayParentedToCarrier=*/ false);
      return;
    }
    boolean overlayReadyOnCarrier = alreadyOnCarrier;
    if (!alreadyOnCarrier) {
      final AttachedSurfaceControl rootSurfaceControl = flutterView.getRootSurfaceControl();
      if (rootSurfaceControl != null) {
        try (SurfaceControl.Transaction reparentTx = new SurfaceControl.Transaction()) {
          reparentTx
              .reparent(overlaySc, carrierSc)
              .setLayer(overlaySc, BackdropBlurCarrier.OVERLAY_LAYER_Z);
          if (rootSurfaceControl.applyTransactionOnDraw(reparentTx)) {
            synchronized (overlayLock) {
              if (overlaySurfaceControl == overlaySc) {
                overlayCarrierParent = carrierSc;
                overlaySurfaceNeedsReparent = false;
              }
            }
            overlayReadyOnCarrier = true;
          }
        }
      }
      if (!overlayReadyOnCarrier) {
        synchronized (overlayLock) {
          if (overlaySurfaceControl == overlaySc) {
            overlaySurfaceNeedsReparent = true;
          }
        }
      }
    }
    // Always sync (even when !hasDesiredBlurs or !overlayReadyOnCarrier) so any blur regions
    // retained by SurfaceView across surface destruction are cleared before presentation.
    backdropBlurCarrier.syncBlurRegions(overlayReadyOnCarrier);
    if (backdropBlurCarrier.hasDesiredBlurs()) {
      if (overlayReadyOnCarrier) {
        flutterView.invalidate();
      } else if (flutterJNI != null && flutterJNI.isAttached()) {
        flutterJNI.scheduleFrame();
      }
    }
  }

  /**
   * Synchronously detaches the overlay from the old carrier during a direct view swap or JNI detach
   * without enqueuing a deferred reparent back to the old view's root SurfaceControl (which could
   * steal the overlay back if the old view draws later than the new view).
   */
  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void detachOverlayFromCarrier() {
    final SurfaceControl overlaySc;
    synchronized (overlayLock) {
      if (overlaySurfaceControl == null || overlayCarrierParent == null) {
        return;
      }
      overlaySc = overlaySurfaceControl;
      overlayCarrierParent = null;
      overlaySurfaceNeedsReparent = true;
    }
    try (SurfaceControl.Transaction immediateDetachTx = new SurfaceControl.Transaction()) {
      immediateDetachTx.reparent(overlaySc, null).apply();
    }
  }

  @UiThread
  @RequiresApi(API_LEVELS.API_34)
  private void reparentOverlayToRootOrDetach(@Nullable SurfaceControl expectedCarrier) {
    final SurfaceControl overlaySc;
    synchronized (overlayLock) {
      if (overlaySurfaceControl == null || overlayCarrierParent == null) {
        return;
      }
      if (expectedCarrier != null && overlayCarrierParent != expectedCarrier) {
        return;
      }
      overlaySc = overlaySurfaceControl;
      overlayCarrierParent = null;
    }
    final AttachedSurfaceControl rootSurfaceControl =
        flutterView == null ? null : flutterView.getRootSurfaceControl();
    boolean drawReparentedToRoot = false;
    boolean reparentedToRoot = false;
    if (rootSurfaceControl != null) {
      // Enqueue on the pending draw transaction so this stays ordered after any not-yet-drawn
      // reparent to the carrier submitted via applyTransactionOnDraw().
      try (SurfaceControl.Transaction drawTx =
          rootSurfaceControl.buildReparentTransaction(overlaySc)) {
        if (drawTx != null) {
          drawTx.setLayer(overlaySc, BackdropBlurCarrier.OVERLAY_LAYER_Z);
          if (rootSurfaceControl.applyTransactionOnDraw(drawTx)) {
            drawReparentedToRoot = true;
            flutterView.invalidate();
          }
        }
      }
      // Also apply immediately so the overlay is rescued before the carrier's SurfaceControl is
      // released synchronously after surfaceDestroyed().
      try (SurfaceControl.Transaction immediateTx =
          rootSurfaceControl.buildReparentTransaction(overlaySc)) {
        if (immediateTx != null) {
          immediateTx.setLayer(overlaySc, BackdropBlurCarrier.OVERLAY_LAYER_Z).apply();
          reparentedToRoot = true;
        }
      }
    }
    if (!reparentedToRoot) {
      if (rootSurfaceControl != null) {
        try (SurfaceControl.Transaction drawDetachTx = new SurfaceControl.Transaction()) {
          if (rootSurfaceControl.applyTransactionOnDraw(drawDetachTx.reparent(overlaySc, null))) {
            flutterView.invalidate();
          }
        }
      }
      try (SurfaceControl.Transaction immediateDetachTx = new SurfaceControl.Transaction()) {
        immediateDetachTx.reparent(overlaySc, null).apply();
      }
    }
    if (!reparentedToRoot || !drawReparentedToRoot) {
      synchronized (overlayLock) {
        if (overlaySurfaceControl == overlaySc) {
          overlaySurfaceNeedsReparent = true;
        }
      }
    }
  }

  @VisibleForTesting
  @NonNull
  BackdropBlurCarrier getBackdropBlurCarrierForTest() {
    return backdropBlurCarrier;
  }

  public boolean isHcppEnabled() {
    if (flutterJNI == null) {
      return false;
    }
    return flutterJNI.IsSurfaceControlEnabled();
  }

  //// Message Handler ///////

  final PlatformViewsChannel2.PlatformViewsHandler channelHandler =
      new PlatformViewsChannel2.PlatformViewsHandler() {

        @Override
        public void createPlatformView(@NonNull PlatformViewCreationRequest request) {
          createFlutterPlatformView(request);
        }

        @Override
        public void dispose(int viewId) {
          viewsWithPendingSurfaceCallback.remove(viewId);
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Disposing unknown platform view with id: " + viewId);
            return;
          }
          if (platformView.getView() != null) {
            final View embeddedView = platformView.getView();
            final ViewGroup pvParent = (ViewGroup) embeddedView.getParent();
            if (pvParent != null) {
              // Eagerly remove the embedded view from the PlatformViewWrapper.
              // Without this call, we see some crashes because removing the view
              // is used as a signal to stop processing.
              pvParent.removeView(embeddedView);
            }
          }
          platformViews.remove(viewId);
          try {
            platformView.dispose();
          } catch (RuntimeException exception) {
            Log.e(TAG, "Disposing platform view threw an exception", exception);
          }

          // The platform view is displayed using a PlatformViewLayer.
          final FlutterMutatorView parentView = platformViewParent.get(viewId);
          if (parentView != null) {
            parentView.removeAllViews();
            parentView.unsetOnDescendantFocusChangeListener();

            final ViewGroup mutatorViewParent = (ViewGroup) parentView.getParent();
            if (mutatorViewParent != null) {
              mutatorViewParent.removeView(parentView);
            }
            platformViewParent.remove(viewId);
            if (lastDisplayedParentView == parentView) {
              lastDisplayedParentView = null;
            }
          }
        }

        @Override
        public void onTouch(@NonNull PlatformViewTouch touch) {
          final int viewId = touch.viewId;
          final float density = context.getResources().getDisplayMetrics().density;

          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Sending touch to an unknown view with id: " + viewId);
            return;
          }
          final View view = platformView.getView();
          if (view == null) {
            Log.e(TAG, "Sending touch to a null view with id: " + viewId);
            return;
          }
          final MotionEvent event = toMotionEvent(density, touch);
          view.dispatchTouchEvent(event);
        }

        @Override
        public void setDirection(int viewId, int direction) {
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Setting direction to an unknown view with id: " + viewId);
            return;
          }
          View embeddedView = platformView.getView();
          if (embeddedView == null) {
            Log.e(TAG, "Setting direction to a null view with id: " + viewId);
            return;
          }
          embeddedView.setLayoutDirection(direction);
        }

        @Override
        public void clearFocus(int viewId) {
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Clearing focus on an unknown view with id: " + viewId);
            return;
          }
          View embeddedView = platformView.getView();
          if (embeddedView == null) {
            Log.e(TAG, "Clearing focus on a null view with id: " + viewId);
            return;
          }
          embeddedView.clearFocus();
        }

        @Override
        public void onRejectGesture(int viewId, long gestureId) {
          final MotionEvent event =
              motionEventTracker.peek(MotionEventTracker.MotionEventId.from(gestureId));
          if (event == null) {
            return;
          }
          final FlutterMutatorView parentView = platformViewParent.get(viewId);
          if (parentView != null) {
            parentView.onFlutterWonGesture(event.getDownTime());
          }
        }

        @Override
        public boolean isSurfaceControlEnabled() {
          return isHcppEnabled();
        }
      };
}
