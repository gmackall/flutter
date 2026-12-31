// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'package:code_assets/code_assets.dart';
import 'package:file/file.dart';
import 'package:file/memory.dart';
import 'package:file_testing/file_testing.dart';
import 'package:flutter_tools/src/android/android_sdk.dart';
import 'package:flutter_tools/src/android/gradle_utils.dart';
import 'package:flutter_tools/src/artifacts.dart';
import 'package:flutter_tools/src/base/config.dart';
import 'package:flutter_tools/src/base/file_system.dart';
import 'package:flutter_tools/src/base/logger.dart';
import 'package:flutter_tools/src/base/platform.dart';
import 'package:flutter_tools/src/base/process.dart';
import 'package:flutter_tools/src/build_info.dart';
import 'package:flutter_tools/src/build_system/build_system.dart';
import 'package:flutter_tools/src/build_system/targets/native_assets.dart';
import 'package:flutter_tools/src/isolated/native_assets/android/native_assets.dart';
import 'package:flutter_tools/src/isolated/native_assets/dart_hook_result.dart';
import 'package:flutter_tools/src/isolated/native_assets/native_assets.dart';
import 'package:flutter_tools/src/isolated/native_assets/targets.dart';
import 'package:hooks/hooks.dart';
import 'package:test/fake.dart';

import '../../../src/common.dart';
import '../../../src/fake_process_manager.dart';
import '../../../src/fakes.dart';
import '../fake_native_assets_build_runner.dart';

void main() {
  late FakeProcessManager processManager;
  late Environment environment;
  late Artifacts artifacts;
  late FileSystem fileSystem;
  late BufferLogger logger;
  late Uri projectUri;

  setUp(() {
    processManager = FakeProcessManager.empty();
    logger = BufferLogger.test();
    artifacts = Artifacts.test();
    fileSystem = MemoryFileSystem.test();
    environment = Environment.test(
      fileSystem.currentDirectory,
      inputs: <String, String>{},
      artifacts: artifacts,
      featureFlags: TestFeatureFlags(),
      processManager: processManager,
      fileSystem: fileSystem,
      logger: logger,
    );
    environment.buildDir.createSync(recursive: true);
    projectUri = environment.projectDir.uri;
  });

  for (final buildMode in <BuildMode>[BuildMode.debug, BuildMode.release]) {
    test(
      'build with assets $buildMode',
      // [intended] Backslashes in commands, but we will never run these commands on Windows.
      skip: const LocalPlatform().isWindows,
      () async {
        final File packageConfig = environment.projectDir.childFile(
          '.dart_tool/package_config.json',
        );
        final Uri nonFlutterTesterAssetUri = environment.buildDir
            .childFile(InstallCodeAssets.nativeAssetsFilename)
            .uri;
        await packageConfig.parent.create();
        await packageConfig.create();
        final File dylibAfterCompiling = fileSystem.file('libbar.so');
        // The mock doesn't create the file, so create it here.
        await dylibAfterCompiling.create();

        final codeAssets = <CodeAsset>[
          CodeAsset(
            package: 'bar',
            name: 'bar.dart',
            linkMode: DynamicLoadingBundled(),
            file: Uri.file('libbar.so'),
          ),
        ];
        final buildRunner = FakeFlutterNativeAssetsBuildRunner(
          packagesWithNativeAssetsResult: <String>['bar'],
          buildResult: buildMode == BuildMode.debug
              ? FakeFlutterNativeAssetsBuilderResult.fromAssets(codeAssets: codeAssets)
              : FakeFlutterNativeAssetsBuilderResult.fromAssets(
                  codeAssetsForLinking: <String, List<CodeAsset>>{'package:bar': codeAssets},
                ),
          linkResult: buildMode == BuildMode.debug
              ? null
              : FakeFlutterNativeAssetsBuilderResult.fromAssets(codeAssets: codeAssets),
        );
        final environmentDefines = <String, String>{
          kBuildMode: buildMode.cliName,
          kMinSdkVersion: minSdkVersion,
        };
        final DartHooksResult result = await runFlutterSpecificHooks(
          environmentDefines: environmentDefines,
          targetPlatform: TargetPlatform.android_arm64,
          projectUri: projectUri,
          fileSystem: fileSystem,
          featureFlags: TestFeatureFlags(
            isNativeAssetsEnabled: true,
            isDartDataAssetsEnabled: true,
          ),
          logger: logger,
          buildRunner: buildRunner,
          buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
          buildDataAssets: true,
          recordedUsesFile: null,
        );
        await installCodeAssets(
          dartHookResult: result,
          environmentDefines: environmentDefines,
          targetPlatform: TargetPlatform.android_arm64,
          projectUri: projectUri,
          fileSystem: fileSystem,
          logger: logger,
          processManager: processManager,
          nativeAssetsFileUri: nonFlutterTesterAssetUri,
          targetUri: projectUri.resolve(
            '${getBuildDirectory(Config.test(), fileSystem)}/native_assets/android/',
          ),
        );
        expect(
          logger.traceText,
          stringContainsInOrder(<String>[
            'Running build hooks for android_arm64.',
            'Running build hooks for android_arm64 done.',
            if (buildMode == BuildMode.release) ...<String>[
              'Running link hooks for android_arm64.',
              'Running link hooks for android_arm64 done.',
            ],
          ]),
        );

        expect(environment.buildDir.childFile('native_assets.json'), exists);
        expect(buildRunner.buildInvocations, 1);
        expect(buildRunner.linkInvocations, buildMode == BuildMode.release ? 1 : 0);
      },
    );
  }

  // Ensure no exceptions for a non installed NDK are thrown if no native
  // assets have to be build.
  test('does not throw if NDK not present but no native assets present', () async {
    final File packageConfig = environment.projectDir.childFile('.dart_tool/package_config.json');
    await packageConfig.create(recursive: true);
    await runFlutterSpecificHooks(
      environmentDefines: <String, String>{
        kBuildMode: BuildMode.debug.cliName,
        kMinSdkVersion: minSdkVersion,
      },
      targetPlatform: TargetPlatform.android_x64,
      projectUri: projectUri,
      fileSystem: fileSystem,
      featureFlags: TestFeatureFlags(isNativeAssetsEnabled: true),
      logger: logger,
      buildRunner: _BuildRunnerWithoutNdk(),
      buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
      buildDataAssets: true,
      recordedUsesFile: null,
    );
    expect(logger.traceText, isNot(contains('Running build hooks for ')));
  });

  test('throw if NDK not present and there are native assets', () async {
    final File packageConfig = environment.projectDir.childFile('.dart_tool/package_config.json');
    await packageConfig.parent.create();
    await packageConfig.create();
    expect(
      await runFlutterSpecificHooks(
        environmentDefines: <String, String>{
          kBuildMode: BuildMode.debug.cliName,
          kMinSdkVersion: minSdkVersion,
        },
        targetPlatform: TargetPlatform.android_arm64,
        projectUri: projectUri,
        fileSystem: fileSystem,
        featureFlags: TestFeatureFlags(isNativeAssetsEnabled: true),
        logger: logger,
        buildRunner: _BuildRunnerWithoutNdk(packagesWithNativeAssetsResult: <String>['bar']),
        buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
        buildDataAssets: true,
        recordedUsesFile: null,
      ),
      isA<DartHooksResult>(),
    );
  });

  test('does not look up AndroidSdk when running data-only build hooks', () async {
    final androidSdkLocator = _CountingAndroidSdkLocator(androidSdk: _FakeAndroidSdk());
    final (:DartHooksResult buildResult, results: _) = await runFlutterSpecificBuildHooks(
      androidSdkLocator: androidSdkLocator,
      environmentDefines: <String, String>{
        kBuildMode: BuildMode.debug.cliName,
        kMinSdkVersion: minSdkVersion,
      },
      targetPlatform: TargetPlatform.android_arm64,
      projectUri: projectUri,
      fileSystem: fileSystem,
      featureFlags: TestFeatureFlags(isNativeAssetsEnabled: true, isDartDataAssetsEnabled: true),
      logger: logger,
      buildRunner: _DelegatingCCompilerConfigBuildRunner(
        logger: logger,
        processManager: processManager,
        packagesWithNativeAssetsResult: <String>['bar'],
      ),
      buildCodeAssets: null,
      buildDataAssets: true,
      visualStudio: null,
    );
    expect(buildResult.codeAssets, isEmpty);
    expect(androidSdkLocator.lookupCount, 0);
  });

  test('looks up AndroidSdk when building code assets on Android', () async {
    final androidSdkLocator = _CountingAndroidSdkLocator(androidSdk: _FakeAndroidSdk());
    final (:DartHooksResult buildResult, results: _) = await runFlutterSpecificBuildHooks(
      androidSdkLocator: androidSdkLocator,
      environmentDefines: <String, String>{
        kBuildMode: BuildMode.debug.cliName,
        kMinSdkVersion: minSdkVersion,
      },
      targetPlatform: TargetPlatform.android_arm64,
      projectUri: projectUri,
      fileSystem: fileSystem,
      featureFlags: TestFeatureFlags(isNativeAssetsEnabled: true, isDartDataAssetsEnabled: true),
      logger: logger,
      buildRunner: _DelegatingCCompilerConfigBuildRunner(
        logger: logger,
        processManager: processManager,
        packagesWithNativeAssetsResult: <String>['bar'],
      ),
      buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
      buildDataAssets: true,
      visualStudio: null,
    );
    expect(buildResult.codeAssets, isEmpty);
    expect(androidSdkLocator.lookupCount, 1);
  });

  const llvmHostDirectoryName = <String, String>{
    'macos': 'darwin-x86_64',
    'linux': 'linux-x86_64',
    'windows': 'windows-x86_64',
  };

  for (final operatingSystem in <String>['windows', 'linux', 'macos']) {
    test(
      'runFlutterSpecificHooks passes configured kNdkVersion toolchain to build and link hooks ($operatingSystem)',
      () async {
        final isWindows = operatingSystem == 'windows';
        final localFs = isWindows
            ? MemoryFileSystem.test(style: FileSystemStyle.windows)
            : MemoryFileSystem.test();
        final extension = isWindows ? '.exe' : '';
        final Platform platform = FakePlatform(operatingSystem: operatingSystem);
        final Directory sdkDir = localFs.systemTempDirectory.createTempSync('android_sdk.');
        sdkDir.childDirectory('platform-tools').createSync(recursive: true);

        void populateNdk(Directory ndkRoot) {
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

        final Directory ndk27 = sdkDir.childDirectory('ndk').childDirectory('27.0.12077973');
        final Directory ndk28 = sdkDir.childDirectory('ndk').childDirectory('28.2.13676358');
        populateNdk(ndk27);
        populateNdk(ndk28);

        final androidSdk = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(
            config: Config.test()..setValue('android-sdk', sdkDir.path),
            fs: localFs,
            logger: logger,
            platform: platform,
          ),
        );

        CCompilerConfig? buildCompiler;
        CCompilerConfig? linkCompiler;
        final buildRunner = _DelegatingCCompilerConfigBuildRunner(
          logger: logger,
          processManager: processManager,
          packagesWithNativeAssetsResult: <String>['bar'],
          onBuild: (BuildInput input) {
            buildCompiler = input.config.code.cCompiler;
            return const FakeFlutterNativeAssetsBuilderResult();
          },
          onLink: (LinkInput input) {
            linkCompiler = input.config.code.cCompiler;
            return const FakeFlutterNativeAssetsBuilderResult();
          },
        );

        await runFlutterSpecificHooks(
          androidSdkLocator: AndroidSdkLocator.fixed(androidSdk),
          environmentDefines: <String, String>{
            kBuildMode: BuildMode.release.cliName,
            kMinSdkVersion: minSdkVersion,
            kNdkVersion: '27.0.12077973',
          },
          targetPlatform: TargetPlatform.android_arm64,
          projectUri: localFs.currentDirectory.uri,
          fileSystem: localFs,
          featureFlags: TestFeatureFlags(
            isNativeAssetsEnabled: true,
            isDartDataAssetsEnabled: true,
          ),
          logger: logger,
          buildRunner: buildRunner,
          buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
          buildDataAssets: true,
          recordedUsesFile: null,
        );

        expect(buildCompiler, isNotNull);
        expect(buildCompiler!.compiler.toFilePath(windows: isWindows), startsWith(ndk27.path));
        expect(buildCompiler!.archiver.toFilePath(windows: isWindows), startsWith(ndk27.path));
        expect(buildCompiler!.linker.toFilePath(windows: isWindows), startsWith(ndk27.path));

        expect(linkCompiler, isNotNull);
        expect(linkCompiler!.compiler.toFilePath(windows: isWindows), startsWith(ndk27.path));
        expect(linkCompiler!.archiver.toFilePath(windows: isWindows), startsWith(ndk27.path));
        expect(linkCompiler!.linker.toFilePath(windows: isWindows), startsWith(ndk27.path));
      },
    );
  }

  for (final operatingSystem in <String>['windows', 'linux', 'macos']) {
    test(
      'runFlutterSpecificBuildHooks prefers kNdkPath over kNdkVersion ($operatingSystem)',
      () async {
        final isWindows = operatingSystem == 'windows';
        final localFs = isWindows
            ? MemoryFileSystem.test(style: FileSystemStyle.windows)
            : MemoryFileSystem.test();
        final extension = isWindows ? '.exe' : '';
        final Platform platform = FakePlatform(operatingSystem: operatingSystem);
        final Directory sdkDir = localFs.systemTempDirectory.createTempSync('android_sdk.');
        final Directory customNdkDir = localFs.systemTempDirectory.createTempSync('custom_ndk.');
        sdkDir.childDirectory('platform-tools').createSync(recursive: true);

        void populateNdk(Directory ndkRoot) {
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

        populateNdk(sdkDir.childDirectory('ndk').childDirectory('28.2.13676358'));
        populateNdk(customNdkDir);

        final androidSdk = AndroidSdk(
          sdkDir,
          toolContext: FakeToolContext(
            config: Config.test()..setValue('android-sdk', sdkDir.path),
            fs: localFs,
            logger: logger,
            platform: platform,
          ),
        );

        CCompilerConfig? buildCompiler;
        final buildRunner = _DelegatingCCompilerConfigBuildRunner(
          logger: logger,
          processManager: processManager,
          packagesWithNativeAssetsResult: <String>['bar'],
          onBuild: (BuildInput input) {
            buildCompiler = input.config.code.cCompiler;
            return const FakeFlutterNativeAssetsBuilderResult();
          },
        );

        await runFlutterSpecificBuildHooks(
          androidSdkLocator: AndroidSdkLocator.fixed(androidSdk),
          environmentDefines: <String, String>{
            kBuildMode: BuildMode.debug.cliName,
            kMinSdkVersion: minSdkVersion,
            kNdkVersion: '28.2.13676358',
            kNdkPath: customNdkDir.path,
          },
          targetPlatform: TargetPlatform.android_arm64,
          projectUri: localFs.currentDirectory.uri,
          fileSystem: localFs,
          featureFlags: TestFeatureFlags(
            isNativeAssetsEnabled: true,
            isDartDataAssetsEnabled: true,
          ),
          logger: logger,
          buildRunner: buildRunner,
          buildCodeAssets: const BuildCodeAssetsOptions(appBuildDirectory: null),
          buildDataAssets: true,
          visualStudio: null,
        );

        expect(buildCompiler, isNotNull);
        expect(
          buildCompiler!.compiler.toFilePath(windows: isWindows),
          startsWith(customNdkDir.path),
        );
        expect(
          buildCompiler!.archiver.toFilePath(windows: isWindows),
          startsWith(customNdkDir.path),
        );
        expect(buildCompiler!.linker.toFilePath(windows: isWindows), startsWith(customNdkDir.path));
      },
    );
  }

  test('cCompilerConfigAndroid emits absolute file URIs for relative ndkPath', () async {
    final platform = FakePlatform();
    final Directory sdkDir = fileSystem.systemTempDirectory.createTempSync('android_sdk.');
    sdkDir.childDirectory('platform-tools').createSync(recursive: true);

    final Directory relativeNdk = fileSystem.currentDirectory.childDirectory('rel_ndk');
    final Directory binDir =
        relativeNdk
            .childDirectory('toolchains')
            .childDirectory('llvm')
            .childDirectory('prebuilt')
            .childDirectory('linux-x86_64')
            .childDirectory('bin')
          ..createSync(recursive: true);
    binDir.childFile('clang').createSync();
    binDir.childFile('llvm-ar').createSync();
    binDir.childFile('ld.lld').createSync();

    final androidSdk = AndroidSdk(
      sdkDir,
      toolContext: FakeToolContext(
        config: Config.test()..setValue('android-sdk', sdkDir.path),
        fs: fileSystem,
        logger: logger,
        platform: platform,
      ),
    );

    final CCompilerConfig? config = await cCompilerConfigAndroid(
      androidSdk: androidSdk,
      ndkPath: 'rel_ndk',
    );
    expect(config, isNotNull);
    expect(config!.compiler.isScheme('file'), isTrue);
    expect(config.archiver.isScheme('file'), isTrue);
    expect(config.linker.isScheme('file'), isTrue);
    expect(config.compiler.toFilePath(windows: false), startsWith(relativeNdk.absolute.path));
    expect(config.archiver.toFilePath(windows: false), startsWith(relativeNdk.absolute.path));
    expect(config.linker.toFilePath(windows: false), startsWith(relativeNdk.absolute.path));
  });

  test(
    'cCompilerConfigAndroid returns null when requested NDK is missing and no NDK is installed',
    () async {
      final platform = FakePlatform();
      final Directory sdkDir = fileSystem.systemTempDirectory.createTempSync('android_sdk.');
      sdkDir.childDirectory('platform-tools').createSync(recursive: true);

      final androidSdk = AndroidSdk(
        sdkDir,
        toolContext: FakeToolContext(
          config: Config.test()..setValue('android-sdk', sdkDir.path),
          fs: fileSystem,
          logger: logger,
          platform: platform,
        ),
      );

      final CCompilerConfig? config = await cCompilerConfigAndroid(
        androidSdk: androidSdk,
        ndkVersion: '27.0.12077973',
      );
      expect(config, isNull);
    },
  );

  test('Environment buildDir changes when kNdkVersion or kNdkPath define changes', () {
    Environment envWith(Map<String, String> defines) {
      return Environment.test(
        fileSystem.currentDirectory,
        defines: <String, String>{
          kBuildMode: BuildMode.debug.cliName,
          kMinSdkVersion: minSdkVersion,
          ...defines,
        },
        artifacts: artifacts,
        featureFlags: TestFeatureFlags(),
        processManager: processManager,
        fileSystem: fileSystem,
        logger: logger,
      );
    }

    final Environment ndk27Env = envWith(<String, String>{kNdkVersion: '27.0.12077973'});
    final Environment ndk28Env = envWith(<String, String>{kNdkVersion: '28.2.13676358'});
    final Environment customPathAEnv = envWith(<String, String>{
      kNdkVersion: '27.0.12077973',
      kNdkPath: '/custom/ndk-a',
    });
    final Environment customPathBEnv = envWith(<String, String>{
      kNdkVersion: '27.0.12077973',
      kNdkPath: '/custom/ndk-b',
    });

    expect(ndk27Env.buildDir.path, isNot(ndk28Env.buildDir.path));
    expect(ndk27Env.buildDir.path, isNot(customPathAEnv.buildDir.path));
    expect(customPathAEnv.buildDir.path, isNot(customPathBEnv.buildDir.path));
  });
}

class _BuildRunnerWithoutNdk extends FakeFlutterNativeAssetsBuildRunner {
  _BuildRunnerWithoutNdk({super.packagesWithNativeAssetsResult = const <String>[]});

  @override
  CCompilerConfig? get ndkCCompilerConfigResult => null;
}

class _DelegatingCCompilerConfigBuildRunner extends FakeFlutterNativeAssetsBuildRunner {
  _DelegatingCCompilerConfigBuildRunner({
    required this.logger,
    required this.processManager,
    super.packagesWithNativeAssetsResult,
    super.onBuild,
    super.onLink,
  });

  final Logger logger;
  final ProcessManager processManager;

  @override
  Future<void> setCCompilerConfig(CodeAssetTarget target) => target.setCCompilerConfig(
    processUtils: ProcessUtils(processManager: processManager, logger: logger),
  );
}

class _CountingAndroidSdkLocator implements AndroidSdkLocator {
  _CountingAndroidSdkLocator({this._androidSdk});

  final AndroidSdk? _androidSdk;
  int lookupCount = 0;

  @override
  AndroidSdk? get androidSdk {
    lookupCount++;
    return _androidSdk;
  }
}

class _FakeAndroidSdk extends Fake implements AndroidSdk {
  @override
  ({File clang, File ar, File ld})? getNdkToolchain({String? ndkVersion, String? ndkPath}) => null;
}
