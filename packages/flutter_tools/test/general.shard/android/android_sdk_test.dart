// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'package:file/memory.dart';
import 'package:flutter_tools/src/android/android_sdk.dart';
import 'package:flutter_tools/src/base/config.dart';
import 'package:flutter_tools/src/base/file_system.dart';
import 'package:flutter_tools/src/base/logger.dart';
import 'package:flutter_tools/src/base/platform.dart';

import '../../src/common.dart';
import '../../src/fake_process_manager.dart';
import '../../src/fakes.dart';

void main() {
  late MemoryFileSystem fileSystem;
  late FakeProcessManager processManager;
  late Config config;
  late BufferLogger logger;

  setUp(() {
    fileSystem = MemoryFileSystem.test();
    processManager = FakeProcessManager.empty();
    config = Config.test();
    logger = BufferLogger.test();
  });

  group('AndroidSdk', () {
    test('constructing an AndroidSdk handles no matching lines in build.prop', () {
      final Directory sdkDir = createSdkDirectory(
        fileSystem: fileSystem,
        withAndroidN: true,
        // Does not have valid version string
        buildProp: '\n\n\n',
      );
      config.setValue('android-sdk', sdkDir.path);

      try {
        final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
          toolContext: FakeToolContext(
            config: config,
            fs: fileSystem,
            logger: logger,
            processManager: FakeProcessManager.any(),
          ),
        )!;
        sdk.latestVersion;
      } on StateError catch (err) {
        fail('sdk.reinitialize() threw a StateError:\n$err');
      }
    });

    test('parse sdk', () {
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      expect(sdk.latestVersion, isNotNull);
      expect(sdk.latestVersion!.sdkLevel, 23);
    });

    test('parse sdk N', () {
      final Directory sdkDir = createSdkDirectory(withAndroidN: true, fileSystem: fileSystem);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      expect(sdk.latestVersion, isNotNull);
      expect(sdk.latestVersion!.sdkLevel, 24);
    });

    test('returns sdkmanager path under cmdline tools on Linux/macOS', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(
            fileSystem.path.join(
              sdk.directory.path,
              'cmdline-tools',
              'latest',
              'bin',
              'sdkmanager',
            ),
          )
          .createSync(recursive: true);

      expect(
        sdk.sdkManagerPath,
        fileSystem.path.join(sdk.directory.path, 'cmdline-tools', 'latest', 'bin', 'sdkmanager'),
      );
    });

    test('returns sdkmanager path under cmdline tools (highest version) on Linux/macOS', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(
        fileSystem: fileSystem,
        platform: platform,
        withSdkManager: false,
      );
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      final versions = <String>['3.0', '2.1', '1.0'];
      for (final version in versions) {
        fileSystem
            .file(
              fileSystem.path.join(
                sdk.directory.path,
                'cmdline-tools',
                version,
                'bin',
                'sdkmanager',
              ),
            )
            .createSync(recursive: true);
      }

      expect(
        sdk.sdkManagerPath,
        fileSystem.path.join(sdk.directory.path, 'cmdline-tools', '3.0', 'bin', 'sdkmanager'),
      );
    });

    test('Does not return sdkmanager under deprecated tools component', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(
        fileSystem: fileSystem,
        platform: platform,
        withSdkManager: false,
      );
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(fileSystem.path.join(sdk.directory.path, 'tools/bin/sdkmanager'))
          .createSync(recursive: true);

      expect(sdk.sdkManagerPath, null);
    });

    test('Can look up cmdline tool from deprecated tools path', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(
        fileSystem: fileSystem,
        platform: platform,
        withSdkManager: false,
      );
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(fileSystem.path.join(sdk.directory.path, 'tools/bin/foo'))
          .createSync(recursive: true);

      expect(
        sdk.getCmdlineToolsPath('foo'),
        '/.tmp_rand0/flutter_mock_android_sdk.rand0/tools/bin/foo',
      );
    });

    test('Caches adb location after first access', () {
      final platform = FakePlatform(operatingSystem: 'windows');
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      final File adbFile = fileSystem.file(
        fileSystem.path.join(sdk.directory.path, 'cmdline-tools', 'adb.exe'),
      )..createSync(recursive: true);

      expect(sdk.adbPath, fileSystem.path.join(sdk.directory.path, 'cmdline-tools', 'adb.exe'));

      adbFile.deleteSync(recursive: true);

      expect(sdk.adbPath, fileSystem.path.join(sdk.directory.path, 'cmdline-tools', 'adb.exe'));
    });

    test('returns sdkmanager.bat path under cmdline tools for windows', () {
      final platform = FakePlatform(operatingSystem: 'windows');
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(
            fileSystem.path.join(
              sdk.directory.path,
              'cmdline-tools',
              'latest',
              'bin',
              'sdkmanager.bat',
            ),
          )
          .createSync(recursive: true);

      expect(
        sdk.sdkManagerPath,
        fileSystem.path.join(
          sdk.directory.path,
          'cmdline-tools',
          'latest',
          'bin',
          'sdkmanager.bat',
        ),
      );
    });

    test('returns sdkmanager version', () {
      final platform = FakePlatform(environment: <String, String>{});
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);
      processManager.addCommand(
        const FakeCommand(
          command: <String>[
            '/.tmp_rand0/flutter_mock_android_sdk.rand0/cmdline-tools/latest/bin/sdkmanager',
            '--version',
          ],
          stdout: '26.1.1\n',
        ),
      );
      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: processManager,
        ),
      )!;

      expect(sdk.sdkManagerVersion, '26.1.1');
    });

    test('returns validate sdk is well formed', () {
      final platform = FakePlatform();
      final Directory sdkDir = createBrokenSdkDirectory(fileSystem: fileSystem);
      processManager.addCommand(
        const FakeCommand(
          command: <String>[
            '/.tmp_rand0/flutter_mock_android_sdk.rand0/cmdline-tools/latest/bin/sdkmanager',
            '--version',
          ],
        ),
      );
      config.setValue('android-sdk', sdkDir.path);
      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: processManager,
        ),
      )!;

      final validationIssues = <String>[...sdk.validateSdkWellFormed()];
      expect(
        validationIssues.first,
        'No valid Android SDK platforms found in'
        ' /.tmp_rand0/flutter_mock_android_sdk.rand0/platforms. Candidates were:\n'
        '  - android-22\n'
        '  - android-23',
      );
    });

    test('detects spaces in Android SDK path', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(
        fileSystem: fileSystem,
        platform: platform,
        directoryName: 'flutter_mock_android_sdk with spaces.',
      );
      processManager.addCommand(
        const FakeCommand(
          command: <String>[
            '/.tmp_rand0/flutter_mock_android_sdk with spaces.rand0/cmdline-tools/latest/bin/sdkmanager',
            '--version',
          ],
        ),
      );
      config.setValue('android-sdk', sdkDir.path);

      final validationIssues = <String>[
        ...AndroidSdk.locateAndroidSdk(
          toolContext: FakeToolContext(
            config: config,
            fs: fileSystem,
            logger: logger,
            platform: platform,
            processManager: processManager,
          ),
        )!.validateSdkWellFormed(),
      ];
      expect(validationIssues.first, contains('Android SDK location currently contains spaces'));
    });

    test('does not throw on sdkmanager version check failure', () {
      final platform = FakePlatform(environment: <String, String>{});
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);
      processManager.addCommand(
        const FakeCommand(
          command: <String>[
            '/.tmp_rand0/flutter_mock_android_sdk.rand0/cmdline-tools/latest/bin/sdkmanager',
            '--version',
          ],
          stdout: '\n',
          stderr: 'Mystery error',
          exitCode: 1,
        ),
      );

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: processManager,
        ),
      )!;

      expect(sdk.sdkManagerVersion, isNull);
    });

    test('throws on sdkmanager version check if sdkmanager not found', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(
        withSdkManager: false,
        fileSystem: fileSystem,
        platform: platform,
      );
      config.setValue('android-sdk', sdkDir.path);
      processManager.excludedExecutables.add(
        '/.tmp_rand0/flutter_mock_android_sdk.rand0/cmdline-tools/latest/bin/sdkmanager',
      );
      final AndroidSdk? sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: processManager,
        ),
      );

      expect(() => sdk!.sdkManagerVersion, throwsToolExit());
    });

    test('returns avdmanager path under cmdline tools', () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(
            fileSystem.path.join(
              sdk.directory.path,
              'cmdline-tools',
              'latest',
              'bin',
              'avdmanager',
            ),
          )
          .createSync(recursive: true);

      expect(
        sdk.avdManagerPath,
        fileSystem.path.join(sdk.directory.path, 'cmdline-tools', 'latest', 'bin', 'avdmanager'),
      );
    });

    test('returns avdmanager path under cmdline tools on windows', () {
      final platform = FakePlatform(operatingSystem: 'windows');
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(
            fileSystem.path.join(
              sdk.directory.path,
              'cmdline-tools',
              'latest',
              'bin',
              'avdmanager.bat',
            ),
          )
          .createSync(recursive: true);

      expect(
        sdk.avdManagerPath,
        fileSystem.path.join(
          sdk.directory.path,
          'cmdline-tools',
          'latest',
          'bin',
          'avdmanager.bat',
        ),
      );
    });

    test("returns avdmanager path under tools if cmdline doesn't exist", () {
      final platform = FakePlatform();
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(fileSystem.path.join(sdk.directory.path, 'tools', 'bin', 'avdmanager'))
          .createSync(recursive: true);

      expect(
        sdk.avdManagerPath,
        fileSystem.path.join(sdk.directory.path, 'tools', 'bin', 'avdmanager'),
      );
    });

    test("returns avdmanager path under tools if cmdline doesn't exist on windows", () {
      final platform = FakePlatform(operatingSystem: 'windows');
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final AndroidSdk sdk = AndroidSdk.locateAndroidSdk(
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          platform: platform,
          processManager: FakeProcessManager.any(),
        ),
      )!;
      fileSystem
          .file(fileSystem.path.join(sdk.directory.path, 'tools', 'bin', 'avdmanager.bat'))
          .createSync(recursive: true);

      expect(
        sdk.avdManagerPath,
        fileSystem.path.join(sdk.directory.path, 'tools', 'bin', 'avdmanager.bat'),
      );
    });

    test('does not initialize sdkVersions or latestVersion during constructor instantiation', () {
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem);
      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      );

      // Constructor did not scan build-tools or platforms.
      // We verify by modifying the directory before first access.
      fileSystem
          .directory(fileSystem.path.join(sdkDir.path, 'platforms', 'android-22'))
          .deleteSync(recursive: true);

      // First access to latestVersion triggers initialization and sees only remaining platforms.
      expect(sdk.latestVersion, isNotNull);
      expect(sdk.latestVersion!.sdkLevel, 23);
      expect(sdk.sdkVersions.length, 1);
    });

    test('evaluates sdkVersions and latestVersion lazily on first access', () {
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem);

      // Accessing latestVersion triggers initialization.
      final sdk1 = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      );
      expect(sdk1.latestVersion, isNotNull);
      expect(sdk1.latestVersion!.sdkLevel, 23);
      expect(sdk1.sdkVersions.length, 2);

      // Accessing sdkVersions triggers initialization independently.
      final sdk2 = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      );
      expect(sdk2.sdkVersions.length, 2);
      expect(sdk2.latestVersion, isNotNull);
      expect(sdk2.latestVersion!.sdkLevel, 23);
    });

    test('reinitialize updates sdkVersions and latestVersion when new platforms are installed', () {
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem);
      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: config,
          fs: fileSystem,
          logger: logger,
          processManager: FakeProcessManager.any(),
        ),
      );

      expect(sdk.latestVersion!.sdkLevel, 23);

      // Add android-34 platform.
      fileSystem
          .directory(fileSystem.path.join(sdkDir.path, 'platforms', 'android-34'))
          .createSync(recursive: true);

      sdk.reinitialize();

      expect(sdk.latestVersion!.sdkLevel, 34);
      expect(sdk.sdkVersions.length, 3);
    });
  });

  const llvmHostDirectoryName = <String, String>{
    'macos': 'darwin-x86_64',
    'linux': 'linux-x86_64',
    'windows': 'windows-x86_64',
  };

  for (final operatingSystem in <String>['windows', 'linux', 'macos']) {
    final FileSystem fileSystem;
    final String extension;
    if (operatingSystem == 'windows') {
      fileSystem = MemoryFileSystem.test(style: FileSystemStyle.windows);
      extension = '.exe';
    } else {
      fileSystem = MemoryFileSystem.test();
      extension = '';
    }
    test('ndk executables $operatingSystem', () {
      final Platform platform = FakePlatform(operatingSystem: operatingSystem);
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      config.setValue('android-sdk', sdkDir.path);

      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(config: config, fs: fileSystem, platform: platform),
      );
      late File clang;
      late File ar;
      late File ld;
      const versions = <String>['22.1.7171670', '24.0.8215888'];
      for (final version in versions) {
        final Directory binDir =
            sdk.directory
                .childDirectory('ndk')
                .childDirectory(version)
                .childDirectory('toolchains')
                .childDirectory('llvm')
                .childDirectory('prebuilt')
                .childDirectory(llvmHostDirectoryName[operatingSystem]!)
                .childDirectory('bin')
              ..createSync(recursive: true);
        // Save the last version.
        clang = binDir.childFile('clang$extension')..createSync();
        ar = binDir.childFile('llvm-ar$extension')..createSync();
        ld = binDir.childFile('ld.lld$extension')..createSync();
      }
      // Check the last NDK version is used.
      expect(sdk.getNdkClangPath(), clang.path);
      expect(sdk.getNdkArPath(), ar.path);
      expect(sdk.getNdkLdPath(), ld.path);
    });

    for (final envVar in <String>[kAndroidNdkHome, kAndroidNdkPath, kAndroidNdkRoot]) {
      final Directory ndkDir = fileSystem.systemTempDirectory.createTempSync(
        'flutter_mock_android_ndk.',
      );
      test('ndk executables with $operatingSystem $envVar', () {
        final Platform platform = FakePlatform(
          operatingSystem: operatingSystem,
          environment: <String, String>{envVar: ndkDir.path},
        );
        final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
        config.setValue('android-sdk', sdkDir.path);

        final Directory binDir =
            ndkDir
                .childDirectory('toolchains')
                .childDirectory('llvm')
                .childDirectory('prebuilt')
                .childDirectory(llvmHostDirectoryName[operatingSystem]!)
                .childDirectory('bin')
              ..createSync(recursive: true);
        final File clang = binDir.childFile('clang$extension')..createSync();
        final File ar = binDir.childFile('llvm-ar$extension')..createSync();
        final File ld = binDir.childFile('ld.lld$extension')..createSync();

        final sdk = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(config: config, fs: fileSystem, platform: platform),
        );
        expect(sdk.getNdkClangPath(), clang.path);
        expect(sdk.getNdkArPath(), ar.path);
        expect(sdk.getNdkLdPath(), ld.path);
      });
    }

    test('ndk executables with config override $operatingSystem', () {
      final Platform platform = FakePlatform(operatingSystem: operatingSystem);
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      final Directory ndkDir = fileSystem.systemTempDirectory.createTempSync(
        'flutter_mock_android_ndk.',
      );
      config.setValue('android-sdk', sdkDir.path);
      config.setValue('android-ndk', ndkDir.path);

      final Directory binDir =
          ndkDir
              .childDirectory('toolchains')
              .childDirectory('llvm')
              .childDirectory('prebuilt')
              .childDirectory(llvmHostDirectoryName[operatingSystem]!)
              .childDirectory('bin')
            ..createSync(recursive: true);
      final File clang = binDir.childFile('clang$extension')..createSync();
      final File ar = binDir.childFile('llvm-ar$extension')..createSync();
      final File ld = binDir.childFile('ld.lld$extension')..createSync();

      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(config: config, fs: fileSystem, platform: platform),
      );
      expect(sdk.getNdkClangPath(), clang.path);
      expect(sdk.getNdkArPath(), ar.path);
      expect(sdk.getNdkLdPath(), ld.path);
    });

    test('ndk executables with config override fall back to SDK NDK $operatingSystem', () {
      final Platform platform = FakePlatform(operatingSystem: operatingSystem);
      final Directory sdkDir = createSdkDirectory(fileSystem: fileSystem, platform: platform);
      final Directory brokenNdkDir = fileSystem.systemTempDirectory.createTempSync(
        'flutter_mock_android_ndk.',
      );
      config.setValue('android-sdk', sdkDir.path);
      config.setValue('android-ndk', brokenNdkDir.path);

      final Directory binDir =
          sdkDir
              .childDirectory('ndk')
              .childDirectory('24.0.8215888')
              .childDirectory('toolchains')
              .childDirectory('llvm')
              .childDirectory('prebuilt')
              .childDirectory(llvmHostDirectoryName[operatingSystem]!)
              .childDirectory('bin')
            ..createSync(recursive: true);
      final File clang = binDir.childFile('clang$extension')..createSync();
      final File ar = binDir.childFile('llvm-ar$extension')..createSync();
      final File ld = binDir.childFile('ld.lld$extension')..createSync();

      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(config: config, fs: fileSystem, platform: platform),
      );
      expect(sdk.getNdkClangPath(), clang.path);
      expect(sdk.getNdkArPath(), ar.path);
      expect(sdk.getNdkLdPath(), ld.path);
    });

    test('ndk executables respect requested ndkVersion over newest $operatingSystem', () {
      final localFs = operatingSystem == 'windows'
          ? MemoryFileSystem.test(style: FileSystemStyle.windows)
          : MemoryFileSystem.test();
      final Platform platform = FakePlatform(operatingSystem: operatingSystem);
      final Directory sdkDir = createSdkDirectory(fileSystem: localFs, platform: platform);
      final testConfig = Config.test();
      final testLogger = BufferLogger.test();
      testConfig.setValue('android-sdk', sdkDir.path);

      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: testConfig,
          fs: localFs,
          logger: testLogger,
          platform: platform,
        ),
      );

      Directory createNdkBinDir(Directory ndkRoot) {
        return ndkRoot
            .childDirectory('toolchains')
            .childDirectory('llvm')
            .childDirectory('prebuilt')
            .childDirectory(llvmHostDirectoryName[operatingSystem]!)
            .childDirectory('bin')
          ..createSync(recursive: true);
      }

      final Directory ndk27Bin = createNdkBinDir(
        sdk.directory.childDirectory('ndk').childDirectory('27.0.12077973'),
      );
      final File clang27 = ndk27Bin.childFile('clang$extension')..createSync();
      final File ar27 = ndk27Bin.childFile('llvm-ar$extension')..createSync();
      final File ld27 = ndk27Bin.childFile('ld.lld$extension')..createSync();

      final Directory ndk28Bin = createNdkBinDir(
        sdk.directory.childDirectory('ndk').childDirectory('28.2.13676358'),
      );
      final File clang28 = ndk28Bin.childFile('clang$extension')..createSync();
      final File ar28 = ndk28Bin.childFile('llvm-ar$extension')..createSync();
      final File ld28 = ndk28Bin.childFile('ld.lld$extension')..createSync();

      // Default uses newest installed version.
      expect(sdk.getNdkClangPath(), clang28.path);
      expect(sdk.getNdkArPath(), ar28.path);
      expect(sdk.getNdkLdPath(), ld28.path);

      // Requested older version is selected (including with surrounding whitespace).
      for (final requested in <String>['27.0.12077973', '  27.0.12077973  ']) {
        final ({File clang, File ar, File ld})? toolchain = sdk.getNdkToolchain(
          ndkVersion: requested,
        );
        expect(toolchain, isNotNull);
        expect(toolchain!.clang.path, clang27.path);
        expect(toolchain.ar.path, ar27.path);
        expect(toolchain.ld.path, ld27.path);
      }
      expect(testLogger.traceText, isEmpty);

      // Empty or blank ndkVersion falls back to newest without fallback trace.
      for (final blank in <String>['', '   ']) {
        expect(sdk.getNdkToolchain(ndkVersion: blank)?.clang.path, clang28.path);
      }
      expect(testLogger.traceText, isEmpty);

      // Non-installed ndkVersion falls back to newest and logs a trace message.
      final ({File clang, File ar, File ld})? fallbackToolchain = sdk.getNdkToolchain(
        ndkVersion: '26.3.11579264',
      );
      expect(fallbackToolchain?.clang.path, clang28.path);
      expect(fallbackToolchain?.ar.path, ar28.path);
      expect(fallbackToolchain?.ld.path, ld28.path);
      expect(
        testLogger.traceText,
        contains('Requested Android NDK version "26.3.11579264" was not used'),
      );
    });

    test(
      'ndkVersion requires exact directory match, blocks traversal, and orders prereleases $operatingSystem',
      () {
        final localFs = operatingSystem == 'windows'
            ? MemoryFileSystem.test(style: FileSystemStyle.windows)
            : MemoryFileSystem.test();
        final Platform platform = FakePlatform(operatingSystem: operatingSystem);
        final Directory sdkDir = createSdkDirectory(fileSystem: localFs, platform: platform);
        final testConfig = Config.test();
        testConfig.setValue('android-sdk', sdkDir.path);

        final sdk = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(config: testConfig, fs: localFs, platform: platform),
        );

        File createTool(Directory ndkRoot, String name) {
          return ndkRoot
              .childDirectory('toolchains')
              .childDirectory('llvm')
              .childDirectory('prebuilt')
              .childDirectory(llvmHostDirectoryName[operatingSystem]!)
              .childDirectory('bin')
              .childFile('$name$extension')
            ..createSync(recursive: true);
        }

        // Create an NDK outside `sdk/ndk/` that a `../outside` traversal would reach.
        final Directory outsideDir = sdk.directory.childDirectory('outside');
        createTool(outsideDir, 'clang');
        createTool(outsideDir, 'llvm-ar');
        createTool(outsideDir, 'ld.lld');

        // Create prerelease NDKs whose numeric Version.parse equals 27.0.12077973.
        final Directory beta1Dir = sdk.directory
            .childDirectory('ndk')
            .childDirectory('27.0.12077973-beta1');
        final File beta1Clang = createTool(beta1Dir, 'clang');
        createTool(beta1Dir, 'llvm-ar');
        createTool(beta1Dir, 'ld.lld');

        final Directory beta2Dir = sdk.directory
            .childDirectory('ndk')
            .childDirectory('27.0.12077973-beta2');
        createTool(beta2Dir, 'clang');
        createTool(beta2Dir, 'llvm-ar');
        createTool(beta2Dir, 'ld.lld');

        final Directory rc1Dir = sdk.directory
            .childDirectory('ndk')
            .childDirectory('27.0.12077973-rc1');
        final File rc1Clang = createTool(rc1Dir, 'clang');
        createTool(rc1Dir, 'llvm-ar');
        createTool(rc1Dir, 'ld.lld');

        final Directory ndk28Dir = sdk.directory
            .childDirectory('ndk')
            .childDirectory('28.2.13676358');
        final File clang28 = createTool(ndk28Dir, 'clang');
        createTool(ndk28Dir, 'llvm-ar');
        createTool(ndk28Dir, 'ld.lld');

        // Requesting 27.0.12077973 must NOT falsely match 27.0.12077973-beta1/rc1.
        expect(sdk.getNdkToolchain(ndkVersion: '27.0.12077973')?.clang.path, clang28.path);

        // Requesting the exact prerelease directory name DOES match it.
        expect(sdk.getNdkToolchain(ndkVersion: '27.0.12077973-beta1')?.clang.path, beta1Clang.path);

        // Path traversal attempts must NOT escape `sdk/ndk/`.
        expect(sdk.getNdkToolchain(ndkVersion: '../outside')?.clang.path, clang28.path);
        expect(sdk.getNdkToolchain(ndkVersion: r'..\outside')?.clang.path, clang28.path);

        // Among prereleases of the same numeric version, newer prereleases come first
        // (rc1 > beta2 > beta1), and stable beats all prereleases.
        ndk28Dir.deleteSync(recursive: true);
        expect(
          sdk.getNdkDirectoriesInResolutionOrder().map((Directory dir) => dir.basename).toList(),
          <String>['27.0.12077973-rc1', '27.0.12077973-beta2', '27.0.12077973-beta1'],
        );
        expect(sdk.getNdkToolchain()?.clang.path, rc1Clang.path);

        final Directory stable27Dir = sdk.directory
            .childDirectory('ndk')
            .childDirectory('27.0.12077973');
        final File stable27Clang = createTool(stable27Dir, 'clang');
        createTool(stable27Dir, 'llvm-ar');
        createTool(stable27Dir, 'ld.lld');

        expect(
          sdk.getNdkDirectoriesInResolutionOrder().map((Directory dir) => dir.basename).toList(),
          <String>[
            '27.0.12077973',
            '27.0.12077973-rc1',
            '27.0.12077973-beta2',
            '27.0.12077973-beta1',
          ],
        );
        expect(sdk.getNdkToolchain()?.clang.path, stable27Clang.path);
        expect(sdk.getNdkToolchain(ndkVersion: '27.0.12077973-beta1')?.clang.path, beta1Clang.path);
      },
    );

    test('getNdkToolchain resolves all binaries atomically from a single NDK $operatingSystem', () {
      final localFs = operatingSystem == 'windows'
          ? MemoryFileSystem.test(style: FileSystemStyle.windows)
          : MemoryFileSystem.test();
      final Platform platform = FakePlatform(operatingSystem: operatingSystem);
      final Directory sdkDir = createSdkDirectory(fileSystem: localFs, platform: platform);
      final testConfig = Config.test();
      final testLogger = BufferLogger.test();
      testConfig.setValue('android-sdk', sdkDir.path);

      final sdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: testConfig,
          fs: localFs,
          logger: testLogger,
          platform: platform,
        ),
      );

      Directory createBinDir(String version) {
        return sdk.directory
            .childDirectory('ndk')
            .childDirectory(version)
            .childDirectory('toolchains')
            .childDirectory('llvm')
            .childDirectory('prebuilt')
            .childDirectory(llvmHostDirectoryName[operatingSystem]!)
            .childDirectory('bin')
          ..createSync(recursive: true);
      }

      // Requested NDK 27 is incomplete: has clang and ld.lld, missing llvm-ar.
      final Directory bin27 = createBinDir('27.0.12077973');
      bin27.childFile('clang$extension').createSync();
      bin27.childFile('ld.lld$extension').createSync();

      // Fallback NDK 28 has the complete toolchain.
      final Directory bin28 = createBinDir('28.2.13676358');
      final File clang28 = bin28.childFile('clang$extension')..createSync();
      final File ar28 = bin28.childFile('llvm-ar$extension')..createSync();
      final File ld28 = bin28.childFile('ld.lld$extension')..createSync();

      // Atomic toolchain skips incomplete NDK 27 instead of mixing clang27 with ar28.
      final ({File clang, File ar, File ld})? toolchain = sdk.getNdkToolchain(
        ndkVersion: '27.0.12077973',
      );
      expect(toolchain, isNotNull);
      expect(toolchain!.clang.path, clang28.path);
      expect(toolchain.ar.path, ar28.path);
      expect(toolchain.ld.path, ld28.path);
      expect(
        testLogger.traceText,
        contains('Requested Android NDK version "27.0.12077973" was not used'),
      );
    });

    test(
      'ndkPath takes precedence over ndkVersion while explicit overrides stay highest $operatingSystem',
      () {
        final localFs = operatingSystem == 'windows'
            ? MemoryFileSystem.test(style: FileSystemStyle.windows)
            : MemoryFileSystem.test();
        final Directory customNdkDir = localFs.systemTempDirectory.createTempSync(
          'flutter_custom_ndk_path.',
        );
        final Directory envNdkDir = localFs.systemTempDirectory.createTempSync('flutter_env_ndk.');
        final Directory sdkDir = createSdkDirectory(
          fileSystem: localFs,
          platform: FakePlatform(operatingSystem: operatingSystem),
        );

        void populateToolchain(Directory ndkRoot) {
          final Directory binDir =
              ndkRoot
                  .childDirectory('toolchains')
                  .childDirectory('llvm')
                  .childDirectory('prebuilt')
                  .childDirectory(llvmHostDirectoryName[operatingSystem]!)
                  .childDirectory('bin')
                ..createSync(recursive: true);
          binDir.childFile('clang$extension').createSync();
          binDir.childFile('llvm-ar$extension').createSync();
          binDir.childFile('ld.lld$extension').createSync();
        }

        populateToolchain(customNdkDir);
        populateToolchain(envNdkDir);

        // Works even when `<sdk>/ndk/` does not exist at all.
        final testConfig = Config.test()..setValue('android-sdk', sdkDir.path);
        final testLogger = BufferLogger.test();
        final sdkWithoutEnv = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(
            config: testConfig,
            fs: localFs,
            logger: testLogger,
            platform: FakePlatform(operatingSystem: operatingSystem),
          ),
        );
        final ({File clang, File ar, File ld})? fromNdkPathOnly = sdkWithoutEnv.getNdkToolchain(
          ndkVersion: '28.2.13676358',
          ndkPath: customNdkDir.path,
        );
        expect(fromNdkPathOnly, isNotNull);
        expect(fromNdkPathOnly!.clang.path, startsWith(customNdkDir.path));
        expect(testLogger.traceText, isEmpty);

        // Even when `<sdk>/ndk/28.2.13676358` exists, `ndkPath` beats `ndkVersion`.
        final Directory sdkNdk28 = sdkDir.childDirectory('ndk').childDirectory('28.2.13676358');
        populateToolchain(sdkNdk28);
        final ({File clang, File ar, File ld})? fromNdkPathOverVersion = sdkWithoutEnv
            .getNdkToolchain(ndkVersion: '28.2.13676358', ndkPath: customNdkDir.path);
        expect(fromNdkPathOverVersion, isNotNull);
        expect(fromNdkPathOverVersion!.clang.path, startsWith(customNdkDir.path));

        // Explicit `ANDROID_NDK_HOME` override still beats `ndkPath` and `ndkVersion`.
        final sdkWithEnv = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(
            config: testConfig,
            fs: localFs,
            platform: FakePlatform(
              operatingSystem: operatingSystem,
              environment: <String, String>{kAndroidNdkHome: envNdkDir.path},
            ),
          ),
        );
        final ({File clang, File ar, File ld})? fromEnv = sdkWithEnv.getNdkToolchain(
          ndkVersion: '28.2.13676358',
          ndkPath: customNdkDir.path,
        );
        expect(fromEnv, isNotNull);
        expect(fromEnv!.clang.path, startsWith(envNdkDir.path));

        // Duplicate paths (including trailing separator, and differing case on Windows) are deduplicated.
        final duplicateNdkPath = operatingSystem == 'windows'
            ? '${sdkNdk28.path.toLowerCase()}${localFs.path.separator}'
            : '${sdkNdk28.path}${localFs.path.separator}';
        final List<Directory> dirs = sdkWithoutEnv
            .getNdkDirectoriesInResolutionOrder(
              ndkVersion: '28.2.13676358',
              ndkPath: duplicateNdkPath,
            )
            .toList();
        expect(dirs.length, 1);
        expect(localFs.path.equals(dirs.single.path, sdkNdk28.path), isTrue);

        // Broken ndkPath falls back to requested ndkVersion (over newer SDK NDK) and traces.
        final Directory sdkNdk27 = sdkDir.childDirectory('ndk').childDirectory('27.0.12077973');
        populateToolchain(sdkNdk27);
        final Directory brokenNdkPath = localFs.systemTempDirectory.createTempSync(
          'flutter_broken_ndk_path.',
        );
        final fallbackLogger = BufferLogger.test();
        final sdkWithLogger = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(
            config: testConfig,
            fs: localFs,
            logger: fallbackLogger,
            platform: FakePlatform(operatingSystem: operatingSystem),
          ),
        );
        final ({File clang, File ar, File ld})? fallbackFromBrokenPath = sdkWithLogger
            .getNdkToolchain(ndkVersion: '27.0.12077973', ndkPath: brokenNdkPath.path);
        expect(fallbackFromBrokenPath, isNotNull);
        expect(fallbackFromBrokenPath!.clang.path, startsWith(sdkNdk27.path));
        expect(
          fallbackLogger.traceText,
          contains('Requested Android NDK path "${brokenNdkPath.path}" was not used'),
        );
      },
    );
  }
}

/// A broken SDK installation.
Directory createBrokenSdkDirectory({
  bool withAndroidN = false,
  bool withSdkManager = true,
  required FileSystem fileSystem,
}) {
  final Directory dir = fileSystem.systemTempDirectory.createTempSync('flutter_mock_android_sdk.');
  _createSdkFile(dir, 'licenses/dummy');
  _createSdkFile(dir, 'platform-tools/adb');

  _createSdkFile(dir, 'build-tools/sda/aapt');
  _createSdkFile(dir, 'build-tools/af/aapt');
  _createSdkFile(dir, 'build-tools/ljkasd/aapt');

  _createSdkFile(dir, 'platforms/android-22/android.jar');
  _createSdkFile(dir, 'platforms/android-23/android.jar');

  return dir;
}

void _createSdkFile(Directory dir, String filePath, {String? contents}) {
  final File file = dir.childFile(filePath);
  file.createSync(recursive: true);
  if (contents != null) {
    file.writeAsStringSync(contents, flush: true);
  }
}

Directory createSdkDirectory({
  required FileSystem fileSystem,
  String buildProp = _buildProp,
  String directoryName = 'flutter_mock_android_sdk.',
  Platform? platform,
  bool withAndroidN = false,
  bool withBuildTools = true,
  bool withPlatformTools = true,
  bool withSdkManager = true,
}) {
  platform ??= FakePlatform();
  final Directory dir = fileSystem.systemTempDirectory.createTempSync(directoryName);
  final exe = platform.isWindows ? '.exe' : '';
  final bat = platform.isWindows ? '.bat' : '';

  void createDir(Directory dir, String path) {
    final Directory directory = dir.fileSystem.directory(dir.fileSystem.path.join(dir.path, path));
    directory.createSync(recursive: true);
  }

  createDir(dir, 'licenses');

  if (withPlatformTools) {
    _createSdkFile(dir, 'platform-tools/adb$exe');
  }

  if (withBuildTools) {
    _createSdkFile(dir, 'build-tools/19.1.0/aapt$exe');
    _createSdkFile(dir, 'build-tools/22.0.1/aapt$exe');
    _createSdkFile(dir, 'build-tools/23.0.2/aapt$exe');
    if (withAndroidN) {
      _createSdkFile(dir, 'build-tools/24.0.0-preview/aapt$exe');
    }
  }

  _createSdkFile(dir, 'platforms/android-22/android.jar');
  _createSdkFile(dir, 'platforms/android-23/android.jar');
  if (withAndroidN) {
    _createSdkFile(dir, 'platforms/android-N/android.jar');
    _createSdkFile(dir, 'platforms/android-N/build.prop', contents: buildProp);
  }

  if (withSdkManager) {
    _createSdkFile(dir, 'cmdline-tools/latest/bin/sdkmanager$bat');
  }
  return dir;
}

const _buildProp = r'''
ro.build.version.incremental=1624448
ro.build.version.sdk=24
ro.build.version.codename=REL
''';
