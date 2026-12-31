// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.content.Context;
import android.view.View;
import io.flutter.embedding.android.FlutterView;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.dart.DartExecutor;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.systemchannels.PlatformViewsChannel;
import io.flutter.embedding.engine.systemchannels.PlatformViewsChannel2;
import io.flutter.plugin.editing.TextInputPlugin;
import io.flutter.view.AccessibilityBridge;
import io.flutter.view.TextureRegistry;
import org.junit.Assert;
import org.junit.Test;

public class PlatformViewsControllerDelegatorTest {
  @Test
  public void getPlatformViewById_returnsFromPVC2ifPresent() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    View pv1 = mock(View.class);
    View pv2 = mock(View.class);
    when(platformViewsController.getPlatformViewById(0)).thenReturn(pv1);
    when(platformViewsController2.getPlatformViewById(0)).thenReturn(pv2);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    View returnedView = delegator.getPlatformViewById(0);

    Assert.assertEquals(pv2, returnedView);
    Assert.assertNotEquals(pv1, returnedView);
    verify(platformViewsController2, times(1)).getPlatformViewById(0);
    verify(platformViewsController, never()).getPlatformViewById(0);
  }

  @Test
  public void getPlatformViewById_returnsFromPVC1ifNotPresentInPVC2() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    View pv1 = mock(View.class);
    when(platformViewsController.getPlatformViewById(0)).thenReturn(pv1);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    View returnedView = delegator.getPlatformViewById(0);

    Assert.assertEquals(pv1, returnedView);
  }

  @Test
  public void usesVirtualDisplay_returnsFromPVC2() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    View pv1 = mock(View.class);
    when(platformViewsController2.getPlatformViewById(0)).thenReturn(pv1);
    when(platformViewsController.usesVirtualDisplay(0)).thenReturn(true);
    when(platformViewsController2.usesVirtualDisplay(0)).thenReturn(false);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);

    Assert.assertFalse(delegator.usesVirtualDisplay(0));
  }

  @Test
  public void usesVirtualDisplay_returnsFromPVC1ifNotPresentInPVC2() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    when(platformViewsController2.getPlatformViewById(0)).thenReturn(null);
    when(platformViewsController.usesVirtualDisplay(0)).thenReturn(true);
    when(platformViewsController2.usesVirtualDisplay(0)).thenReturn(false);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);

    Assert.assertTrue(delegator.usesVirtualDisplay(0));
  }

  @Test
  public void attachAccessibilityBridge_attachesForBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    AccessibilityBridge accessibilityBridge = mock(AccessibilityBridge.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.attachAccessibilityBridge(accessibilityBridge);

    verify(platformViewsController).attachAccessibilityBridge(accessibilityBridge);
    verify(platformViewsController2).attachAccessibilityBridge(accessibilityBridge);
  }

  @Test
  public void detachAccessibilityBridge_detachesForBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.detachAccessibilityBridge();

    verify(platformViewsController).detachAccessibilityBridge();
    verify(platformViewsController2).detachAccessibilityBridge();
  }

  @Test
  public void onRejectGesture_delegatesToPVC2ifPresent() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    PlatformViewsChannel.PlatformViewsHandler pvcHandler =
        mock(PlatformViewsChannel.PlatformViewsHandler.class);
    PlatformViewsChannel2.PlatformViewsHandler pvc2Handler =
        mock(PlatformViewsChannel2.PlatformViewsHandler.class);
    View pv2 = mock(View.class);
    when(platformViewsController2.getPlatformViewById(0)).thenReturn(pv2);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(
            platformViewsController, platformViewsController2, pvcHandler, pvc2Handler);
    delegator.onRejectGesture(0, 12345L);

    verify(pvc2Handler).onRejectGesture(0, 12345L);
  }

  @Test
  public void onRejectGesture_delegatesToPVC1ifNotPresentInPVC2() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    PlatformViewsChannel.PlatformViewsHandler pvcHandler =
        mock(PlatformViewsChannel.PlatformViewsHandler.class);
    PlatformViewsChannel2.PlatformViewsHandler pvc2Handler =
        mock(PlatformViewsChannel2.PlatformViewsHandler.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(
            platformViewsController, platformViewsController2, pvcHandler, pvc2Handler);
    delegator.onRejectGesture(0, 12345L);

    verify(pvcHandler).onRejectGesture(0, 12345L);
  }

  @Test
  public void attach_attachesBothPVCsAndSetsDelegatorAsHandler() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    PlatformViewsChannel platformViewsChannel = mock(PlatformViewsChannel.class);
    when(platformViewsController.getPlatformViewsChannel()).thenReturn(platformViewsChannel);
    Context context = mock(Context.class);
    TextureRegistry textureRegistry = mock(TextureRegistry.class);
    DartExecutor dartExecutor = mock(DartExecutor.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.attach(context, textureRegistry, dartExecutor);

    verify(platformViewsController).attach(context, textureRegistry, dartExecutor);
    verify(platformViewsController2).attach(context, dartExecutor);
    verify(platformViewsChannel).setPlatformViewsHandler(delegator);
  }

  @Test
  public void detach_detachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.detach();

    verify(platformViewsController).detach();
    verify(platformViewsController2).detach();
  }

  @Test
  public void attachToView_attachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    FlutterView flutterView = mock(FlutterView.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.attachToView(flutterView);

    verify(platformViewsController).attachToView(flutterView);
    verify(platformViewsController2).attachToView(flutterView);
  }

  @Test
  public void detachFromView_detachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.detachFromView();

    verify(platformViewsController).detachFromView();
    verify(platformViewsController2).detachFromView();
  }

  @Test
  public void attachToFlutterRenderer_attachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    FlutterRenderer flutterRenderer = mock(FlutterRenderer.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.attachToFlutterRenderer(flutterRenderer);

    verify(platformViewsController).attachToFlutterRenderer(flutterRenderer);
    verify(platformViewsController2).attachToFlutterRenderer(flutterRenderer);
  }

  @Test
  public void attachTextInputPlugin_attachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    TextInputPlugin textInputPlugin = mock(TextInputPlugin.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.attachTextInputPlugin(textInputPlugin);

    verify(platformViewsController).attachTextInputPlugin(textInputPlugin);
    verify(platformViewsController2).attachTextInputPlugin(textInputPlugin);
  }

  @Test
  public void detachTextInputPlugin_detachesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.detachTextInputPlugin();

    verify(platformViewsController).detachTextInputPlugin();
    verify(platformViewsController2).detachTextInputPlugin();
  }

  @Test
  public void onPreEngineRestart_notifiesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.onPreEngineRestart();

    verify(platformViewsController).onPreEngineRestart();
    verify(platformViewsController2).onPreEngineRestart();
  }

  @Test
  public void onDetachedFromJNI_notifiesBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.onDetachedFromJNI();

    verify(platformViewsController).onDetachedFromJNI();
    verify(platformViewsController2).onDetachedFromJNI();
  }

  @Test
  public void setFlutterJNI_setsOnBothPVCs() {
    PlatformViewsController platformViewsController = mock(PlatformViewsController.class);
    PlatformViewsController2 platformViewsController2 = mock(PlatformViewsController2.class);
    FlutterJNI flutterJNI = mock(FlutterJNI.class);

    PlatformViewsControllerDelegator delegator =
        new PlatformViewsControllerDelegator(platformViewsController, platformViewsController2);
    delegator.setFlutterJNI(flutterJNI);

    verify(platformViewsController).setFlutterJNI(flutterJNI);
    verify(platformViewsController2).setFlutterJNI(flutterJNI);
  }
}
