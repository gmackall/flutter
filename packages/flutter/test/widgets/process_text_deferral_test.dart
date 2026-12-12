// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:ui';

import 'package:fake_async/fake_async.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

class _RecordingBinaryMessenger extends BinaryMessenger {
  int queryCount = 0;

  @override
  Future<void> handlePlatformMessage(
    String channel,
    ByteData? data,
    PlatformMessageResponseCallback? callback,
  ) async {
    callback?.call(null);
  }

  @override
  Future<ByteData?>? send(String channel, ByteData? message) async {
    if (channel == SystemChannels.processText.name && message != null) {
      final MethodCall call = SystemChannels.processText.codec.decodeMethodCall(message);
      if (call.method == 'ProcessText.queryTextActions') {
        queryCount += 1;
        return SystemChannels.processText.codec.encodeSuccessEnvelope(<String, String>{
          'fake.action': 'Action',
        });
      }
    }
    return null;
  }

  @override
  void setMessageHandler(String channel, MessageHandler? handler) {}
}

class _DeferralTestBinding extends WidgetsFlutterBinding {
  final _RecordingBinaryMessenger recordingMessenger = _RecordingBinaryMessenger();

  @override
  BinaryMessenger createBinaryMessenger() => recordingMessenger;
}

void main() {
  test(
    'Unfocused EditableText and SelectableRegion defer ProcessText.queryTextActions until firstFrameRasterized',
    () {
      debugDefaultTargetPlatformOverride = TargetPlatform.android;
      addTearDown(() => debugDefaultTargetPlatformOverride = null);

      FakeAsync().run((FakeAsync fakeAsync) {
        final binding = _DeferralTestBinding();
        binding.deferFirstFrame();

        final controller1 = TextEditingController(text: 'Hello');
        final controller2 = TextEditingController(text: 'World');
        final focusNode1 = FocusNode();
        final focusNode2 = FocusNode();
        addTearDown(() {
          controller1.dispose();
          controller2.dispose();
          focusNode1.dispose();
          focusNode2.dispose();
        });

        runApp(
          Directionality(
            textDirection: TextDirection.ltr,
            child: Overlay(
              initialEntries: <OverlayEntry>[
                OverlayEntry(
                  builder: (BuildContext context) => Column(
                    mainAxisSize: MainAxisSize.min,
                    children: <Widget>[
                      EditableText(
                        controller: controller1,
                        focusNode: focusNode1,
                        style: const TextStyle(),
                        cursorColor: const Color(0xFF000000),
                        backgroundCursorColor: const Color(0xFF000000),
                      ),
                      EditableText(
                        controller: controller2,
                        focusNode: focusNode2,
                        style: const TextStyle(),
                        cursorColor: const Color(0xFF000000),
                        backgroundCursorColor: const Color(0xFF000000),
                      ),
                      SelectableRegion(
                        selectionControls: emptyTextSelectionControls,
                        child: const Text('Selectable'),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
        );
        fakeAsync.flushTimers();
        fakeAsync.flushMicrotasks();

        // Unfocused EditableText and SelectableRegion do not query ProcessText
        // before the first frame rasterizes.
        expect(binding.firstFrameRasterized, isFalse);
        expect(binding.recordingMessenger.queryCount, 0);

        // Focusing an EditableText before firstFrameRasterized triggers its
        // query immediately so context menu actions are ready without delay.
        focusNode1.requestFocus();
        fakeAsync.flushMicrotasks();
        expect(binding.recordingMessenger.queryCount, 1);

        // Allowing and rasterizing the first frame triggers the deferred
        // warm-up for the remaining unfocused EditableText and SelectableRegion.
        binding.allowFirstFrame();
        fakeAsync.elapse(const Duration(milliseconds: 50));
        binding.handleBeginFrame(const Duration(milliseconds: 50));
        binding.handleDrawFrame();
        binding.platformDispatcher.onReportTimings!(<FrameTiming>[]);
        fakeAsync.flushMicrotasks();
        expect(binding.firstFrameRasterized, isTrue);
        expect(binding.recordingMessenger.queryCount, 3);
      });
    },
  );
}
