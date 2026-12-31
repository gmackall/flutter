// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Regression test for https://github.com/flutter/flutter/issues/169496.
//
// The app that hosts a Flutter module strips the debug symbols of libflutter.so
// with its own NDK, which nothing installs. When that NDK is missing, the
// Android Gradle Plugin packages libflutter.so with its debug symbols, which
// makes it more than a hundred megabytes larger.

import 'dart:convert';
import 'dart:typed_data';

import 'package:archive/archive.dart';
import 'package:file_testing/file_testing.dart';
import 'package:flutter_tools/src/android/gradle_utils.dart' as gradle_utils;
import 'package:flutter_tools/src/base/file_system.dart';
import 'package:flutter_tools/src/base/io.dart';

import '../src/common.dart';
import 'test_utils.dart';

/// A valid NDK version that was never released, so that no machine has it.
const _notInstalledNdkVersion = '27.0.1';

void main() {
  late Directory tempDir;

  setUp(() {
    tempDir = createResolvedTempDirectorySync('flutter_module_host_app_ndk_test.');
  });

  tearDown(() {
    tryToDelete(tempDir);
  });

  test(
    'libflutter.so is stripped in the host app of a module whose NDK is not installed',
    () async {
      ProcessResult result = await processManager.run(<String>[
        flutterBin,
        ...getLocalEngineArguments(),
        'create',
        '--template=module',
        'test_module',
      ], workingDirectory: tempDir.path);
      expect(result, const ProcessResultMatcher());

      final Directory moduleDir = tempDir.childDirectory('test_module');
      final File hostAppBuildFile = moduleDir
          .childDirectory('.android')
          .childDirectory('app')
          .childFile('build.gradle');
      expect(hostAppBuildFile, exists);
      final String hostAppBuildScript = hostAppBuildFile.readAsStringSync();
      const androidBlockStart = 'android {';
      expect(hostAppBuildScript, contains(androidBlockStart));
      expect(hostAppBuildScript, isNot(contains('ndkVersion')));
      hostAppBuildFile.writeAsStringSync(
        hostAppBuildScript.replaceFirst(
          androidBlockStart,
          '$androidBlockStart ndkVersion = "$_notInstalledNdkVersion";',
        ),
      );

      // The Flutter tool runs Gradle in quiet mode unless it is verbose.
      result = await processManager.run(<String>[
        flutterBin,
        ...getLocalEngineArguments(),
        'build',
        'apk',
        '--release',
        '--target-platform=android-arm64',
        '--verbose',
      ], workingDirectory: moduleDir.path);
      expect(result, const ProcessResultMatcher());

      expect(
        hostAppBuildFile.readAsStringSync(),
        contains('ndkVersion = "$_notInstalledNdkVersion"'),
        reason: 'The build regenerated the host app, so it did not test a missing NDK.',
      );

      final File apk = moduleDir
          .childDirectory('build')
          .childDirectory('host')
          .childDirectory('outputs')
          .childDirectory('apk')
          .childDirectory('release')
          .childFile('app-release.apk');
      expect(apk, exists);
      final Archive archive = ZipDecoder().decodeBytes(apk.readAsBytesSync());
      final ArchiveFile? libflutter = archive.findFile('lib/arm64-v8a/libflutter.so');
      expect(libflutter, isNotNull);
      final List<String> sectionNames = _elf64SectionNames(libflutter!.content as Uint8List);
      expect(sectionNames, contains('.text'));
      expect(
        sectionNames,
        isNot(anyElement(startsWith('.debug_'))),
        reason: 'libflutter.so (${libflutter.size} bytes) was packaged with its debug symbols.',
      );
      expect(
        result.stdout,
        contains(
          "Flutter: Android NDK $_notInstalledNdkVersion, which project ':app' is configured to "
          'use, is not installed. Using Android NDK ${gradle_utils.ndkVersion} of the Flutter '
          'module instead',
        ),
      );
    },
  );
}

/// The names of the sections of the 64-bit little-endian ELF file in [bytes].
List<String> _elf64SectionNames(Uint8List bytes) {
  expect(bytes.sublist(0, 6), <int>[0x7f, ...ascii.encode('ELF'), 2, 1]);
  final data = ByteData.sublistView(bytes);
  final int sectionHeadersOffset = data.getUint64(0x28, Endian.little);
  final int sectionHeaderSize = data.getUint16(0x3a, Endian.little);
  final int sectionCount = data.getUint16(0x3c, Endian.little);
  final int nameTableIndex = data.getUint16(0x3e, Endian.little);
  int sectionHeaderOffset(int index) => sectionHeadersOffset + index * sectionHeaderSize;
  final int nameTableOffset = data.getUint64(
    sectionHeaderOffset(nameTableIndex) + 0x18,
    Endian.little,
  );
  return <String>[
    for (var index = 0; index < sectionCount; index++)
      _nullTerminatedString(
        bytes,
        nameTableOffset + data.getUint32(sectionHeaderOffset(index), Endian.little),
      ),
  ];
}

String _nullTerminatedString(Uint8List bytes, int start) {
  return ascii.decode(bytes.sublist(start, bytes.indexOf(0, start)));
}
