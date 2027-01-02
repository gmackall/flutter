// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;

import android.content.Context;
import android.graphics.Matrix;
import android.os.Build;
import android.util.TypedValue;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewConfiguration;
import androidx.annotation.IntDef;
import androidx.annotation.NonNull;
import androidx.annotation.RequiresApi;
import androidx.annotation.VisibleForTesting;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.WeakHashMap;

/** Sends touch information from Android to Flutter in a format that Flutter understands. */
public class AndroidTouchProcessor {
  private static final String TAG = "AndroidTouchProcessor";
  // Must match the PointerChange enum in pointer.dart.
  @IntDef({
    PointerChange.CANCEL,
    PointerChange.ADD,
    PointerChange.REMOVE,
    PointerChange.HOVER,
    PointerChange.DOWN,
    PointerChange.MOVE,
    PointerChange.UP,
    PointerChange.PAN_ZOOM_START,
    PointerChange.PAN_ZOOM_UPDATE,
    PointerChange.PAN_ZOOM_END
  })
  public @interface PointerChange {
    int CANCEL = 0;
    int ADD = 1;
    int REMOVE = 2;
    int HOVER = 3;
    int DOWN = 4;
    int MOVE = 5;
    int UP = 6;
    int PAN_ZOOM_START = 7;
    int PAN_ZOOM_UPDATE = 8;
    int PAN_ZOOM_END = 9;
  }

  // Must match the PointerDeviceKind enum in pointer.dart.
  // When changing the length of this enum check if TOOL_TYPE_BITS needs to increase its value. Next
  // increase is at length 8.
  @IntDef({
    PointerDeviceKind.TOUCH,
    PointerDeviceKind.MOUSE,
    PointerDeviceKind.STYLUS,
    PointerDeviceKind.INVERTED_STYLUS,
    PointerDeviceKind.TRACKPAD,
    PointerDeviceKind.UNKNOWN
  })
  public @interface PointerDeviceKind {
    int TOUCH = 0;
    int MOUSE = 1;
    int STYLUS = 2;
    int INVERTED_STYLUS = 3;
    int TRACKPAD = 4;
    int UNKNOWN = 5;
  }

  // Must match the PointerSignalKind enum in pointer.dart.
  @IntDef({
    PointerSignalKind.NONE,
    PointerSignalKind.SCROLL,
    PointerSignalKind.SCROLL_INERTIA_CANCEL,
    PointerSignalKind.SCALE,
    PointerSignalKind.UNKNOWN
  })
  public @interface PointerSignalKind {
    int NONE = 0;
    int SCROLL = 1;
    int SCROLL_INERTIA_CANCEL = 2;
    int SCALE = 3;
    int UNKNOWN = 4;
  }

  // We need 3 bits to represent 6 possible tool types, plus 1 flag bit to distinguish
  // uncaptured touchpad mouse pointers (TOOL_TYPE_FINGER mapped to PointerDeviceKind.MOUSE) from
  // touch/fake-finger pointers (TOOL_TYPE_FINGER mapped to PointerDeviceKind.TOUCH).
  // See uniquePointerIdByType().
  private static final int TOOL_TYPE_BITS = 3;

  // A mask to ensure the toolType doesn't exceed its allocated bits.
  // For TOOL_TYPE_BITS = 3, this is (1 << 3) - 1 = 8 - 1 = 7 (binary 111).
  // See uniquePointerIdByType().
  private static final int TOOL_TYPE_MASK = (1 << TOOL_TYPE_BITS) - 1;

  private static final int POINTER_ID_TYPE_BITS = TOOL_TYPE_BITS + 1;
  private static final int TOUCHPAD_MOUSE_FLAG = 1 << TOOL_TYPE_BITS;

  // Bitmask for Android mouse button states (PRIMARY | SECONDARY | TERTIARY | BACK | FORWARD).
  private static final int MOUSE_BUTTON_MASK = 0x1F;

  // Matches AOSP TouchCursorInputMapperCommon.cpp / Android 17 Input.cpp isPointerDown(): only
  // primary, secondary, and tertiary buttons start a mouse pointer-down stream on an uncaptured
  // touchpad.
  private static final int MOUSE_POINTER_DOWN_BUTTON_MASK =
      MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY;

  // This value must match kPointerDataFieldCount in pointer_data.cc. (The
  // pointer_data.cc also lists other locations that must be kept consistent.)
  @VisibleForTesting static final int POINTER_DATA_FIELD_COUNT = 36;
  @VisibleForTesting static final int BYTES_PER_FIELD = 8;

  // Default if context is null, chosen to ensure reasonable speed scrolling.
  @VisibleForTesting static final int DEFAULT_VERTICAL_SCROLL_FACTOR = 48;
  @VisibleForTesting static final int DEFAULT_HORIZONTAL_SCROLL_FACTOR = 48;

  // These values must match the values in the framework's platform_views.dart.
  // This flag indicates whether the original Android pointer events were batched together.
  private static final int POINTER_DATA_FLAG_BATCHED = 1;
  // This flag indicates that this message is part of a group of messages representing
  // a change that affects multiple pointers.
  private static final int POINTER_DATA_FLAG_MULTIPLE = 2;

  // Bit shift for encoding the pointer count when using POINTER_DATA_FLAG_MULTIPLE
  private static final int POINTER_DATA_MULTIPLE_POINTER_COUNT_SHIFT = 8;

  // The view ID for the only view in a single-view Flutter app.
  private static final int IMPLICIT_VIEW_ID = 0;

  @NonNull private final FlutterRenderer renderer;
  @NonNull private final MotionEventTracker motionEventTracker;

  private static final Matrix IDENTITY_TRANSFORM = new Matrix();

  private final boolean trackMotionEvents;

  // FlutterView, PlatformViewsController, and PlatformViewsController2 each construct their own
  // AndroidTouchProcessor feeding the same FlutterRenderer / PointerDataPacketConverter. Share
  // mouse/touchpad pointer state per FlutterRenderer so cursor handoff, live-drag protection, and
  // hot-restart resets stay consistent across root and platform-view touch dispatch.
  private static final Map<FlutterRenderer, MouseCursorState> rendererMouseStates =
      new WeakHashMap<>();

  private static final class MouseCursorState {
    final Map<Integer, float[]> ongoingPans = new HashMap<>();

    // Tracks raw Android pointer IDs whose active touch stream (ACTION_DOWN..ACTION_UP/CANCEL)
    // started as an uncaptured touchpad button press (SOURCE_MOUSE + TOOL_TYPE_FINGER with a
    // primary/secondary/tertiary mouse button pressed), so ACTION_MOVE and ACTION_UP (where Android
    // clears buttonState after ACTION_BUTTON_RELEASE) stay consistently classified as
    // PointerDeviceKind.MOUSE.
    final Set<Integer> activeTouchpadMousePointers = new HashSet<>();

    // Encoded unique device IDs of PointerDeviceKind.MOUSE streams currently down (excluding
    // ongoingPans), so cursor handoff never removes a mouse cursor with a live drag.
    final Set<Integer> activeDownMouseDevices = new HashSet<>();

    // Encoded unique device IDs of PointerDeviceKind.MOUSE cursors known to have been added in
    // PointerDataPacketConverter, mapped to their last finite screen coordinates. On handoff
    // between distinct mouse cursors (e.g., touchpad <-> USB/BT mouse), any idle previous cursor is
    // removed so MouseTracker does not leave stale hover state.
    final Map<Integer, float[]> activeMouseCursors = new HashMap<>();

    void clear() {
      ongoingPans.clear();
      activeTouchpadMousePointers.clear();
      activeDownMouseDevices.clear();
      activeMouseCursors.clear();
    }
  }

  @NonNull private final MouseCursorState mouseState;

  // Only used on api 25 and below to avoid requerying display metrics.
  private int cachedVerticalScrollFactor;

  private static MouseCursorState getOrCreateMouseCursorState(@NonNull FlutterRenderer renderer) {
    synchronized (rendererMouseStates) {
      MouseCursorState state = rendererMouseStates.get(renderer);
      if (state == null) {
        state = new MouseCursorState();
        rendererMouseStates.put(renderer, state);
      }
      return state;
    }
  }

  /**
   * Clears tracked mouse/touchpad pointer state shared across {@link AndroidTouchProcessor}
   * instances bound to {@code renderer}. Called on engine hot restart when the native pointer
   * converter resets its device map.
   */
  public static void clearStateForRenderer(@NonNull FlutterRenderer renderer) {
    if (renderer == null) {
      return;
    }
    synchronized (rendererMouseStates) {
      MouseCursorState state = rendererMouseStates.get(renderer);
      if (state != null) {
        state.clear();
      }
    }
  }

  /**
   * Constructs an {@code AndroidTouchProcessor} that will send touch event data to the Flutter
   * execution context represented by the given {@link FlutterRenderer}.
   *
   * @param renderer The object that manages textures for rendering.
   * @param trackMotionEvents This is used to query motion events when platform views are rendered.
   */
  // TODO(mattcarroll): consider moving packet behavior to a FlutterInteractionSurface instead of
  // FlutterRenderer
  public AndroidTouchProcessor(@NonNull FlutterRenderer renderer, boolean trackMotionEvents) {
    this.renderer = renderer;
    this.motionEventTracker = MotionEventTracker.getInstance();
    this.trackMotionEvents = trackMotionEvents;
    this.mouseState = getOrCreateMouseCursorState(renderer);
  }

  public boolean onTouchEvent(@NonNull MotionEvent event) {
    return onTouchEvent(event, IDENTITY_TRANSFORM);
  }

  /**
   * Sends the given {@link MotionEvent} data to Flutter in a format that Flutter understands.
   *
   * @param event The motion event from the view.
   * @param transformMatrix Applies to the view that originated the event. It's used to transform
   *     the gesture pointers into screen coordinates.
   * @return True if the event was handled.
   */
  public boolean onTouchEvent(@NonNull MotionEvent event, @NonNull Matrix transformMatrix) {
    int maskedAction = event.getActionMasked();
    int pointerChange = getPointerChangeForAction(event.getActionMasked());
    boolean updateForSinglePointer =
        maskedAction == MotionEvent.ACTION_DOWN || maskedAction == MotionEvent.ACTION_POINTER_DOWN;
    boolean updateForMultiplePointers =
        !updateForSinglePointer
            && (maskedAction == MotionEvent.ACTION_UP
                || maskedAction == MotionEvent.ACTION_POINTER_UP);

    if (updateForSinglePointer) {
      int actionIndex = event.getActionIndex();
      if (isTouchpadPointer(event, actionIndex)) {
        int rawPointerId = event.getPointerId(actionIndex);
        if ((event.getButtonState() & MOUSE_POINTER_DOWN_BUTTON_MASK) != 0
            && !isTouchpadGestureClassification(event)) {
          mouseState.activeTouchpadMousePointers.add(rawPointerId);
        } else {
          mouseState.activeTouchpadMousePointers.remove(rawPointerId);
        }
      }
    }

    int deviceType = getPointerDeviceKind(event, event.getActionIndex());
    boolean shouldRemovePointer =
        updateForMultiplePointers && (deviceType == PointerDeviceKind.TOUCH);
    int originalPointerCount = event.getPointerCount();

    List<Map.Entry<Integer, float[]>> staleMouseCursors =
        collectStaleMouseCursorsForTouchEvent(
            event,
            maskedAction,
            pointerChange,
            updateForSinglePointer,
            updateForMultiplePointers,
            originalPointerCount,
            transformMatrix);
    List<Integer> cancelledOverlappingMouseDevices =
        collectCancelledOverlappingMouseDevices(event, maskedAction, originalPointerCount);

    // The following packing code must match the struct in pointer_data.h.

    // Prepare a data packet of the appropriate size and order.
    // Allocate space for an additional pointer if this is an ACTION_UP or ACTION_POINTER_UP
    // event taken with device type touch, to handle the synthesized PointerChange.REMOVE event,
    // plus any idle previous mouse cursors being removed on cursor handoff or overlapping cancel.
    int totalPointerCount =
        originalPointerCount
            + (shouldRemovePointer ? 1 : 0)
            + staleMouseCursors.size()
            + cancelledOverlappingMouseDevices.size();
    ByteBuffer packet =
        ByteBuffer.allocateDirect(totalPointerCount * POINTER_DATA_FIELD_COUNT * BYTES_PER_FIELD);
    packet.order(ByteOrder.LITTLE_ENDIAN);

    removeStaleMouseCursors(staleMouseCursors, event.getEventTime(), packet);

    if (updateForSinglePointer) {
      // ACTION_DOWN and ACTION_POINTER_DOWN always apply to a single pointer only.
      addPointerForIndex(event, event.getActionIndex(), pointerChange, 0, transformMatrix, packet);
    } else if (updateForMultiplePointers) {
      // ACTION_UP and ACTION_POINTER_UP may contain position updates for other pointers.
      // We are converting these updates to move events here in order to preserve this data.
      // We also mark these events with a flag in order to help the framework reassemble
      // the original Android event later, should it need to forward it to a PlatformView.
      for (int p = 0; p < originalPointerCount; p++) {
        if (p != event.getActionIndex()
            && getPointerDeviceKind(event, p) == PointerDeviceKind.TOUCH) {
          addPointerForIndex(
              event, p, PointerChange.MOVE, POINTER_DATA_FLAG_BATCHED, transformMatrix, packet);
        }
      }
      // It's important that we're sending the UP event last. This allows PlatformView
      // to correctly batch everything back into the original Android event if needed.
      addPointerForIndex(event, event.getActionIndex(), pointerChange, 0, transformMatrix, packet);

      if (shouldRemovePointer) {
        // Synthesizes remove events immediately after the UP event so that the touches
        // are divided into distinct segments, each beginning with a DOWN event and ending with an
        // UP event.
        // This approach makes sense since each segment can be considered a separate pointer,
        // and it prevents Flutter from generating hover events between these segments, which are
        // not applicable to touch screens, as hovering is not possible.
        // (Flutter will automatically synthesize an add event before the pointer makes its next
        // contact.)
        addPointerForIndex(
            event, event.getActionIndex(), PointerChange.REMOVE, 0, transformMatrix, packet);
      }
    } else {
      // ACTION_MOVE may not actually mean all pointers have moved
      // but it's the responsibility of a later part of the system to
      // ignore 0-deltas if desired.
      for (int p = 0; p < originalPointerCount; p++) {
        int pointerData =
            POINTER_DATA_FLAG_MULTIPLE
                | (originalPointerCount << POINTER_DATA_MULTIPLE_POINTER_COUNT_SHIFT);
        addPointerForIndex(event, p, pointerChange, pointerData, transformMatrix, packet);
      }
    }

    if (!cancelledOverlappingMouseDevices.isEmpty()) {
      long timeStamp = event.getEventTime() * 1000;
      for (int i = 0; i < cancelledOverlappingMouseDevices.size(); i++) {
        int deviceId = cancelledOverlappingMouseDevices.get(i);
        float[] coords = mouseState.activeMouseCursors.remove(deviceId);
        if (coords != null) {
          addSynthesizedMouseRemove(deviceId, coords[0], coords[1], timeStamp, packet);
        }
      }
    }

    if (updateForMultiplePointers && isTouchpadPointer(event, event.getActionIndex())) {
      mouseState.activeTouchpadMousePointers.remove(event.getPointerId(event.getActionIndex()));
    } else if (maskedAction == MotionEvent.ACTION_CANCEL) {
      for (int p = 0; p < originalPointerCount; p++) {
        if (isTouchpadPointer(event, p)) {
          mouseState.activeTouchpadMousePointers.remove(event.getPointerId(p));
        }
      }
    }

    // Verify that the packet is the expected size.
    if (packet.position() % (POINTER_DATA_FIELD_COUNT * BYTES_PER_FIELD) != 0) {
      throw new AssertionError("Packet position is not on field boundary");
    }

    // Send the packet to Flutter.
    renderer.dispatchPointerDataPacket(packet, packet.position());

    return true;
  }

  /**
   * Sends the given generic {@link MotionEvent} data to Flutter in a format that Flutter
   * understands.
   *
   * <p>Generic motion events include joystick movement, mouse hover, track pad touches, scroll
   * wheel movements, etc.
   *
   * @param event The generic motion event being processed.
   * @param context For use by ViewConfiguration.get(context) to scale input.
   * @return True if the event was handled.
   */
  public boolean onGenericMotionEvent(@NonNull MotionEvent event, @NonNull Context context) {
    // Method isFromSource is only available in API 18+ (Jelly Bean MR2)
    // Mouse hover support is not implemented for API < 18.
    boolean isPointerEvent = event.isFromSource(InputDevice.SOURCE_CLASS_POINTER);
    boolean isMovementEvent =
        (event.getActionMasked() == MotionEvent.ACTION_HOVER_MOVE
            || event.getActionMasked() == MotionEvent.ACTION_SCROLL);
    if (!isPointerEvent || !isMovementEvent) {
      return false;
    }

    int pointerChange = getPointerChangeForAction(event.getActionMasked());
    int actionIndex = event.getActionIndex();
    if (event.getActionMasked() == MotionEvent.ACTION_HOVER_MOVE
        && isTouchpadPointer(event, actionIndex)) {
      mouseState.activeTouchpadMousePointers.remove(event.getPointerId(actionIndex));
    }

    List<Map.Entry<Integer, float[]>> staleMouseCursors =
        collectStaleMouseCursorsForGenericMotionEvent(event, actionIndex, pointerChange);
    ByteBuffer packet =
        ByteBuffer.allocateDirect(
            (event.getPointerCount() + staleMouseCursors.size())
                * POINTER_DATA_FIELD_COUNT
                * BYTES_PER_FIELD);
    packet.order(ByteOrder.LITTLE_ENDIAN);

    removeStaleMouseCursors(staleMouseCursors, event.getEventTime(), packet);

    // ACTION_HOVER_MOVE always applies to a single pointer only.
    addPointerForIndex(event, actionIndex, pointerChange, 0, IDENTITY_TRANSFORM, packet, context);
    if (packet.position() % (POINTER_DATA_FIELD_COUNT * BYTES_PER_FIELD) != 0) {
      throw new AssertionError("Packet position is not on field boundary.");
    }
    renderer.dispatchPointerDataPacket(packet, packet.position());
    return true;
  }

  /// Calls addPointerForIndex with null for context.
  ///
  /// Without context the scroll wheel will not mimic android's scroll speed.
  private void addPointerForIndex(
      MotionEvent event,
      int pointerIndex,
      int pointerChange,
      int pointerData,
      Matrix transformMatrix,
      ByteBuffer packet) {
    addPointerForIndex(
        event, pointerIndex, pointerChange, pointerData, transformMatrix, packet, null);
  }

  // Some screen mirroring tools will occasionally report the same ID as having different associated
  // tool types across different events, which breaks Flutter's internal handling of pointer events.
  // Additionally, uncaptured Android touchpads report TOOL_TYPE_FINGER with SOURCE_MOUSE, where
  // hover/click events map to PointerDeviceKind.MOUSE while multi-finger swipe/pinch gestures stay
  // PointerDeviceKind.TOUCH. Give each (pointerId, toolType, isTouchpadMouse) tuple a unique ID so
  // PointerDataPacketConverter and MouseTracker never mix lifecycles across device kinds.
  // Technically this could break when handling a pointer of id 2^27, but that seems unlikely.
  // Flutter's internal handling uses a long, so we can convert this method to return a long if
  // needed.
  // See https://github.com/flutter/flutter/issues/160144 and
  // https://github.com/flutter/flutter/issues/196657.
  private int uniquePointerIdByType(
      MotionEvent event, int pointerIndex, @PointerDeviceKind int pointerKind) {
    int toolType = event.getToolType(pointerIndex);
    assert (toolType & ~TOOL_TYPE_MASK) == 0;
    int typeTag = toolType & TOOL_TYPE_MASK;
    if (toolType == MotionEvent.TOOL_TYPE_FINGER && pointerKind == PointerDeviceKind.MOUSE) {
      typeTag |= TOUCHPAD_MOUSE_FLAG;
    }
    return (event.getPointerId(pointerIndex) << POINTER_ID_TYPE_BITS) | typeTag;
  }

  // TODO: consider creating a PointerPacket class instead of using a procedure that
  // mutates inputs. https://github.com/flutter/flutter/issues/132853
  private void addPointerForIndex(
      MotionEvent event,
      int pointerIndex,
      int pointerChange,
      int pointerData,
      Matrix transformMatrix,
      ByteBuffer packet,
      Context context) {
    if (pointerChange == -1) {
      return;
    }
    // TODO(dkwingsmt): Use the correct source view ID once Android supports
    // multiple views.
    // https://github.com/flutter/flutter/issues/134405
    final int viewId = IMPLICIT_VIEW_ID;
    int pointerKind = getPointerDeviceKind(event, pointerIndex);
    final int pointerId = uniquePointerIdByType(event, pointerIndex, pointerKind);
    // We use this in lieu of using event.getRawX and event.getRawY as we wish to support
    // earlier versions than API level 29.
    float[] viewToScreenCoords = {event.getX(pointerIndex), event.getY(pointerIndex)};
    transformMatrix.mapPoints(viewToScreenCoords);
    long buttons;
    if (pointerKind == PointerDeviceKind.MOUSE) {
      buttons = event.getButtonState() & MOUSE_BUTTON_MASK;
      if (buttons == 0
          && event.getSource() == InputDevice.SOURCE_MOUSE
          && pointerChange == PointerChange.DOWN) {
        // Some implementations translate trackpad scrolling into a mouse down-move-up event
        // sequence with buttons: 0, such as ARC on a Chromebook. See #11420, a legacy
        // implementation that uses the same condition but converts differently.
        mouseState.ongoingPans.put(pointerId, viewToScreenCoords);
      }
    } else if (pointerKind == PointerDeviceKind.STYLUS) {
      // Returns converted android button state into flutter framework normalized state
      // and updates ongoingPans for chromebook trackpad scrolling.
      // See
      // https://github.com/flutter/flutter/blob/master/packages/flutter/lib/src/gestures/events.dart
      // for target button constants.
      buttons = (event.getButtonState() >> 4) & 0xF;
    } else {
      buttons = 0;
    }

    int panZoomType = -1;
    boolean isTrackpadPan = mouseState.ongoingPans.containsKey(pointerId);
    if (isTrackpadPan) {
      panZoomType = getPointerChangeForPanZoom(pointerChange);
      if (panZoomType == -1) {
        return;
      }
    }

    long motionEventId = 0;
    if (trackMotionEvents) {
      MotionEventTracker.MotionEventId trackedEvent = motionEventTracker.track(event);
      motionEventId = trackedEvent.getId();
    }

    int signalKind =
        event.getActionMasked() == MotionEvent.ACTION_SCROLL
            ? PointerSignalKind.SCROLL
            : PointerSignalKind.NONE;

    // Convert from milliseconds to microseconds.
    long timeStamp = event.getEventTime() * 1000;

    packet.putLong(motionEventId); // motionEventId
    packet.putLong(timeStamp); // time_stamp
    if (isTrackpadPan) {
      packet.putLong(panZoomType); // change
      packet.putLong(PointerDeviceKind.TRACKPAD); // kind
    } else {
      packet.putLong(pointerChange); // change
      packet.putLong(pointerKind); // kind
    }
    packet.putLong(signalKind); // signal_kind
    packet.putLong(pointerId); // device
    packet.putLong(0); // pointer_identifier, will be generated in pointer_data_packet_converter.cc.

    if (isTrackpadPan) {
      float[] panStart = mouseState.ongoingPans.get(pointerId);
      packet.putDouble(panStart[0]); // physical_x
      packet.putDouble(panStart[1]); // physical_y
    } else {
      packet.putDouble(viewToScreenCoords[0]); // physical_x
      packet.putDouble(viewToScreenCoords[1]); // physical_y
    }

    packet.putDouble(
        0.0); // physical_delta_x, will be generated in pointer_data_packet_converter.cc.
    packet.putDouble(
        0.0); // physical_delta_y, will be generated in pointer_data_packet_converter.cc.

    packet.putLong(buttons); // buttons

    packet.putLong(0); // obscured

    packet.putLong(0); // synthesized

    packet.putDouble(event.getPressure(pointerIndex)); // pressure
    double pressureMin = 0.0;
    double pressureMax = 1.0;
    if (event.getDevice() != null) {
      InputDevice.MotionRange pressureRange =
          event.getDevice().getMotionRange(MotionEvent.AXIS_PRESSURE);
      if (pressureRange != null) {
        pressureMin = pressureRange.getMin();
        pressureMax = pressureRange.getMax();
      }
    }
    packet.putDouble(pressureMin); // pressure_min
    packet.putDouble(pressureMax); // pressure_max

    if (pointerKind == PointerDeviceKind.STYLUS) {
      packet.putDouble(event.getAxisValue(MotionEvent.AXIS_DISTANCE, pointerIndex)); // distance
      packet.putDouble(0.0); // distance_max
    } else {
      packet.putDouble(0.0); // distance
      packet.putDouble(0.0); // distance_max
    }

    packet.putDouble(event.getSize(pointerIndex)); // size

    packet.putDouble(event.getToolMajor(pointerIndex)); // radius_major
    packet.putDouble(event.getToolMinor(pointerIndex)); // radius_minor

    packet.putDouble(0.0); // radius_min
    packet.putDouble(0.0); // radius_max

    packet.putDouble(event.getAxisValue(MotionEvent.AXIS_ORIENTATION, pointerIndex)); // orientation

    if (pointerKind == PointerDeviceKind.STYLUS) {
      packet.putDouble(event.getAxisValue(MotionEvent.AXIS_TILT, pointerIndex)); // tilt
    } else {
      packet.putDouble(0.0); // tilt
    }

    packet.putLong(pointerData); // platformData

    // See android scrollview for inspiration.
    // https://cs.android.com/android/platform/superproject/main/+/main:frameworks/base/core/java/android/widget/ScrollView.java?q=function:onGenericMotionEvent%20filepath:widget%2FScrollView.java&ss=android%2Fplatform%2Fsuperproject%2Fmain
    if (signalKind == PointerSignalKind.SCROLL) {
      double horizontalScaleFactor = DEFAULT_HORIZONTAL_SCROLL_FACTOR;
      double verticalScaleFactor = DEFAULT_VERTICAL_SCROLL_FACTOR;
      if (context != null) {
        horizontalScaleFactor = getHorizontalScrollFactor(context);
        verticalScaleFactor = getVerticalScrollFactor(context);
      }
      // We flip the sign of the scroll value below because it aligns the pixel value with the
      // scroll direction in native android.
      final double horizontalScrollPixels =
          horizontalScaleFactor * -event.getAxisValue(MotionEvent.AXIS_HSCROLL, pointerIndex);
      final double verticalScrollPixels =
          verticalScaleFactor * -event.getAxisValue(MotionEvent.AXIS_VSCROLL, pointerIndex);
      packet.putDouble(horizontalScrollPixels); // scroll_delta_x
      packet.putDouble(verticalScrollPixels); // scroll_delta_y
    } else {
      packet.putDouble(0.0); // scroll_delta_x
      packet.putDouble(0.0); // scroll_delta_y
    }

    if (isTrackpadPan) {
      float[] panStart = mouseState.ongoingPans.get(pointerId);
      packet.putDouble(viewToScreenCoords[0] - panStart[0]);
      packet.putDouble(viewToScreenCoords[1] - panStart[1]);
    } else {
      packet.putDouble(0.0); // pan_x
      packet.putDouble(0.0); // pan_y
    }
    packet.putDouble(0.0); // pan_delta_x
    packet.putDouble(0.0); // pan_delta_y
    packet.putDouble(1.0); // scale
    packet.putDouble(0.0); // rotation
    packet.putLong(viewId); // view_id

    if (isTrackpadPan && (panZoomType == PointerChange.PAN_ZOOM_END)) {
      mouseState.ongoingPans.remove(pointerId);
    }

    updateMouseCursorTracking(
        pointerKind,
        isTrackpadPan,
        panZoomType,
        pointerChange,
        signalKind,
        pointerId,
        viewToScreenCoords);
  }

  private static boolean areCoordsFinite(float[] coords) {
    return Float.isFinite(coords[0]) && Float.isFinite(coords[1]);
  }

  private static boolean areTransformedCoordsFinite(
      MotionEvent event, int pointerIndex, Matrix transformMatrix) {
    float x = event.getX(pointerIndex);
    float y = event.getY(pointerIndex);
    if (transformMatrix == IDENTITY_TRANSFORM) {
      return Float.isFinite(x) && Float.isFinite(y);
    }
    float[] coords = {x, y};
    transformMatrix.mapPoints(coords);
    return areCoordsFinite(coords);
  }

  private boolean willStartOrContinueTrackpadPan(
      MotionEvent event, int pointerChange, int pointerId) {
    if (mouseState.ongoingPans.containsKey(pointerId)) {
      return true;
    }
    long buttons = event.getButtonState() & MOUSE_BUTTON_MASK;
    return buttons == 0
        && event.getSource() == InputDevice.SOURCE_MOUSE
        && pointerChange == PointerChange.DOWN;
  }

  private List<Map.Entry<Integer, float[]>> collectIdleOtherMouseCursors(int excludedDeviceId) {
    List<Map.Entry<Integer, float[]>> stale = null;
    for (Map.Entry<Integer, float[]> entry : mouseState.activeMouseCursors.entrySet()) {
      int deviceId = entry.getKey();
      if (deviceId != excludedDeviceId
          && !mouseState.activeDownMouseDevices.contains(deviceId)
          && !mouseState.ongoingPans.containsKey(deviceId)) {
        if (stale == null) {
          stale = new ArrayList<>();
        }
        stale.add(entry);
      }
    }
    return stale != null ? stale : Collections.emptyList();
  }

  private List<Map.Entry<Integer, float[]>> collectIdleOtherMouseCursors(
      Set<Integer> incomingMouseDevices) {
    List<Map.Entry<Integer, float[]>> stale = null;
    for (Map.Entry<Integer, float[]> entry : mouseState.activeMouseCursors.entrySet()) {
      int deviceId = entry.getKey();
      if (!incomingMouseDevices.contains(deviceId)
          && !mouseState.activeDownMouseDevices.contains(deviceId)
          && !mouseState.ongoingPans.containsKey(deviceId)) {
        if (stale == null) {
          stale = new ArrayList<>();
        }
        stale.add(entry);
      }
    }
    return stale != null ? stale : Collections.emptyList();
  }

  @VisibleForTesting
  List<Map.Entry<Integer, float[]>> collectStaleMouseCursorsForGenericMotionEvent(
      MotionEvent event, int actionIndex, int pointerChange) {
    if (mouseState.activeMouseCursors.isEmpty()
        || pointerChange == -1
        || pointerChange == PointerChange.REMOVE) {
      return Collections.emptyList();
    }
    int pointerKind = getPointerDeviceKind(event, actionIndex);
    if (pointerKind != PointerDeviceKind.MOUSE) {
      return Collections.emptyList();
    }
    int pointerId = uniquePointerIdByType(event, actionIndex, pointerKind);
    if (mouseState.activeMouseCursors.size() == 1
        && mouseState.activeMouseCursors.containsKey(pointerId)) {
      return Collections.emptyList();
    }
    if (mouseState.ongoingPans.containsKey(pointerId)) {
      return Collections.emptyList();
    }
    if (!Float.isFinite(event.getX(actionIndex)) || !Float.isFinite(event.getY(actionIndex))) {
      return Collections.emptyList();
    }
    return collectIdleOtherMouseCursors(pointerId);
  }

  private List<Map.Entry<Integer, float[]>> collectStaleMouseCursorsForTouchEvent(
      MotionEvent event,
      int maskedAction,
      int pointerChange,
      boolean updateForSinglePointer,
      boolean updateForMultiplePointers,
      int originalPointerCount,
      Matrix transformMatrix) {
    if (mouseState.activeMouseCursors.isEmpty()
        || pointerChange == -1
        || pointerChange == PointerChange.REMOVE
        || maskedAction == MotionEvent.ACTION_CANCEL) {
      return Collections.emptyList();
    }
    boolean singlePointer =
        updateForSinglePointer || updateForMultiplePointers || originalPointerCount == 1;
    if (singlePointer) {
      int p = (updateForSinglePointer || updateForMultiplePointers) ? event.getActionIndex() : 0;
      int pointerKind = getPointerDeviceKind(event, p);
      if (pointerKind != PointerDeviceKind.MOUSE) {
        return Collections.emptyList();
      }
      int pointerId = uniquePointerIdByType(event, p, pointerKind);
      if (mouseState.activeMouseCursors.size() == 1
          && mouseState.activeMouseCursors.containsKey(pointerId)) {
        return Collections.emptyList();
      }
      if (willStartOrContinueTrackpadPan(event, pointerChange, pointerId)) {
        return Collections.emptyList();
      }
      // MOVE and UP are dropped downstream unless the pointer is currently down.
      if ((pointerChange == PointerChange.MOVE || pointerChange == PointerChange.UP)
          && !mouseState.activeDownMouseDevices.contains(pointerId)) {
        return Collections.emptyList();
      }
      if (!areTransformedCoordsFinite(event, p, transformMatrix)) {
        return Collections.emptyList();
      }
      return collectIdleOtherMouseCursors(pointerId);
    }

    Set<Integer> incomingMouseDevices = null;
    for (int p = 0; p < originalPointerCount; p++) {
      int pointerKind = getPointerDeviceKind(event, p);
      if (pointerKind != PointerDeviceKind.MOUSE) {
        continue;
      }
      int pointerId = uniquePointerIdByType(event, p, pointerKind);
      if (willStartOrContinueTrackpadPan(event, pointerChange, pointerId)) {
        continue;
      }
      // MOVE and UP are dropped downstream unless the pointer is currently down.
      if ((pointerChange == PointerChange.MOVE || pointerChange == PointerChange.UP)
          && !mouseState.activeDownMouseDevices.contains(pointerId)) {
        continue;
      }
      if (!areTransformedCoordsFinite(event, p, transformMatrix)) {
        continue;
      }
      if (incomingMouseDevices == null) {
        incomingMouseDevices = new HashSet<>();
      }
      incomingMouseDevices.add(pointerId);
    }
    if (incomingMouseDevices == null) {
      return Collections.emptyList();
    }
    return collectIdleOtherMouseCursors(incomingMouseDevices);
  }

  private List<Integer> collectCancelledOverlappingMouseDevices(
      MotionEvent event, int maskedAction, int originalPointerCount) {
    if (maskedAction != MotionEvent.ACTION_CANCEL || mouseState.activeMouseCursors.size() <= 1) {
      return Collections.emptyList();
    }
    List<Integer> cancelled = null;
    for (int p = 0; p < originalPointerCount; p++) {
      int pointerKind = getPointerDeviceKind(event, p);
      if (pointerKind != PointerDeviceKind.MOUSE) {
        continue;
      }
      int pointerId = uniquePointerIdByType(event, p, pointerKind);
      if (mouseState.ongoingPans.containsKey(pointerId)
          || !mouseState.activeDownMouseDevices.contains(pointerId)
          || !mouseState.activeMouseCursors.containsKey(pointerId)) {
        continue;
      }
      if (cancelled == null) {
        cancelled = new ArrayList<>();
      }
      if (!cancelled.contains(pointerId)) {
        cancelled.add(pointerId);
      }
    }
    if (cancelled == null || mouseState.activeMouseCursors.size() <= cancelled.size()) {
      return Collections.emptyList();
    }
    return cancelled;
  }

  private void removeStaleMouseCursors(
      List<Map.Entry<Integer, float[]>> staleMouseCursors,
      long eventTimeMilliseconds,
      ByteBuffer packet) {
    if (staleMouseCursors.isEmpty()) {
      return;
    }
    long timeStamp = eventTimeMilliseconds * 1000;
    for (int i = 0; i < staleMouseCursors.size(); i++) {
      Map.Entry<Integer, float[]> entry = staleMouseCursors.get(i);
      int deviceId = entry.getKey();
      float[] coords = entry.getValue();
      mouseState.activeMouseCursors.remove(deviceId);
      addSynthesizedMouseRemove(deviceId, coords[0], coords[1], timeStamp, packet);
    }
  }

  private void addSynthesizedMouseRemove(
      int pointerId, float physicalX, float physicalY, long timeStamp, ByteBuffer packet) {
    packet.putLong(0); // motionEventId
    packet.putLong(timeStamp); // time_stamp
    packet.putLong(PointerChange.REMOVE); // change
    packet.putLong(PointerDeviceKind.MOUSE); // kind
    packet.putLong(PointerSignalKind.NONE); // signal_kind
    packet.putLong(pointerId); // device
    packet.putLong(0); // pointer_identifier
    packet.putDouble(physicalX); // physical_x
    packet.putDouble(physicalY); // physical_y
    packet.putDouble(0.0); // physical_delta_x
    packet.putDouble(0.0); // physical_delta_y
    packet.putLong(0); // buttons
    packet.putLong(0); // obscured
    packet.putLong(1); // synthesized
    packet.putDouble(0.0); // pressure
    packet.putDouble(0.0); // pressure_min
    packet.putDouble(1.0); // pressure_max
    packet.putDouble(0.0); // distance
    packet.putDouble(0.0); // distance_max
    packet.putDouble(0.0); // size
    packet.putDouble(0.0); // radius_major
    packet.putDouble(0.0); // radius_minor
    packet.putDouble(0.0); // radius_min
    packet.putDouble(0.0); // radius_max
    packet.putDouble(0.0); // orientation
    packet.putDouble(0.0); // tilt
    packet.putLong(0); // platformData
    packet.putDouble(0.0); // scroll_delta_x
    packet.putDouble(0.0); // scroll_delta_y
    packet.putDouble(0.0); // pan_x
    packet.putDouble(0.0); // pan_y
    packet.putDouble(0.0); // pan_delta_x
    packet.putDouble(0.0); // pan_delta_y
    packet.putDouble(1.0); // scale
    packet.putDouble(0.0); // rotation
    packet.putLong(IMPLICIT_VIEW_ID); // view_id
  }

  private void updateCursorCoords(int pointerId, float x, float y) {
    float[] existing = mouseState.activeMouseCursors.get(pointerId);
    if (existing != null) {
      existing[0] = x;
      existing[1] = y;
    } else {
      mouseState.activeMouseCursors.put(pointerId, new float[] {x, y});
    }
  }

  @VisibleForTesting
  void updateMouseCursorTracking(
      int pointerKind,
      boolean isTrackpadPan,
      int panZoomType,
      int pointerChange,
      int signalKind,
      int pointerId,
      float[] viewToScreenCoords) {
    if (pointerKind != PointerDeviceKind.MOUSE) {
      return;
    }
    if (pointerChange == PointerChange.REMOVE) {
      mouseState.activeDownMouseDevices.remove(pointerId);
      mouseState.activeMouseCursors.remove(pointerId);
      return;
    }
    boolean coordsFinite = areCoordsFinite(viewToScreenCoords);
    if (isTrackpadPan) {
      if (panZoomType == PointerChange.PAN_ZOOM_START
          && mouseState.activeMouseCursors.containsKey(pointerId)
          && coordsFinite) {
        updateCursorCoords(pointerId, viewToScreenCoords[0], viewToScreenCoords[1]);
      }
      return;
    }
    if (pointerChange == PointerChange.DOWN) {
      if (coordsFinite) {
        mouseState.activeDownMouseDevices.add(pointerId);
        updateCursorCoords(pointerId, viewToScreenCoords[0], viewToScreenCoords[1]);
      }
    } else if (pointerChange == PointerChange.HOVER) {
      if (signalKind == PointerSignalKind.NONE) {
        mouseState.activeDownMouseDevices.remove(pointerId);
      }
      if (coordsFinite) {
        updateCursorCoords(pointerId, viewToScreenCoords[0], viewToScreenCoords[1]);
      }
    } else if (pointerChange == PointerChange.UP || pointerChange == PointerChange.CANCEL) {
      boolean wasDown = mouseState.activeDownMouseDevices.remove(pointerId);
      if (coordsFinite && wasDown && mouseState.activeMouseCursors.containsKey(pointerId)) {
        updateCursorCoords(pointerId, viewToScreenCoords[0], viewToScreenCoords[1]);
      }
    } else if (pointerChange == PointerChange.MOVE) {
      if (coordsFinite
          && mouseState.activeDownMouseDevices.contains(pointerId)
          && mouseState.activeMouseCursors.containsKey(pointerId)) {
        updateCursorCoords(pointerId, viewToScreenCoords[0], viewToScreenCoords[1]);
      }
    }
  }

  private float getHorizontalScrollFactor(@NonNull Context context) {
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_26) {
      return ViewConfiguration.get(context).getScaledHorizontalScrollFactor();
    } else {
      // Vertical scroll factor is not a typo. This is what View.java does in android.
      return getVerticalScrollFactorPre26(context);
    }
  }

  private float getVerticalScrollFactor(@NonNull Context context) {
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_26) {
      return getVerticalScrollFactorAbove26(context);
    } else {
      return getVerticalScrollFactorPre26(context);
    }
  }

  @RequiresApi(API_LEVELS.API_26)
  private float getVerticalScrollFactorAbove26(@NonNull Context context) {
    return ViewConfiguration.get(context).getScaledVerticalScrollFactor();
  }

  // See
  // https://cs.android.com/android/platform/superproject/main/+/main:frameworks/base/core/java/android/view/View.java?q=function:getVerticalScrollFactor%20filepath:android%2Fview%2FView.java&ss=android%2Fplatform%2Fsuperproject%2Fmain
  private int getVerticalScrollFactorPre26(@NonNull Context context) {
    if (cachedVerticalScrollFactor == 0) {
      TypedValue outValue = new TypedValue();
      if (!context
          .getTheme()
          .resolveAttribute(android.R.attr.listPreferredItemHeight, outValue, true)) {
        return DEFAULT_VERTICAL_SCROLL_FACTOR;
      }
      cachedVerticalScrollFactor =
          (int) outValue.getDimension(context.getResources().getDisplayMetrics());
    }
    return cachedVerticalScrollFactor;
  }

  @PointerChange
  private int getPointerChangeForAction(int maskedAction) {
    // Primary pointer:
    if (maskedAction == MotionEvent.ACTION_DOWN) {
      return PointerChange.DOWN;
    }
    if (maskedAction == MotionEvent.ACTION_UP) {
      return PointerChange.UP;
    }
    // Secondary pointer:
    if (maskedAction == MotionEvent.ACTION_POINTER_DOWN) {
      return PointerChange.DOWN;
    }
    if (maskedAction == MotionEvent.ACTION_POINTER_UP) {
      return PointerChange.UP;
    }
    // All pointers:
    if (maskedAction == MotionEvent.ACTION_MOVE) {
      return PointerChange.MOVE;
    }
    if (maskedAction == MotionEvent.ACTION_HOVER_MOVE) {
      return PointerChange.HOVER;
    }
    if (maskedAction == MotionEvent.ACTION_CANCEL) {
      return PointerChange.CANCEL;
    }
    if (maskedAction == MotionEvent.ACTION_SCROLL) {
      return PointerChange.HOVER;
    }
    return -1;
  }

  @PointerChange
  private int getPointerChangeForPanZoom(int pointerChange) {
    if (pointerChange == PointerChange.DOWN) {
      return PointerChange.PAN_ZOOM_START;
    } else if (pointerChange == PointerChange.MOVE) {
      return PointerChange.PAN_ZOOM_UPDATE;
    } else if (pointerChange == PointerChange.UP || pointerChange == PointerChange.CANCEL) {
      return PointerChange.PAN_ZOOM_END;
    }
    return -1;
  }

  private static boolean isTouchpadPointer(@NonNull MotionEvent event, int pointerIndex) {
    return event.getToolType(pointerIndex) == MotionEvent.TOOL_TYPE_FINGER
        && event.isFromSource(InputDevice.SOURCE_MOUSE);
  }

  private static boolean isTouchpadGestureClassification(@NonNull MotionEvent event) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_34) {
      return false;
    }
    return isTouchpadGestureClassificationAbove34(event);
  }

  @RequiresApi(API_LEVELS.API_34)
  private static boolean isTouchpadGestureClassificationAbove34(@NonNull MotionEvent event) {
    int classification = event.getClassification();
    return classification == MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE
        || classification == MotionEvent.CLASSIFICATION_PINCH;
  }

  private static boolean isHoverOrScrollAction(int maskedAction) {
    return maskedAction == MotionEvent.ACTION_HOVER_MOVE
        || maskedAction == MotionEvent.ACTION_HOVER_ENTER
        || maskedAction == MotionEvent.ACTION_HOVER_EXIT
        || maskedAction == MotionEvent.ACTION_SCROLL;
  }

  @PointerDeviceKind
  private int getPointerDeviceKind(@NonNull MotionEvent event, int pointerIndex) {
    int toolType = event.getToolType(pointerIndex);
    if (isTouchpadPointer(event, pointerIndex)) {
      int maskedAction = event.getActionMasked();
      if (isHoverOrScrollAction(maskedAction)
          || mouseState.activeTouchpadMousePointers.contains(event.getPointerId(pointerIndex))) {
        return PointerDeviceKind.MOUSE;
      }
    }
    return getPointerDeviceTypeForToolType(toolType);
  }

  @PointerDeviceKind
  private int getPointerDeviceTypeForToolType(int toolType) {
    switch (toolType) {
      case MotionEvent.TOOL_TYPE_FINGER:
        return PointerDeviceKind.TOUCH;
      case MotionEvent.TOOL_TYPE_STYLUS:
        return PointerDeviceKind.STYLUS;
      case MotionEvent.TOOL_TYPE_MOUSE:
        return PointerDeviceKind.MOUSE;
      case MotionEvent.TOOL_TYPE_ERASER:
        return PointerDeviceKind.INVERTED_STYLUS;
      default:
        // MotionEvent.TOOL_TYPE_UNKNOWN will reach here.
        return PointerDeviceKind.UNKNOWN;
    }
  }
}
