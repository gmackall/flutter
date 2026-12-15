// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:io' as io;
import 'dart:typed_data';

import 'package:android_driver_extensions/native_driver.dart';
import 'package:flutter_driver/flutter_driver.dart';
import 'package:test/test.dart';

import 'src/fake_adb.dart';
import 'src/fake_driver.dart';

void main() async {
  test('screenshot calls ADB screencap', () async {
    final adb = FakeAdb(screencap: () async => Uint8List.fromList(<int>[1, 2, 3, 4]));
    final io.Directory tmpDir = io.Directory.systemTemp.createTempSync();
    final driver = AndroidNativeDriver.forTesting(
      adb: adb,
      driver: const NullFlutterDriver(),
      tempDirectory: tmpDir,
    );

    final NativeScreenshot screenshot = await driver.screenshot();
    await expectLater(screenshot.readAsBytes(), completion(<int>[1, 2, 3, 4]));

    final String path = await screenshot.saveAs();
    final file = io.File(path);
    expect(file.readAsBytes(), completion(<int>[1, 2, 3, 4]));

    await driver.close();
  });

  test('closes deletes the temporary directory', () async {
    final adb = FakeAdb();
    final io.Directory tmpDir = io.Directory.systemTemp.createTempSync();
    final driver = AndroidNativeDriver.forTesting(
      adb: adb,
      driver: const NullFlutterDriver(),
      tempDirectory: tmpDir,
    );

    expect(tmpDir.existsSync(), isTrue);
    await driver.close();
    expect(tmpDir.existsSync(), isFalse);
  });

  test('tapAt forwards physical coordinates to ADB', () async {
    (int, int)? tapped;
    final adb = FakeAdb(tap: (int x, int y) async => tapped = (x, y));
    final io.Directory tmpDir = io.Directory.systemTemp.createTempSync();
    final driver = AndroidNativeDriver.forTesting(
      adb: adb,
      driver: const NullFlutterDriver(),
      tempDirectory: tmpDir,
    );

    await driver.tapAt(123, 456);
    expect(tapped, (123, 456));

    await driver.close();
  });

  test('isCrossWindowBlurEnabled queries native driver command', () async {
    Command? lastCommand;
    final io.Directory tmpDir = io.Directory.systemTemp.createTempSync();
    final driver = AndroidNativeDriver.forTesting(
      adb: FakeAdb(),
      driver: _RecordingFlutterDriver((Command command) async {
        lastCommand = command;
        return <String, dynamic>{'enabled': true};
      }),
      tempDirectory: tmpDir,
    );

    expect(await driver.isCrossWindowBlurEnabled, isTrue);
    expect(lastCommand?.kind, 'native_driver');
    expect(lastCommand?.serialize()['method'], 'is_cross_window_blur_enabled');

    await driver.close();
  });
}

final class _RecordingFlutterDriver implements FlutterDriver {
  const _RecordingFlutterDriver(this._onSendCommand);

  final Future<Map<String, dynamic>> Function(Command command) _onSendCommand;

  @override
  Future<Map<String, dynamic>> sendCommand(Command command) => _onSendCommand(command);

  @override
  Never noSuchMethod(Invocation invocation) => throw UnimplementedError();
}
