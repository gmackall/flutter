// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.embedding.android;

import static io.flutter.Build.API_LEVELS;
import static junit.framework.TestCase.assertEquals;
import static junit.framework.TestCase.assertFalse;
import static junit.framework.TestCase.assertTrue;
import static org.junit.Assert.assertNotEquals;
import static org.mockito.Mockito.inOrder;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.annotation.TargetApi;
import android.content.Context;
import android.graphics.Matrix;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewConfiguration;
import androidx.test.core.app.ApplicationProvider;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import java.nio.ByteBuffer;
import java.util.concurrent.TimeUnit;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.mockito.Captor;
import org.mockito.InOrder;
import org.mockito.Mock;
import org.mockito.MockitoAnnotations;
import org.robolectric.annotation.Config;

@RunWith(AndroidJUnit4.class)
@TargetApi(API_LEVELS.API_28)
public class AndroidTouchProcessorTest {
  @Mock FlutterRenderer mockRenderer;
  AndroidTouchProcessor touchProcessor;
  @Captor ArgumentCaptor<ByteBuffer> packetCaptor;
  @Captor ArgumentCaptor<Integer> packetSizeCaptor;
  // Used for mock events in SystemClock.uptimeMillis() time base.
  // 2 days in milliseconds
  final long eventTimeMilliseconds = 172800000;
  final float pressure = 0.8f;
  // https://github.com/flutter/flutter/blob/master/packages/flutter/lib/src/gestures/events.dart
  final int enginePrimaryStylusButton = 0x02;

  @Before
  public void setUp() {
    MockitoAnnotations.openMocks(this);
    touchProcessor = new AndroidTouchProcessor(mockRenderer, false);
  }

  private long readTimeStamp(ByteBuffer buffer) {
    return buffer.getLong(1 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private long readPointerChange(ByteBuffer buffer) {
    return readPointerChangeForPointer(buffer, 0);
  }

  private long readPointerChangeForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        2 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private long readPointerDeviceKind(ByteBuffer buffer) {
    return readPointerDeviceKindForPointer(buffer, 0);
  }

  private long readPointerDeviceKindForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        3 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private long readPointerSignalKind(ByteBuffer buffer) {
    return readPointerSignalKindForPointer(buffer, 0);
  }

  private long readPointerSignalKindForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        4 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private long readDevice(ByteBuffer buffer) {
    return readDeviceForPointer(buffer, 0);
  }

  private long readDeviceForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        5 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private double readPointerPhysicalX(ByteBuffer buffer) {
    return readPointerPhysicalXForPointer(buffer, 0);
  }

  private double readPointerPhysicalXForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getDouble(
        7 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private double readPointerPhysicalY(ByteBuffer buffer) {
    return readPointerPhysicalYForPointer(buffer, 0);
  }

  private double readPointerPhysicalYForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getDouble(
        8 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private long readButtons(ByteBuffer buffer) {
    return readButtonsForPointer(buffer, 0);
  }

  private long readButtonsForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        11 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private double readObscured(ByteBuffer buffer) {
    return buffer.getDouble(12 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readSynthesized(ByteBuffer buffer) {
    return buffer.getDouble(13 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private long readSynthesizedLongForPointer(ByteBuffer buffer, int pointerIndex) {
    return buffer.getLong(
        13 * AndroidTouchProcessor.BYTES_PER_FIELD
            + (AndroidTouchProcessor.BYTES_PER_FIELD
                * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT
                * pointerIndex));
  }

  private double readPressure(ByteBuffer buffer) {
    return buffer.getDouble(14 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPressureMin(ByteBuffer buffer) {
    return buffer.getDouble(15 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPressureMax(ByteBuffer buffer) {
    return buffer.getDouble(16 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readDistance(ByteBuffer buffer) {
    return buffer.getDouble(17 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readDistanceMax(ByteBuffer buffer) {
    return buffer.getDouble(18 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readSize(ByteBuffer buffer) {
    return buffer.getDouble(19 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readRadiusMajor(ByteBuffer buffer) {
    return buffer.getDouble(20 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readRadiusMinor(ByteBuffer buffer) {
    return buffer.getDouble(21 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readRadiusMin(ByteBuffer buffer) {
    return buffer.getDouble(22 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readRadiusMax(ByteBuffer buffer) {
    return buffer.getDouble(23 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readStylusTilt(ByteBuffer buffer) {
    return buffer.getDouble(25 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readScrollDeltaX(ByteBuffer buffer) {
    return buffer.getDouble(27 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readScrollDeltaY(ByteBuffer buffer) {
    return buffer.getDouble(28 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPointerPanX(ByteBuffer buffer) {
    return buffer.getDouble(29 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPointerPanY(ByteBuffer buffer) {
    return buffer.getDouble(30 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPointerPanDeltaX(ByteBuffer buffer) {
    return buffer.getDouble(31 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readPointerPanDeltaY(ByteBuffer buffer) {
    return buffer.getDouble(32 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readScale(ByteBuffer buffer) {
    return buffer.getDouble(33 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private double readRotation(ByteBuffer buffer) {
    return buffer.getDouble(34 * AndroidTouchProcessor.BYTES_PER_FIELD);
  }

  private class MotionEventMocker {
    int pointerId;
    int source;
    int toolType;

    MotionEventMocker(int pointerId, int source, int toolType) {
      this.pointerId = pointerId;
      this.source = source;
      this.toolType = toolType;
    }

    MotionEvent mockEvent(int action, float x, float y, int buttonState) {
      return mockEvent(action, x, y, buttonState, x, y, x, y, x, x, y);
    }

    MotionEvent mockEvent(
        int action,
        float x,
        float y,
        int buttonState,
        float hScroll,
        float vScroll,
        float axisDistance,
        float axisTilt,
        float size,
        float toolMajor,
        float toolMinor) {
      MotionEvent event = mock(MotionEvent.class);
      when(event.getDevice()).thenReturn(null);
      when(event.getSource()).thenReturn(source);
      when(event.getEventTime()).thenReturn(eventTimeMilliseconds);
      when(event.getPointerCount()).thenReturn(1);
      when(event.getActionMasked()).thenReturn(action);
      final int actionIndex = 0;
      when(event.getActionIndex()).thenReturn(actionIndex);
      when(event.getButtonState()).thenReturn(buttonState);
      when(event.getPointerId(actionIndex)).thenReturn(pointerId);
      when(event.getX(actionIndex)).thenReturn(x);
      when(event.getY(actionIndex)).thenReturn(y);
      when(event.getToolType(actionIndex)).thenReturn(toolType);
      when(event.isFromSource(InputDevice.SOURCE_CLASS_POINTER)).thenReturn(true);
      when(event.isFromSource(InputDevice.SOURCE_MOUSE))
          .thenReturn((source & InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE);
      when(event.isFromSource(InputDevice.SOURCE_TOUCHPAD))
          .thenReturn((source & InputDevice.SOURCE_TOUCHPAD) == InputDevice.SOURCE_TOUCHPAD);
      when(event.getAxisValue(MotionEvent.AXIS_HSCROLL, pointerId)).thenReturn(hScroll);
      when(event.getAxisValue(MotionEvent.AXIS_VSCROLL, pointerId)).thenReturn(vScroll);
      when(event.getAxisValue(MotionEvent.AXIS_DISTANCE, pointerId)).thenReturn(axisDistance);
      when(event.getAxisValue(MotionEvent.AXIS_TILT, pointerId)).thenReturn(axisTilt);
      when(event.getPressure(actionIndex)).thenReturn(pressure);
      when(event.getSize(actionIndex)).thenReturn(size);
      when(event.getToolMajor(actionIndex)).thenReturn(toolMajor);
      when(event.getToolMinor(actionIndex)).thenReturn(toolMinor);
      return event;
    }
  }

  @Test
  public void normalTouch() {
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_TOUCHSCREEN, MotionEvent.TOOL_TYPE_FINGER);
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0));
    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_MOVE, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(10.0, readPointerPhysicalX(packet));
    assertEquals(5.0, readPointerPhysicalY(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_UP, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(10.0, readPointerPhysicalX(packet));
    assertEquals(5.0, readPointerPhysicalY(packet));
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(packet, 1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKindForPointer(packet, 1));
    assertEquals(
        AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKindForPointer(packet, 1));
    assertEquals(10.0, readPointerPhysicalXForPointer(packet, 1));
    assertEquals(5.0, readPointerPhysicalYForPointer(packet, 1));
    // Expect two pointer changes - the original UP and the synthesized REMOVE.
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT * 2,
        packet.capacity());
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void trackpadGesture() {
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0));
    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_START, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_MOVE, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_UPDATE, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    assertEquals(10.0, readPointerPanX(packet));
    assertEquals(5.0, readPointerPanY(packet));
    // Always zero.
    assertEquals(0.0, readPointerPanDeltaX(packet));
    assertEquals(0.0, readPointerPanDeltaY(packet));
    assertEquals(0.0, readRotation(packet));
    // Always 1.
    assertEquals(1.0, readScale(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_UP, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_END, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void mouse() {
    MotionEventMocker mocker =
        new MotionEventMocker(2, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 1));
    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_MOVE, 10.0f, 5.0f, 1));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(10.0, readPointerPhysicalX(packet));
    assertEquals(5.0, readPointerPhysicalY(packet));
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_UP, 10.0f, 5.0f, 1));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(10.0, readPointerPhysicalX(packet));
    assertEquals(5.0, readPointerPhysicalY(packet));
    // Ensure that we don't send a synthesized remove when using a mouse.
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
        packet.capacity());
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void unexpectedMaskedAction() {
    // Regression test for https://github.com/flutter/flutter/issues/111068
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_STYLUS, MotionEvent.TOOL_TYPE_STYLUS);
    // ACTION_BUTTON_PRESS is not handled by AndroidTouchProcessor, nothing should be dispatched.
    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_BUTTON_PRESS, 0.0f, 0.0f, 0));
    verify(mockRenderer, never()).dispatchPointerDataPacket(ByteBuffer.allocate(0), 0);
  }

  @Test
  @Config(minSdk = API_LEVELS.API_26)
  public void scrollWheelAbove26() {
    // Pointer id must be zero to match actionIndex in mocked event.
    final int pointerId = 0;
    MotionEventMocker mocker =
        new MotionEventMocker(
            pointerId, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final float horizontalScrollValue = -1f;
    final float verticalScrollValue = .5f;
    final Context context = ApplicationProvider.getApplicationContext();
    final double horizontalScaleFactor =
        ViewConfiguration.get(context).getScaledHorizontalScrollFactor();
    final double verticalScaleFactor =
        ViewConfiguration.get(context).getScaledVerticalScrollFactor();
    // Zero verticalScaleFactor will cause this test to miss bugs.
    assertTrue("zero horizontal scale factor", horizontalScaleFactor != 0);
    assertTrue("zero vertical scale factor", verticalScaleFactor != 0);

    final MotionEvent event =
        mocker.mockEvent(
            MotionEvent.ACTION_SCROLL,
            0.0f,
            0.0f,
            1,
            horizontalScrollValue,
            verticalScrollValue,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f);
    boolean handled = touchProcessor.onGenericMotionEvent(event, context);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    assertEquals(-horizontalScrollValue * horizontalScaleFactor, readScrollDeltaX(packet));
    assertEquals(-verticalScrollValue * verticalScaleFactor, readScrollDeltaY(packet));
    verify(event).getAxisValue(MotionEvent.AXIS_HSCROLL, pointerId);
    verify(event).getAxisValue(MotionEvent.AXIS_VSCROLL, pointerId);

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  @Config(sdk = API_LEVELS.API_25)
  public void scrollWheelBelow26() {
    // Pointer id must be zero to match actionIndex in mocked event.
    final int pointerId = 0;
    MotionEventMocker mocker =
        new MotionEventMocker(
            pointerId, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final float horizontalScrollValue = -1f;
    final float verticalScrollValue = .5f;
    final Context context = ApplicationProvider.getApplicationContext();

    final MotionEvent event =
        mocker.mockEvent(
            MotionEvent.ACTION_SCROLL,
            0.0f,
            0.0f,
            1,
            horizontalScrollValue,
            verticalScrollValue,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f);
    boolean handled = touchProcessor.onGenericMotionEvent(event, context);
    assertTrue(handled);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    // Magic number from roboletric's theme.
    final double magicScrollFactor = 64;
    assertEquals(-horizontalScrollValue * magicScrollFactor, readScrollDeltaX(packet));
    assertEquals(-verticalScrollValue * magicScrollFactor, readScrollDeltaY(packet));
    verify(event).getAxisValue(MotionEvent.AXIS_HSCROLL, pointerId);
    verify(event).getAxisValue(MotionEvent.AXIS_VSCROLL, pointerId);

    // Trigger default values.
    touchProcessor.onGenericMotionEvent(event, null);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();

    assertEquals(
        (double) -horizontalScrollValue * AndroidTouchProcessor.DEFAULT_HORIZONTAL_SCROLL_FACTOR,
        readScrollDeltaX(packet));
    assertEquals(
        (double) -verticalScrollValue * AndroidTouchProcessor.DEFAULT_VERTICAL_SCROLL_FACTOR,
        readScrollDeltaY(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void timeStamp() {
    final int pointerId = 0;
    MotionEventMocker mocker =
        new MotionEventMocker(
            pointerId, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);

    final MotionEvent event = mocker.mockEvent(MotionEvent.ACTION_SCROLL, 1f, 1f, 1);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    assertEquals(TimeUnit.MILLISECONDS.toMicros(eventTimeMilliseconds), readTimeStamp(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void samePointerIdWithDifferentToolTypes_mapsToUniqueDevice() {
    final int pointerId = 2;
    MotionEventMocker mouseMocker =
        new MotionEventMocker(
            pointerId, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    MotionEventMocker fingerMocker =
        new MotionEventMocker(
            pointerId, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_FINGER);

    InOrder inOrder = inOrder(mockRenderer);

    final MotionEvent mouseEvent = mouseMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 1f, 1f, 1);
    touchProcessor.onTouchEvent(mouseEvent);

    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer mousePacket = packetCaptor.getValue();

    final MotionEvent fingerEvent = fingerMocker.mockEvent(MotionEvent.ACTION_DOWN, 1f, 1f, 1);
    touchProcessor.onTouchEvent(fingerEvent);

    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer fingerPacket = packetCaptor.getValue();

    assertNotEquals(readDevice(mousePacket), readDevice(fingerPacket));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void physicalXPhysicalY() {
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final float x = 10.0f;
    final float y = 20.0f;
    final MotionEvent event = mocker.mockEvent(MotionEvent.ACTION_DOWN, x, y, 0);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    assertEquals((double) x, readPointerPhysicalX(packet));
    assertEquals((double) y, readPointerPhysicalY(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void obscured() {
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final MotionEvent event = mocker.mockEvent(MotionEvent.ACTION_DOWN, 10.0f, 20.0f, 0);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    // Always zero.
    assertEquals(0.0, readObscured(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void synthesized() {
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final MotionEvent event = mocker.mockEvent(MotionEvent.ACTION_DOWN, 10.0f, 20.0f, 0);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    // Always zero.
    assertEquals(0.0, readSynthesized(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void pressure() {
    MotionEventMocker mocker =
        new MotionEventMocker(1, InputDevice.SOURCE_CLASS_POINTER, MotionEvent.TOOL_TYPE_MOUSE);
    final MotionEvent event = mocker.mockEvent(MotionEvent.ACTION_DOWN, 10.0f, 20.0f, 0);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    // Always zero.
    assertEquals((double) pressure, readPressure(packet));
    // Verify default range with null device.
    assertEquals(0.0, readPressureMin(packet));
    assertEquals(1.0, readPressureMax(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void stylusDistance() {
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_STYLUS, MotionEvent.TOOL_TYPE_STYLUS);
    final float distance = 10.0f;
    final float tilt = 20.0f;
    final MotionEvent event =
        mocker.mockEvent(
            MotionEvent.ACTION_DOWN,
            0.0f,
            0.0f,
            MotionEvent.BUTTON_STYLUS_PRIMARY,
            0.0f,
            0.0f,
            distance,
            tilt,
            0.0f,
            0.0f,
            0.0f);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.STYLUS, readPointerDeviceKind(packet));
    assertEquals((double) distance, readDistance(packet));
    // Always zero.
    assertEquals(0.0, readDistanceMax(packet));
    assertEquals((double) tilt, readStylusTilt(packet));
    assertEquals(enginePrimaryStylusButton, readButtons(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void sizeAndRadius() {
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_STYLUS, MotionEvent.TOOL_TYPE_STYLUS);
    final float size = 10.0f;
    final float radiusMajor = 20.0f;
    final float radiusMinor = 30.0f;
    final MotionEvent event =
        mocker.mockEvent(
            MotionEvent.ACTION_DOWN,
            0.0f,
            0.0f,
            0,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            size,
            radiusMajor,
            radiusMinor);
    boolean handled = touchProcessor.onTouchEvent(event);

    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();

    verify(event).getSize(0);
    verify(event).getToolMajor(0);
    verify(event).getToolMinor(0);

    assertEquals((double) size, readSize(packet));
    assertEquals((double) radiusMajor, readRadiusMajor(packet));
    assertEquals((double) radiusMinor, readRadiusMinor(packet));
    // Always zero.
    assertEquals(0.0, readRadiusMin(packet));
    assertEquals(0.0, readRadiusMax(packet));

    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void unexpectedPointerChange() {
    // Regression test for https://github.com/flutter/flutter/issues/129765
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);

    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_DOWN, 0.0f, 0.0f, 0));
    InOrder inOrder = inOrder(mockRenderer);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_START, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));

    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_MOVE, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_UPDATE, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    assertEquals(10.0, readPointerPanX(packet));
    assertEquals(5.0, readPointerPanY(packet));

    touchProcessor.onGenericMotionEvent(
        mocker.mockEvent(MotionEvent.ACTION_SCROLL, 0.0f, 0.0f, 0),
        ApplicationProvider.getApplicationContext());
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    packet.rewind();
    while (packet.hasRemaining()) {
      assertEquals(0, packet.get());
    }

    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_UP, 10.0f, 5.0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.PAN_ZOOM_END, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TRACKPAD, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(0.0, readPointerPhysicalX(packet));
    assertEquals(0.0, readPointerPhysicalY(packet));
    inOrder.verifyNoMoreInteractions();
  }

  private MotionEvent obtainPointerEvent(
      int action,
      int source,
      int toolType,
      int pointerCount,
      int[] pointerIds,
      float[] xs,
      float[] ys,
      int buttonState) {
    MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[pointerCount];
    MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[pointerCount];
    for (int i = 0; i < pointerCount; i++) {
      props[i] = new MotionEvent.PointerProperties();
      props[i].id = pointerIds[i];
      props[i].toolType = toolType;
      coords[i] = new MotionEvent.PointerCoords();
      coords[i].x = xs[i];
      coords[i].y = ys[i];
      coords[i].pressure = buttonState != 0 ? 1.0f : 0.0f;
    }
    return MotionEvent.obtain(
        eventTimeMilliseconds,
        eventTimeMilliseconds,
        action,
        pointerCount,
        props,
        coords,
        /* metaState= */ 0,
        buttonState,
        /* xPrecision= */ 1.0f,
        /* yPrecision= */ 1.0f,
        /* deviceId= */ 1,
        /* edgeFlags= */ 0,
        source,
        /* flags= */ 0);
  }

  private MotionEvent obtainTouchpadEvent(
      int action, int pointerCount, int[] pointerIds, float[] xs, float[] ys, int buttonState) {
    return obtainPointerEvent(
        action,
        InputDevice.SOURCE_MOUSE,
        MotionEvent.TOOL_TYPE_FINGER,
        pointerCount,
        pointerIds,
        xs,
        ys,
        buttonState);
  }

  @Test
  public void touchpadHover_dispatchesAsMouse() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEvent hoverEvent =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {42.0f},
            new float[] {84.0f},
            0);
    try {
      assertTrue(touchProcessor.onGenericMotionEvent(hoverEvent, context));
    } finally {
      hoverEvent.recycle();
    }

    verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packet));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(packet));
    assertEquals(AndroidTouchProcessor.PointerSignalKind.NONE, readPointerSignalKind(packet));
    assertEquals(42.0, readPointerPhysicalX(packet));
    assertEquals(84.0, readPointerPhysicalY(packet));
    assertEquals(0L, readButtons(packet));
  }

  @Test
  public void touchpadClickDragAndRelease_staysMouseWithSameDeviceAsHover() {
    final Context context = ApplicationProvider.getApplicationContext();
    InOrder inOrder = inOrder(mockRenderer);

    MotionEvent hoverBefore =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            0);
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent move =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {30f},
            new float[] {40f},
            MotionEvent.BUTTON_PRIMARY);
    // Android clears buttonState in ACTION_BUTTON_RELEASE immediately before ACTION_UP.
    MotionEvent up =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {30f}, new float[] {40f}, 0);
    MotionEvent hoverAfter =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {60f},
            0);

    try {
      assertTrue(touchProcessor.onGenericMotionEvent(hoverBefore, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer hoverBeforePacket = packetCaptor.getValue();
      long touchpadMouseDevice = readDevice(hoverBeforePacket);
      assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(hoverBeforePacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(hoverBeforePacket));

      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer downPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(downPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(downPacket));
      assertEquals(touchpadMouseDevice, readDevice(downPacket));
      assertEquals(MotionEvent.BUTTON_PRIMARY, readButtons(downPacket));

      touchProcessor.onTouchEvent(move);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer movePacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(movePacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(movePacket));
      assertEquals(touchpadMouseDevice, readDevice(movePacket));
      assertEquals(MotionEvent.BUTTON_PRIMARY, readButtons(movePacket));

      touchProcessor.onTouchEvent(up);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
      assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
      assertEquals(touchpadMouseDevice, readDevice(upPacket));
      assertEquals(0L, readButtons(upPacket));
      // Must NOT synthesize REMOVE on touchpad mouse release (cursor remains hovering).
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          upPacket.capacity());

      assertTrue(touchProcessor.onGenericMotionEvent(hoverAfter, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer hoverAfterPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(hoverAfterPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(hoverAfterPacket));
      assertEquals(touchpadMouseDevice, readDevice(hoverAfterPacket));
      inOrder.verifyNoMoreInteractions();
    } finally {
      hoverBefore.recycle();
      down.recycle();
      move.recycle();
      up.recycle();
      hoverAfter.recycle();
    }
  }

  @Test
  public void touchpadSecondaryClick_preservesSecondaryButton() {
    InOrder inOrder = inOrder(mockRenderer);
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {15f},
            new float[] {25f},
            MotionEvent.BUTTON_SECONDARY);
    MotionEvent up =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {15f}, new float[] {25f}, 0);
    try {
      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer downPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(downPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(downPacket));
      assertEquals(MotionEvent.BUTTON_SECONDARY, readButtons(downPacket));

      touchProcessor.onTouchEvent(up);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
      assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
      assertEquals(0L, readButtons(upPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          upPacket.capacity());
      inOrder.verifyNoMoreInteractions();
    } finally {
      down.recycle();
      up.recycle();
    }
  }

  @Test
  public void touchpadCancel_dispatchesAsMouseAndClearsActiveState() {
    InOrder inOrder = inOrder(mockRenderer);
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent cancel =
        obtainTouchpadEvent(
            MotionEvent.ACTION_CANCEL, 1, new int[] {0}, new float[] {10f}, new float[] {10f}, 0);
    MotionEvent swipeDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN, 1, new int[] {0}, new float[] {10f}, new float[] {10f}, 0);
    try {
      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long mouseDevice = readDevice(packetCaptor.getValue());

      touchProcessor.onTouchEvent(cancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer cancelPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.CANCEL, readPointerChange(cancelPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(cancelPacket));
      assertEquals(mouseDevice, readDevice(cancelPacket));

      // A subsequent buttonless touchpad gesture must be treated as TOUCH, not MOUSE.
      touchProcessor.onTouchEvent(swipeDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer swipeDownPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(swipeDownPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(swipeDownPacket));
      assertNotEquals(mouseDevice, readDevice(swipeDownPacket));
      inOrder.verifyNoMoreInteractions();
    } finally {
      down.recycle();
      cancel.recycle();
      swipeDown.recycle();
    }
  }

  @Test
  @TargetApi(API_LEVELS.API_34)
  @Config(minSdk = API_LEVELS.API_34)
  public void touchpadTwoFingerSwipe_staysTouchWithDistinctDeviceFromHover() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    InOrder inOrder = inOrder(mockRenderer);

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 10f, 10f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    long hoverDevice = readDevice(packetCaptor.getValue());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKind(packetCaptor.getValue()));

    MotionEvent down = mocker.mockEvent(MotionEvent.ACTION_DOWN, 10f, 10f, 0);
    when(down.getClassification()).thenReturn(MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE);
    MotionEvent move = mocker.mockEvent(MotionEvent.ACTION_MOVE, 10f, 40f, 0);
    when(move.getClassification()).thenReturn(MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE);
    MotionEvent up = mocker.mockEvent(MotionEvent.ACTION_UP, 10f, 40f, 0);
    when(up.getClassification()).thenReturn(MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE);

    touchProcessor.onTouchEvent(down);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer downPacket = packetCaptor.getValue();
    long touchDevice = readDevice(downPacket);
    assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(downPacket));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(downPacket));
    assertNotEquals(hoverDevice, touchDevice);

    touchProcessor.onTouchEvent(move);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer movePacket = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(movePacket));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(movePacket));
    assertEquals(touchDevice, readDevice(movePacket));

    touchProcessor.onTouchEvent(up);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer upPacket = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(upPacket));
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(upPacket, 1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.TOUCH,
        readPointerDeviceKindForPointer(upPacket, 1));
    assertEquals(touchDevice, readDevice(upPacket));

    // Subsequent hover still maps to the untouched touchpad mouse device ID.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 20f, 20f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(hoverDevice, readDevice(packetCaptor.getValue()));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKind(packetCaptor.getValue()));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void touchpadPinch_staysTouchAndNotHijackedByOngoingPans() {
    final Context context = ApplicationProvider.getApplicationContext();
    InOrder inOrder = inOrder(mockRenderer);

    MotionEvent hover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {100f},
            new float[] {100f},
            0);
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN, 1, new int[] {0}, new float[] {50f}, new float[] {100f}, 0);
    MotionEvent pointerDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_POINTER_DOWN | (1 << MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            2,
            new int[] {0, 1},
            new float[] {50f, 150f},
            new float[] {100f, 100f},
            0);
    MotionEvent move =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            2,
            new int[] {0, 1},
            new float[] {30f, 170f},
            new float[] {100f, 100f},
            0);
    MotionEvent pointerUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_POINTER_UP | (1 << MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            2,
            new int[] {0, 1},
            new float[] {30f, 170f},
            new float[] {100f, 100f},
            0);
    MotionEvent up =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {30f}, new float[] {100f}, 0);

    try {
      assertTrue(touchProcessor.onGenericMotionEvent(hover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long hoverDevice = readDevice(packetCaptor.getValue());

      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer downPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(downPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(downPacket));
      assertNotEquals(hoverDevice, readDevice(downPacket));

      touchProcessor.onTouchEvent(pointerDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer pointerDownPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(pointerDownPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(pointerDownPacket));

      touchProcessor.onTouchEvent(move);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer movePacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.MOVE, readPointerChangeForPointer(movePacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.MOVE, readPointerChangeForPointer(movePacket, 1));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKindForPointer(movePacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKindForPointer(movePacket, 1));

      touchProcessor.onTouchEvent(pointerUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer pointerUpPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.MOVE,
          readPointerChangeForPointer(pointerUpPacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.UP, readPointerChangeForPointer(pointerUpPacket, 1));
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE,
          readPointerChangeForPointer(pointerUpPacket, 2));

      touchProcessor.onTouchEvent(up);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.UP, readPointerChangeForPointer(upPacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(upPacket, 1));
      inOrder.verifyNoMoreInteractions();
    } finally {
      hover.recycle();
      down.recycle();
      pointerDown.recycle();
      move.recycle();
      pointerUp.recycle();
      up.recycle();
    }
  }

  @Test
  @Config(sdk = API_LEVELS.API_33)
  public void touchpadPreApi34HoverAndButtonlessSwipe_haveDistinctDevices() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    InOrder inOrder = inOrder(mockRenderer);

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 5f, 5f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    long hoverDevice = readDevice(packetCaptor.getValue());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKind(packetCaptor.getValue()));

    touchProcessor.onTouchEvent(mocker.mockEvent(MotionEvent.ACTION_DOWN, 5f, 5f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer downPacket = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(downPacket));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(downPacket));
    assertNotEquals(hoverDevice, readDevice(downPacket));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void touchpadAndPhysicalMouse_handoffRemovesIdleCursorBidirectionally() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEventMocker touchpadMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    MotionEventMocker mouseMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    InOrder inOrder = inOrder(mockRenderer);

    // 1. Touchpad hovers over Region A at (10, 20).
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 10f, 20f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer touchpadPacket1 = packetCaptor.getValue();
    int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
    assertEquals(singlePointerBytes, touchpadPacket1.capacity());
    long touchpadDevice = readDevice(touchpadPacket1);
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(touchpadPacket1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(touchpadPacket1));

    // 2. Physical mouse hovers over Region B at (100, 200): removes idle touchpad cursor at
    // (10, 20) first so Region A exits before Region B enters.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mouseMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 100f, 200f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer mousePacket = packetCaptor.getValue();
    assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
    assertEquals(singlePointerBytes * 2, mousePacket.capacity());
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(mousePacket, 0));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKindForPointer(mousePacket, 0));
    assertEquals(touchpadDevice, readDeviceForPointer(mousePacket, 0));
    assertEquals(10.0, readPointerPhysicalXForPointer(mousePacket, 0));
    assertEquals(20.0, readPointerPhysicalYForPointer(mousePacket, 0));
    assertEquals(1L, readSynthesizedLongForPointer(mousePacket, 0));

    long mouseDevice = readDeviceForPointer(mousePacket, 1);
    assertNotEquals(touchpadDevice, mouseDevice);
    assertEquals(
        AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(mousePacket, 1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKindForPointer(mousePacket, 1));
    assertEquals(100.0, readPointerPhysicalXForPointer(mousePacket, 1));
    assertEquals(200.0, readPointerPhysicalYForPointer(mousePacket, 1));
    assertEquals(0L, readSynthesizedLongForPointer(mousePacket, 1));

    // 3. Touchpad hovers back at (30, 40): removes idle physical mouse cursor at (100, 200).
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 30f, 40f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer touchpadPacket2 = packetCaptor.getValue();
    assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
    assertEquals(singlePointerBytes * 2, touchpadPacket2.capacity());
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE,
        readPointerChangeForPointer(touchpadPacket2, 0));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKindForPointer(touchpadPacket2, 0));
    assertEquals(mouseDevice, readDeviceForPointer(touchpadPacket2, 0));
    assertEquals(100.0, readPointerPhysicalXForPointer(touchpadPacket2, 0));
    assertEquals(200.0, readPointerPhysicalYForPointer(touchpadPacket2, 0));
    assertEquals(1L, readSynthesizedLongForPointer(touchpadPacket2, 0));

    assertEquals(
        AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(touchpadPacket2, 1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKindForPointer(touchpadPacket2, 1));
    assertEquals(touchpadDevice, readDeviceForPointer(touchpadPacket2, 1));
    assertEquals(30.0, readPointerPhysicalXForPointer(touchpadPacket2, 1));
    assertEquals(40.0, readPointerPhysicalYForPointer(touchpadPacket2, 1));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void touchpadAndPhysicalMouse_handoffDoesNotRemoveLiveDrag() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEventMocker touchpadMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    MotionEventMocker mouseMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    InOrder inOrder = inOrder(mockRenderer);

    // Physical mouse starts a drag; touchpad hover must NOT remove the live mouse drag.
    touchProcessor.onTouchEvent(
        mouseMocker.mockEvent(MotionEvent.ACTION_DOWN, 10f, 10f, MotionEvent.BUTTON_PRIMARY));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    long mouseDevice = readDevice(packetCaptor.getValue());

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 50f, 60f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer touchpadHover = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
        touchpadHover.capacity());
    long touchpadDevice = readDevice(touchpadHover);
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(touchpadHover));
    assertNotEquals(mouseDevice, touchpadDevice);

    // Physical mouse finishes drag (removing idle touchpad hover before UP).
    touchProcessor.onTouchEvent(mouseMocker.mockEvent(MotionEvent.ACTION_UP, 20f, 20f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer mouseUp = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT * 2,
        mouseUp.capacity());
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(mouseUp, 0));
    assertEquals(touchpadDevice, readDeviceForPointer(mouseUp, 0));
    assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChangeForPointer(mouseUp, 1));
    assertEquals(mouseDevice, readDeviceForPointer(mouseUp, 1));

    // Reverse: touchpad starts a drag (removing idle physical mouse); physical mouse hover must
    // NOT remove the live touchpad drag.
    touchProcessor.onTouchEvent(
        touchpadMocker.mockEvent(MotionEvent.ACTION_DOWN, 30f, 30f, MotionEvent.BUTTON_PRIMARY));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer touchpadDown = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT * 2,
        touchpadDown.capacity());
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(touchpadDown, 0));
    assertEquals(mouseDevice, readDeviceForPointer(touchpadDown, 0));
    assertEquals(
        AndroidTouchProcessor.PointerChange.DOWN, readPointerChangeForPointer(touchpadDown, 1));
    assertEquals(touchpadDevice, readDeviceForPointer(touchpadDown, 1));

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mouseMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 70f, 80f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer mouseHover = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
        mouseHover.capacity());
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(mouseHover));
    assertEquals(mouseDevice, readDevice(mouseHover));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void capturedTouchpadHoverIgnoredAndTouchscreenHoverStaysTouch() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEvent capturedTouchpad =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_TOUCHPAD,
            MotionEvent.TOOL_TYPE_FINGER,
            1,
            new int[] {0},
            new float[] {1f},
            new float[] {1f},
            0);
    MotionEvent touchscreen =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_TOUCHSCREEN,
            MotionEvent.TOOL_TYPE_FINGER,
            1,
            new int[] {0},
            new float[] {2f},
            new float[] {2f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      // SOURCE_TOUCHPAD is not SOURCE_CLASS_POINTER, so generic hover events are ignored.
      assertFalse(touchProcessor.onGenericMotionEvent(capturedTouchpad, context));
      inOrder.verifyNoMoreInteractions();

      assertTrue(touchProcessor.onGenericMotionEvent(touchscreen, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKind(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      capturedTouchpad.recycle();
      touchscreen.recycle();
    }
  }

  @Test
  public void physicalMouseCancel_doesNotClearActiveTouchpadButtonState() {
    MotionEvent touchpadDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent mouseCancel =
        obtainPointerEvent(
            MotionEvent.ACTION_CANCEL,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {50f},
            0);
    MotionEvent touchpadMove =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {20f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent touchpadUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {20f}, new float[] {20f}, 0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      touchProcessor.onTouchEvent(touchpadDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long touchpadDevice = readDevice(packetCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(mouseCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer cancelPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.CANCEL, readPointerChange(cancelPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(cancelPacket));
      assertNotEquals(touchpadDevice, readDevice(cancelPacket));

      touchProcessor.onTouchEvent(touchpadMove);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer movePacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(movePacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(movePacket));
      assertEquals(touchpadDevice, readDevice(movePacket));

      touchProcessor.onTouchEvent(touchpadUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
      assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
      assertEquals(touchpadDevice, readDevice(upPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          upPacket.capacity());
      inOrder.verifyNoMoreInteractions();
    } finally {
      touchpadDown.recycle();
      mouseCancel.recycle();
      touchpadMove.recycle();
      touchpadUp.recycle();
    }
  }

  @Test
  public void concurrentTouchscreenAndHeldTouchpadButton_sameRawPointerId() {
    MotionEvent touchpadDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent touchDown =
        obtainPointerEvent(
            MotionEvent.ACTION_DOWN,
            InputDevice.SOURCE_TOUCHSCREEN,
            MotionEvent.TOOL_TYPE_FINGER,
            1,
            new int[] {0},
            new float[] {200f},
            new float[] {300f},
            0);
    MotionEvent touchUp =
        obtainPointerEvent(
            MotionEvent.ACTION_UP,
            InputDevice.SOURCE_TOUCHSCREEN,
            MotionEvent.TOOL_TYPE_FINGER,
            1,
            new int[] {0},
            new float[] {200f},
            new float[] {300f},
            0);
    MotionEvent touchpadMove =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {25f},
            new float[] {25f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent touchpadUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {25f}, new float[] {25f}, 0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      touchProcessor.onTouchEvent(touchpadDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long touchpadDevice = readDevice(packetCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(touchDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long touchDevice = readDevice(packetCaptor.getValue());
      assertNotEquals(touchpadDevice, touchDevice);
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKind(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(touchUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer touchUpPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(touchUpPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH, readPointerDeviceKind(touchUpPacket));
      assertEquals(touchDevice, readDevice(touchUpPacket));
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE,
          readPointerChangeForPointer(touchUpPacket, 1));

      touchProcessor.onTouchEvent(touchpadMove);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));
      assertEquals(touchpadDevice, readDevice(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(touchpadUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer touchpadUpPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(touchpadUpPacket));
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(touchpadUpPacket));
      assertEquals(touchpadDevice, readDevice(touchpadUpPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          touchpadUpPacket.capacity());
      inOrder.verifyNoMoreInteractions();
    } finally {
      touchpadDown.recycle();
      touchDown.recycle();
      touchUp.recycle();
      touchpadMove.recycle();
      touchpadUp.recycle();
    }
  }

  @Test
  public void touchpadChordedButtons_preservesBitmaskAndStaysMouseThroughRelease() {
    int chord = MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY;
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent moveChord =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE, 1, new int[] {0}, new float[] {15f}, new float[] {25f}, chord);
    MotionEvent moveSecondary =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {20f},
            new float[] {30f},
            MotionEvent.BUTTON_SECONDARY);
    MotionEvent up =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {20f}, new float[] {30f}, 0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long device = readDevice(packetCaptor.getValue());
      assertEquals(MotionEvent.BUTTON_PRIMARY, readButtons(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(moveChord);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));
      assertEquals(device, readDevice(packetCaptor.getValue()));
      assertEquals(chord, readButtons(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(moveSecondary);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));
      assertEquals(device, readDevice(packetCaptor.getValue()));
      assertEquals(MotionEvent.BUTTON_SECONDARY, readButtons(packetCaptor.getValue()));

      touchProcessor.onTouchEvent(up);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
      assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
      assertEquals(device, readDevice(upPacket));
      assertEquals(0L, readButtons(upPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          upPacket.capacity());
      inOrder.verifyNoMoreInteractions();
    } finally {
      down.recycle();
      moveChord.recycle();
      moveSecondary.recycle();
      up.recycle();
    }
  }

  @Test
  public void touchpadBackOrForwardOnlyDown_staysTouchWhilePrimaryBackChordIsMouse() {
    MotionEvent backDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_BACK);
    MotionEvent backUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {10f}, new float[] {10f}, 0);
    MotionEvent forwardDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_FORWARD);
    MotionEvent forwardUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {10f}, new float[] {10f}, 0);
    int primaryAndBack = MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_BACK;
    MotionEvent chordDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            primaryAndBack);
    MotionEvent chordUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {10f}, new float[] {10f}, 0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      touchProcessor.onTouchEvent(backDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKind(packetCaptor.getValue()));
      touchProcessor.onTouchEvent(backUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE,
          readPointerChangeForPointer(packetCaptor.getValue(), 1));

      touchProcessor.onTouchEvent(forwardDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.TOUCH,
          readPointerDeviceKind(packetCaptor.getValue()));
      touchProcessor.onTouchEvent(forwardUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE,
          readPointerChangeForPointer(packetCaptor.getValue(), 1));

      touchProcessor.onTouchEvent(chordDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          readPointerDeviceKind(packetCaptor.getValue()));
      assertEquals(primaryAndBack, readButtons(packetCaptor.getValue()));
      touchProcessor.onTouchEvent(chordUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer chordUpPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(chordUpPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          chordUpPacket.capacity());
      inOrder.verifyNoMoreInteractions();
    } finally {
      backDown.recycle();
      backUp.recycle();
      forwardDown.recycle();
      forwardUp.recycle();
      chordDown.recycle();
      chordUp.recycle();
    }
  }

  @Test
  public void touchpadInterleavedButtonPressAndRelease_returnFalseWithoutDispatching() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEvent hoverBefore =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            0);
    MotionEvent down =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent buttonPress =
        obtainTouchpadEvent(
            MotionEvent.ACTION_BUTTON_PRESS,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent move =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {30f},
            new float[] {40f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent buttonRelease =
        obtainTouchpadEvent(
            MotionEvent.ACTION_BUTTON_RELEASE,
            1,
            new int[] {0},
            new float[] {30f},
            new float[] {40f},
            0);
    MotionEvent up =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {30f}, new float[] {40f}, 0);
    MotionEvent hoverAfter =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {60f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      assertTrue(touchProcessor.onGenericMotionEvent(hoverBefore, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long device = readDevice(packetCaptor.getValue());

      touchProcessor.onTouchEvent(down);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(packetCaptor.getValue()));

      assertFalse(touchProcessor.onGenericMotionEvent(buttonPress, context));
      inOrder.verifyNoMoreInteractions();

      touchProcessor.onTouchEvent(move);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerChange.MOVE, readPointerChange(packetCaptor.getValue()));
      assertEquals(device, readDevice(packetCaptor.getValue()));

      assertFalse(touchProcessor.onGenericMotionEvent(buttonRelease, context));
      inOrder.verifyNoMoreInteractions();

      touchProcessor.onTouchEvent(up);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      ByteBuffer upPacket = packetCaptor.getValue();
      assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
      assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
      assertEquals(device, readDevice(upPacket));
      assertEquals(
          AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
          upPacket.capacity());

      assertTrue(touchProcessor.onGenericMotionEvent(hoverAfter, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      assertEquals(device, readDevice(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      hoverBefore.recycle();
      down.recycle();
      buttonPress.recycle();
      move.recycle();
      buttonRelease.recycle();
      up.recycle();
      hoverAfter.recycle();
    }
  }

  @Test
  public void touchpadScrollAndTouchscreenCancel_doNotClearActiveTouchpadButtonState() {
    final Context context = ApplicationProvider.getApplicationContext();
    MotionEventMocker touchpad =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    MotionEventMocker touchscreen =
        new MotionEventMocker(0, InputDevice.SOURCE_TOUCHSCREEN, MotionEvent.TOOL_TYPE_FINGER);
    InOrder inOrder = inOrder(mockRenderer);

    touchProcessor.onTouchEvent(
        touchpad.mockEvent(MotionEvent.ACTION_DOWN, 10f, 10f, MotionEvent.BUTTON_PRIMARY));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    long mouseDevice = readDevice(packetCaptor.getValue());

    // Scroll while holding touchpad button down, plus an unrelated touchscreen ACTION_CANCEL.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpad.mockEvent(
                MotionEvent.ACTION_SCROLL,
                10f,
                10f,
                MotionEvent.BUTTON_PRIMARY,
                0f,
                -1f,
                0f,
                0f,
                0f,
                0f,
                0f),
            context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE,
        readPointerDeviceKind(packetCaptor.getValue()));
    assertEquals(mouseDevice, readDevice(packetCaptor.getValue()));

    touchProcessor.onTouchEvent(touchscreen.mockEvent(MotionEvent.ACTION_CANCEL, 0f, 0f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.TOUCH,
        readPointerDeviceKind(packetCaptor.getValue()));

    // Releasing the touchpad button must still stay MOUSE without synthesizing REMOVE.
    touchProcessor.onTouchEvent(touchpad.mockEvent(MotionEvent.ACTION_UP, 10f, 10f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    ByteBuffer upPacket = packetCaptor.getValue();
    assertEquals(AndroidTouchProcessor.PointerChange.UP, readPointerChange(upPacket));
    assertEquals(AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKind(upPacket));
    assertEquals(mouseDevice, readDevice(upPacket));
    assertEquals(
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT,
        upPacket.capacity());
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  @TargetApi(API_LEVELS.API_34)
  @Config(minSdk = API_LEVELS.API_34)
  public void touchpadGestureClassifications_stayTouchEvenWithButtonState() {
    MotionEventMocker mocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    InOrder inOrder = inOrder(mockRenderer);

    MotionEvent swipeDown =
        mocker.mockEvent(MotionEvent.ACTION_DOWN, 10f, 10f, MotionEvent.BUTTON_PRIMARY);
    when(swipeDown.getClassification()).thenReturn(MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE);
    touchProcessor.onTouchEvent(swipeDown);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.TOUCH,
        readPointerDeviceKind(packetCaptor.getValue()));

    MotionEvent pinchDown =
        mocker.mockEvent(MotionEvent.ACTION_DOWN, 10f, 10f, MotionEvent.BUTTON_PRIMARY);
    when(pinchDown.getClassification()).thenReturn(MotionEvent.CLASSIFICATION_PINCH);
    touchProcessor.onTouchEvent(pinchDown);
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.TOUCH,
        readPointerDeviceKind(packetCaptor.getValue()));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void twoProcessorsSharingRenderer_pvClickThenRootHoverEmitsRemoveAtScreenPos() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    AndroidTouchProcessor rootProcessor = new AndroidTouchProcessor(mockRenderer, false);
    AndroidTouchProcessor pvProcessor = new AndroidTouchProcessor(mockRenderer, true);
    Matrix pvTransform = new Matrix();
    pvTransform.setTranslate(40f, 60f);

    MotionEvent pvDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent pvUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {15f}, new float[] {25f}, 0);
    MotionEvent rootMouseHover =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {200f},
            new float[] {300f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      pvProcessor.onTouchEvent(pvDown, pvTransform);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      long touchpadDevice = readDevice(packetCaptor.getValue());

      pvProcessor.onTouchEvent(pvUp, pvTransform);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      // Root processor receives physical mouse hover: must retire touchpad cursor at its last
      // transformed screen coordinates (15 + 40 = 55, 25 + 60 = 85).
      assertTrue(rootProcessor.onGenericMotionEvent(rootMouseHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer packet = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(packet, 0));
      assertEquals(touchpadDevice, readDeviceForPointer(packet, 0));
      assertEquals(55.0, readPointerPhysicalXForPointer(packet, 0));
      assertEquals(85.0, readPointerPhysicalYForPointer(packet, 0));
      assertEquals(1L, readSynthesizedLongForPointer(packet, 0));

      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(packet, 1));
      assertNotEquals(touchpadDevice, readDeviceForPointer(packet, 1));
      assertEquals(200.0, readPointerPhysicalXForPointer(packet, 1));
      assertEquals(300.0, readPointerPhysicalYForPointer(packet, 1));
      inOrder.verifyNoMoreInteractions();
    } finally {
      pvDown.recycle();
      pvUp.recycle();
      rootMouseHover.recycle();
    }
  }

  @Test
  public void twoProcessorsSharingRenderer_noDuplicateRemoveAcrossRootAndPv() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    AndroidTouchProcessor rootProcessor = new AndroidTouchProcessor(mockRenderer, false);
    AndroidTouchProcessor pvProcessor = new AndroidTouchProcessor(mockRenderer, true);

    MotionEvent pvMouseDown =
        obtainPointerEvent(
            MotionEvent.ACTION_DOWN,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent pvMouseUp =
        obtainPointerEvent(
            MotionEvent.ACTION_UP,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            0);
    MotionEvent rootTouchpadHover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {60f},
            0);
    MotionEvent pvTouchpadDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {60f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent pvTouchpadUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {50f}, new float[] {60f}, 0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      pvProcessor.onTouchEvent(pvMouseDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long mouseDevice = readDevice(packetCaptor.getValue());

      pvProcessor.onTouchEvent(pvMouseUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      // Root touchpad hover retires physical mouse once.
      assertTrue(rootProcessor.onGenericMotionEvent(rootTouchpadHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer hoverPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(hoverPacket, 0));
      assertEquals(mouseDevice, readDeviceForPointer(hoverPacket, 0));
      long touchpadDevice = readDeviceForPointer(hoverPacket, 1);

      // Clicking PV with touchpad must NOT emit a duplicate REMOVE for physical mouse.
      pvProcessor.onTouchEvent(pvTouchpadDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.DOWN, readPointerChange(packetCaptor.getValue()));
      assertEquals(touchpadDevice, readDevice(packetCaptor.getValue()));

      pvProcessor.onTouchEvent(pvTouchpadUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.UP, readPointerChange(packetCaptor.getValue()));
      assertEquals(touchpadDevice, readDevice(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      pvMouseDown.recycle();
      pvMouseUp.recycle();
      rootTouchpadHover.recycle();
      pvTouchpadDown.recycle();
      pvTouchpadUp.recycle();
    }
  }

  @Test
  public void twoProcessorsSharingRenderer_liveDragOverPvProtectedFromRootHover() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    AndroidTouchProcessor rootProcessor = new AndroidTouchProcessor(mockRenderer, false);
    AndroidTouchProcessor pvProcessor = new AndroidTouchProcessor(mockRenderer, true);
    Matrix pvTransform = new Matrix();
    pvTransform.setTranslate(100f, 100f);

    MotionEvent pvMouseDown =
        obtainPointerEvent(
            MotionEvent.ACTION_DOWN,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent rootTouchpadHover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE, 1, new int[] {0}, new float[] {5f}, new float[] {6f}, 0);
    MotionEvent pvMouseMove =
        obtainPointerEvent(
            MotionEvent.ACTION_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {30f},
            new float[] {40f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent pvMouseUp =
        obtainPointerEvent(
            MotionEvent.ACTION_UP,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {30f},
            new float[] {40f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      pvProcessor.onTouchEvent(pvMouseDown, pvTransform);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      long mouseDevice = readDevice(packetCaptor.getValue());

      // Root touchpad hover must NOT remove the physical mouse while its PV drag is live.
      assertTrue(rootProcessor.onGenericMotionEvent(rootTouchpadHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      long touchpadDevice = readDevice(packetCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      assertNotEquals(mouseDevice, touchpadDevice);

      // PV drag move retires the idle touchpad hover at (5, 6) and continues MOVE cleanly.
      pvProcessor.onTouchEvent(pvMouseMove, pvTransform);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer movePacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(movePacket, 0));
      assertEquals(touchpadDevice, readDeviceForPointer(movePacket, 0));
      assertEquals(5.0, readPointerPhysicalXForPointer(movePacket, 0));
      assertEquals(6.0, readPointerPhysicalYForPointer(movePacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.MOVE, readPointerChangeForPointer(movePacket, 1));
      assertEquals(mouseDevice, readDeviceForPointer(movePacket, 1));

      pvProcessor.onTouchEvent(pvMouseUp, pvTransform);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.UP, readPointerChange(packetCaptor.getValue()));
      assertEquals(mouseDevice, readDevice(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      pvMouseDown.recycle();
      rootTouchpadHover.recycle();
      pvMouseMove.recycle();
      pvMouseUp.recycle();
    }
  }

  @Test
  public void hotRestartReset_clearsSharedMouseStateAndSuppressesStaleRemove() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    FlutterJNI mockJni = mock(FlutterJNI.class);
    FlutterRenderer realRenderer = new FlutterRenderer(mockJni);
    AndroidTouchProcessor rootProcessor = new AndroidTouchProcessor(realRenderer, false);
    AndroidTouchProcessor pvProcessor = new AndroidTouchProcessor(realRenderer, true);

    MotionEvent touchpadHover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            0);
    MotionEvent mouseHover =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {100f},
            new float[] {200f},
            0);
    InOrder inOrder = inOrder(mockJni);
    try {
      assertTrue(pvProcessor.onGenericMotionEvent(touchpadHover, context));
      inOrder
          .verify(mockJni)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      // Simulate Dart isolate hot restart resetting native PointerDataPacketConverter.
      AndroidTouchProcessor.clearStateForRenderer(realRenderer);

      // Next mouse hover must NOT emit a stale REMOVE for the pre-restart touchpad cursor.
      assertTrue(rootProcessor.onGenericMotionEvent(mouseHover, context));
      inOrder
          .verify(mockJni)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      touchpadHover.recycle();
      mouseHover.recycle();
    }
  }

  @Test
  public void pointerChangeRemove_clearsTrackedCursorAndNeverTriggersHandoff() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    MotionEvent touchpadHover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            0);
    MotionEvent mouseHover =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {80f},
            new float[] {90f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      assertTrue(touchProcessor.onGenericMotionEvent(touchpadHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      int touchpadDevice = (int) readDevice(packetCaptor.getValue());

      // PointerChange.REMOVE must never collect stale cursors on handoff.
      assertTrue(
          touchProcessor
              .collectStaleMouseCursorsForGenericMotionEvent(
                  mouseHover, 0, AndroidTouchProcessor.PointerChange.REMOVE)
              .isEmpty());

      // Simulating a downstream REMOVE of touchpadDevice clears it from tracking.
      touchProcessor.updateMouseCursorTracking(
          AndroidTouchProcessor.PointerDeviceKind.MOUSE,
          false,
          -1,
          AndroidTouchProcessor.PointerChange.REMOVE,
          AndroidTouchProcessor.PointerSignalKind.NONE,
          touchpadDevice,
          new float[] {10f, 20f});

      // Subsequent mouse hover must emit only HOVER (no duplicate REMOVE).
      assertTrue(touchProcessor.onGenericMotionEvent(mouseHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      touchpadHover.recycle();
      mouseHover.recycle();
    }
  }

  @Test
  public void overlappingMouseCancel_emitsCancelThenRetiresNowIdleCursor() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    MotionEvent mouseDown =
        obtainPointerEvent(
            MotionEvent.ACTION_DOWN,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {10f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent touchpadHover =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {50f},
            new float[] {60f},
            0);
    MotionEvent mouseCancel =
        obtainPointerEvent(
            MotionEvent.ACTION_CANCEL,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {20f},
            new float[] {25f},
            0);
    MotionEvent touchpadHoverAfter =
        obtainTouchpadEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            1,
            new int[] {0},
            new float[] {70f},
            new float[] {80f},
            0);
    InOrder inOrder = inOrder(mockRenderer);
    try {
      touchProcessor.onTouchEvent(mouseDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      long mouseDevice = readDevice(packetCaptor.getValue());

      // Touchpad takes over cursor while physical mouse drag is still live.
      assertTrue(touchProcessor.onGenericMotionEvent(touchpadHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      long touchpadDevice = readDevice(packetCaptor.getValue());

      // Physical mouse drag ends via CANCEL: must emit CANCEL first, then retire now-idle mouse.
      touchProcessor.onTouchEvent(mouseCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer cancelPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.CANCEL, readPointerChangeForPointer(cancelPacket, 0));
      assertEquals(mouseDevice, readDeviceForPointer(cancelPacket, 0));
      assertEquals(20.0, readPointerPhysicalXForPointer(cancelPacket, 0));
      assertEquals(25.0, readPointerPhysicalYForPointer(cancelPacket, 0));

      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(cancelPacket, 1));
      assertEquals(mouseDevice, readDeviceForPointer(cancelPacket, 1));
      assertEquals(20.0, readPointerPhysicalXForPointer(cancelPacket, 1));
      assertEquals(25.0, readPointerPhysicalYForPointer(cancelPacket, 1));
      assertEquals(1L, readSynthesizedLongForPointer(cancelPacket, 1));

      // Next touchpad hover must NOT emit a duplicate REMOVE for mouseDevice.
      assertTrue(touchProcessor.onGenericMotionEvent(touchpadHoverAfter, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      assertEquals(touchpadDevice, readDevice(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      mouseDown.recycle();
      touchpadHover.recycle();
      mouseCancel.recycle();
      touchpadHoverAfter.recycle();
    }
  }

  @Test
  public void nonFiniteMouseCoords_neverTrackOrTriggerHandoffRemove() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    MotionEventMocker touchpadMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    MotionEventMocker mouseMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    InOrder inOrder = inOrder(mockRenderer);

    // Non-finite touchpad hover is dropped downstream and must not be added to activeMouseCursors.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, Float.NaN, 10f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

    // Finite mouse hover must NOT emit REMOVE for the unadded NaN touchpad cursor.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mouseMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 100f, 200f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
    long mouseDevice = readDevice(packetCaptor.getValue());

    // Non-finite touchpad hover must NOT remove the live finite physical mouse cursor.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(
                MotionEvent.ACTION_HOVER_MOVE, Float.POSITIVE_INFINITY, 20f, 0),
            context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

    // Next finite touchpad hover now retires the still-live physical mouse at (100, 200).
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 30f, 40f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(packet, 0));
    assertEquals(mouseDevice, readDeviceForPointer(packet, 0));
    assertEquals(100.0, readPointerPhysicalXForPointer(packet, 0));
    assertEquals(200.0, readPointerPhysicalYForPointer(packet, 0));
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(packet, 1));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void nonFiniteTerminalUpAndCancel_clearDownStateAndAllowSubsequentHandoffRemove() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    InOrder inOrder = inOrder(mockRenderer);

    // Case 1: Dropped non-finite DOWN followed by non-finite UP must not create cursor state.
    MotionEvent nanDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {Float.NaN},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent nanUpNoState =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {Float.NaN}, new float[] {20f}, 0);
    MotionEvent initialMouseHover =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {100f},
            new float[] {200f},
            0);

    // Case 2: Finite DOWN -> MOVE -> UP(NaN) clears down state while keeping last finite coords.
    MotionEvent downForUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent moveForUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {25f},
            new float[] {35f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent nanUp =
        obtainTouchpadEvent(
            MotionEvent.ACTION_UP, 1, new int[] {0}, new float[] {Float.NaN}, new float[] {35f}, 0);
    MotionEvent mouseAfterNanUp =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {100f},
            new float[] {200f},
            0);
    MotionEvent mouseFollowUp1 =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {110f},
            new float[] {210f},
            0);

    // Case 3: Finite DOWN -> MOVE -> CANCEL(NaN) clears down state while keeping last finite
    // coords.
    MotionEvent downForCancel =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {15f},
            new float[] {25f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent moveForCancel =
        obtainTouchpadEvent(
            MotionEvent.ACTION_MOVE,
            1,
            new int[] {0},
            new float[] {40f},
            new float[] {50f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent nanCancel =
        obtainTouchpadEvent(
            MotionEvent.ACTION_CANCEL,
            1,
            new int[] {0},
            new float[] {Float.NaN},
            new float[] {50f},
            0);
    MotionEvent mouseAfterNanCancel =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {120f},
            new float[] {220f},
            0);
    MotionEvent mouseFollowUp2 =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {130f},
            new float[] {230f},
            0);

    try {
      // Case 1: dropped non-finite DOWN/UP leaves no cursor for mouse hover to remove.
      touchProcessor.onTouchEvent(nanDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      touchProcessor.onTouchEvent(nanUpNoState);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      assertTrue(touchProcessor.onGenericMotionEvent(initialMouseHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));

      // Case 2: touchpad DOWN -> MOVE(25, 35) -> UP(NaN) -> mouse HOVER(100, 200).
      touchProcessor.onTouchEvent(downForUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      // Retires initialMouseHover before touchpad DOWN.
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      long touchpadDevice = readDeviceForPointer(packetCaptor.getValue(), 1);

      touchProcessor.onTouchEvent(moveForUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      touchProcessor.onTouchEvent(nanUp);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      assertTrue(touchProcessor.onGenericMotionEvent(mouseAfterNanUp, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer upHandoff = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(upHandoff, 0));
      assertEquals(touchpadDevice, readDeviceForPointer(upHandoff, 0));
      assertEquals(25.0, readPointerPhysicalXForPointer(upHandoff, 0));
      assertEquals(35.0, readPointerPhysicalYForPointer(upHandoff, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(upHandoff, 1));

      // Follow-up hover must NOT emit a second REMOVE.
      assertTrue(touchProcessor.onGenericMotionEvent(mouseFollowUp1, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));

      // Case 3: touchpad DOWN -> MOVE(40, 50) -> CANCEL(NaN) -> mouse HOVER(120, 220).
      touchProcessor.onTouchEvent(downForCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());

      touchProcessor.onTouchEvent(moveForCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      touchProcessor.onTouchEvent(nanCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      assertTrue(touchProcessor.onGenericMotionEvent(mouseAfterNanCancel, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer cancelHandoff = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE,
          readPointerChangeForPointer(cancelHandoff, 0));
      assertEquals(touchpadDevice, readDeviceForPointer(cancelHandoff, 0));
      assertEquals(40.0, readPointerPhysicalXForPointer(cancelHandoff, 0));
      assertEquals(50.0, readPointerPhysicalYForPointer(cancelHandoff, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(cancelHandoff, 1));

      // Follow-up hover must NOT emit a second REMOVE.
      assertTrue(touchProcessor.onGenericMotionEvent(mouseFollowUp2, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      nanDown.recycle();
      nanUpNoState.recycle();
      initialMouseHover.recycle();
      downForUp.recycle();
      moveForUp.recycle();
      nanUp.recycle();
      mouseAfterNanUp.recycle();
      mouseFollowUp1.recycle();
      downForCancel.recycle();
      moveForCancel.recycle();
      nanCancel.recycle();
      mouseAfterNanCancel.recycle();
      mouseFollowUp2.recycle();
    }
  }

  @Test
  public void overlappingNonFiniteActionCancel_emitsCancelThenRemoveWithLastFiniteCoords() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    InOrder inOrder = inOrder(mockRenderer);

    MotionEvent touchpadDown =
        obtainTouchpadEvent(
            MotionEvent.ACTION_DOWN,
            1,
            new int[] {0},
            new float[] {10f},
            new float[] {20f},
            MotionEvent.BUTTON_PRIMARY);
    MotionEvent mouseHover =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {100f},
            new float[] {200f},
            0);
    MotionEvent touchpadInfinityCancel =
        obtainTouchpadEvent(
            MotionEvent.ACTION_CANCEL,
            1,
            new int[] {0},
            new float[] {Float.POSITIVE_INFINITY},
            new float[] {20f},
            0);
    MotionEvent mouseHoverAfter =
        obtainPointerEvent(
            MotionEvent.ACTION_HOVER_MOVE,
            InputDevice.SOURCE_MOUSE,
            MotionEvent.TOOL_TYPE_MOUSE,
            1,
            new int[] {0},
            new float[] {110f},
            new float[] {210f},
            0);

    try {
      touchProcessor.onTouchEvent(touchpadDown);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      long touchpadDevice = readDevice(packetCaptor.getValue());

      // Physical mouse hovers during live touchpad drag; touchpad cursor stays alive.
      assertTrue(touchProcessor.onGenericMotionEvent(mouseHover, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());

      // Non-finite ACTION_CANCEL on the overlapping touchpad emits CANCEL then REMOVE using the
      // last finite coords (10, 20).
      touchProcessor.onTouchEvent(touchpadInfinityCancel);
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
      ByteBuffer cancelPacket = packetCaptor.getValue();
      assertEquals(
          AndroidTouchProcessor.PointerChange.CANCEL, readPointerChangeForPointer(cancelPacket, 0));
      assertEquals(touchpadDevice, readDeviceForPointer(cancelPacket, 0));
      assertEquals(
          AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(cancelPacket, 1));
      assertEquals(touchpadDevice, readDeviceForPointer(cancelPacket, 1));
      assertEquals(10.0, readPointerPhysicalXForPointer(cancelPacket, 1));
      assertEquals(20.0, readPointerPhysicalYForPointer(cancelPacket, 1));

      // Follow-up mouse hover must NOT emit a second REMOVE.
      assertTrue(touchProcessor.onGenericMotionEvent(mouseHoverAfter, context));
      inOrder
          .verify(mockRenderer)
          .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
      assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
      assertEquals(
          AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));
      inOrder.verifyNoMoreInteractions();
    } finally {
      touchpadDown.recycle();
      mouseHover.recycle();
      touchpadInfinityCancel.recycle();
      mouseHoverAfter.recycle();
    }
  }

  @Test
  public void arcOngoingPan_protectedDuringTouchpadHoverAndRetiredAfterPanEnds() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    MotionEventMocker mouseMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    MotionEventMocker touchpadMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    InOrder inOrder = inOrder(mockRenderer);

    // Physical mouse hovers at (10, 20), then starts a buttonless ARC pan at (30, 40).
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mouseMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 10f, 20f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    long mouseDevice = readDevice(packetCaptor.getValue());

    touchProcessor.onTouchEvent(mouseMocker.mockEvent(MotionEvent.ACTION_DOWN, 30f, 40f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerChange.PAN_ZOOM_START,
        readPointerChange(packetCaptor.getValue()));

    // Touchpad hover while ARC pan is ongoing must NOT remove the panning device.
    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 70f, 80f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
    assertEquals(
        AndroidTouchProcessor.PointerChange.HOVER, readPointerChange(packetCaptor.getValue()));

    // ARC pan finishes; next touchpad hover now retires mouseDevice at panStart (30, 40).
    touchProcessor.onTouchEvent(mouseMocker.mockEvent(MotionEvent.ACTION_UP, 35f, 45f, 0));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(
        AndroidTouchProcessor.PointerChange.PAN_ZOOM_END,
        readPointerChange(packetCaptor.getValue()));

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 90f, 95f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(packet, 0));
    assertEquals(mouseDevice, readDeviceForPointer(packet, 0));
    assertEquals(30.0, readPointerPhysicalXForPointer(packet, 0));
    assertEquals(40.0, readPointerPhysicalYForPointer(packet, 0));
    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(packet, 1));
    inOrder.verifyNoMoreInteractions();
  }

  @Test
  public void actionScroll_handoffRemovesIdleOtherMouseCursor() {
    final Context context = ApplicationProvider.getApplicationContext();
    final int singlePointerBytes =
        AndroidTouchProcessor.BYTES_PER_FIELD * AndroidTouchProcessor.POINTER_DATA_FIELD_COUNT;
    MotionEventMocker touchpadMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_FINGER);
    MotionEventMocker mouseMocker =
        new MotionEventMocker(0, InputDevice.SOURCE_MOUSE, MotionEvent.TOOL_TYPE_MOUSE);
    InOrder inOrder = inOrder(mockRenderer);

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            touchpadMocker.mockEvent(MotionEvent.ACTION_HOVER_MOVE, 10f, 20f, 0), context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes), packetSizeCaptor.getValue());
    long touchpadDevice = readDevice(packetCaptor.getValue());

    assertTrue(
        touchProcessor.onGenericMotionEvent(
            mouseMocker.mockEvent(
                MotionEvent.ACTION_SCROLL, 100f, 200f, 0, 0f, -1f, 0f, 0f, 0f, 0f, 0f),
            context));
    inOrder
        .verify(mockRenderer)
        .dispatchPointerDataPacket(packetCaptor.capture(), packetSizeCaptor.capture());
    assertEquals(Integer.valueOf(singlePointerBytes * 2), packetSizeCaptor.getValue());
    ByteBuffer packet = packetCaptor.getValue();
    assertEquals(
        AndroidTouchProcessor.PointerChange.REMOVE, readPointerChangeForPointer(packet, 0));
    assertEquals(touchpadDevice, readDeviceForPointer(packet, 0));
    assertEquals(10.0, readPointerPhysicalXForPointer(packet, 0));
    assertEquals(20.0, readPointerPhysicalYForPointer(packet, 0));
    assertEquals(1L, readSynthesizedLongForPointer(packet, 0));

    assertEquals(AndroidTouchProcessor.PointerChange.HOVER, readPointerChangeForPointer(packet, 1));
    assertEquals(
        AndroidTouchProcessor.PointerSignalKind.SCROLL, readPointerSignalKindForPointer(packet, 1));
    assertEquals(
        AndroidTouchProcessor.PointerDeviceKind.MOUSE, readPointerDeviceKindForPointer(packet, 1));
    assertEquals(100.0, readPointerPhysicalXForPointer(packet, 1));
    assertEquals(200.0, readPointerPhysicalYForPointer(packet, 1));
    inOrder.verifyNoMoreInteractions();
  }
}
