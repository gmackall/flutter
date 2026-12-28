// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:async';
import 'dart:convert';

import 'package:fake_async/fake_async.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

class TestAssetBundle extends CachingAssetBundle {
  Map<String, int> loadCallCount = <String, int>{};

  @override
  Future<ByteData> load(String key) async {
    loadCallCount[key] = (loadCallCount[key] ?? 0) + 1;
    if (key == 'AssetManifest.json') {
      return ByteData.sublistView(utf8.encode('{"one": ["one"]}'));
    }

    if (key == 'AssetManifest.bin') {
      return const StandardMessageCodec().encodeMessage(<String, Object>{'one': <Object>[]})!;
    }

    if (key == 'AssetManifest.bin.json') {
      // Encode the manifest data that will be used by the app
      final ByteData data = const StandardMessageCodec().encodeMessage(<String, Object>{
        'one': <Object>[],
      })!;
      // Simulate the behavior of NetworkAssetBundle.load here, for web tests
      return ByteData.sublistView(
        utf8.encode(
          json.encode(
            base64.encode(
              // Encode only the actual bytes of the buffer, and no more...
              data.buffer.asUint8List(data.offsetInBytes, data.lengthInBytes),
            ),
          ),
        ),
      );
    }

    if (key == 'counter') {
      return ByteData.sublistView(utf8.encode(loadCallCount[key]!.toString()));
    }

    if (key == 'one') {
      return ByteData(1)..setInt8(0, 49);
    }

    throw FlutterError('key not found');
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('Caching asset bundle test', () async {
    final bundle = TestAssetBundle();

    final ByteData assetData = await bundle.load('one');
    expect(assetData.getInt8(0), equals(49));

    expect(bundle.loadCallCount['one'], 1);

    final String assetString = await bundle.loadString('one');
    expect(assetString, equals('1'));

    expect(bundle.loadCallCount['one'], 2);

    late Object loadException;
    try {
      await bundle.loadString('foo');
    } catch (e) {
      loadException = e;
    }
    expect(loadException, isFlutterError);
  });

  group('CachingAssetBundle caching behavior', () {
    test(
      'caches results for loadString, loadStructuredData, and loadBinaryStructuredData',
      () async {
        final bundle = TestAssetBundle();

        final String firstLoadStringResult = await bundle.loadString('counter');
        final String secondLoadStringResult = await bundle.loadString('counter');
        expect(firstLoadStringResult, '1');
        expect(secondLoadStringResult, '1');

        final String firstLoadStructuredDataResult = await bundle.loadStructuredData(
          'AssetManifest.json',
          (String value) => Future<String>.value('one'),
        );
        final String secondLoadStructuredDataResult = await bundle.loadStructuredData(
          'AssetManifest.json',
          (String value) => Future<String>.value('two'),
        );
        expect(firstLoadStructuredDataResult, 'one');
        expect(secondLoadStructuredDataResult, 'one');

        final String firstLoadStructuredBinaryDataResult = await bundle.loadStructuredBinaryData(
          'AssetManifest.bin',
          (ByteData value) => Future<String>.value('one'),
        );
        final String secondLoadStructuredBinaryDataResult = await bundle.loadStructuredBinaryData(
          'AssetManifest.bin',
          (ByteData value) => Future<String>.value('two'),
        );
        expect(firstLoadStructuredBinaryDataResult, 'one');
        expect(secondLoadStructuredBinaryDataResult, 'one');
      },
    );

    test("clear clears all cached values'", () async {
      final bundle = TestAssetBundle();

      await bundle.loadString('counter');
      bundle.clear();
      final String secondLoadStringResult = await bundle.loadString('counter');
      expect(secondLoadStringResult, '2');

      await bundle.loadStructuredData(
        'AssetManifest.json',
        (String value) => Future<String>.value('one'),
      );
      bundle.clear();
      final String secondLoadStructuredDataResult = await bundle.loadStructuredData(
        'AssetManifest.json',
        (String value) => Future<String>.value('two'),
      );
      expect(secondLoadStructuredDataResult, 'two');

      await bundle.loadStructuredBinaryData(
        'AssetManifest.bin',
        (ByteData value) => Future<String>.value('one'),
      );
      bundle.clear();
      final String secondLoadStructuredBinaryDataResult = await bundle.loadStructuredBinaryData(
        'AssetManifest.bin',
        (ByteData value) => Future<String>.value('two'),
      );
      expect(secondLoadStructuredBinaryDataResult, 'two');
    });

    test('evict evicts a particular key from the cache', () async {
      final bundle = TestAssetBundle();

      await bundle.loadString('counter');
      bundle.evict('counter');
      final String secondLoadStringResult = await bundle.loadString('counter');
      expect(secondLoadStringResult, '2');

      await bundle.loadStructuredData(
        'AssetManifest.json',
        (String value) => Future<String>.value('one'),
      );
      bundle.evict('AssetManifest.json');
      final String secondLoadStructuredDataResult = await bundle.loadStructuredData(
        'AssetManifest.json',
        (String value) => Future<String>.value('two'),
      );
      expect(secondLoadStructuredDataResult, 'two');

      await bundle.loadStructuredBinaryData(
        'AssetManifest.bin',
        (ByteData value) => Future<String>.value('one'),
      );
      bundle.evict('AssetManifest.bin');
      final String secondLoadStructuredBinaryDataResult = await bundle.loadStructuredBinaryData(
        'AssetManifest.bin',
        (ByteData value) => Future<String>.value('two'),
      );
      expect(secondLoadStructuredBinaryDataResult, 'two');
    });

    test('for a given key, subsequent loadStructuredData calls are synchronous after the first call resolves', () async {
      final bundle = TestAssetBundle();
      await bundle.loadStructuredData('one', (String data) => SynchronousFuture<int>(1));
      final Future<int> data = bundle.loadStructuredData(
        'one',
        (String data) => SynchronousFuture<int>(2),
      );
      expect(data, isA<SynchronousFuture<int>>());
      expect(await data, 1);
    });

    test('for a given key, subsequent loadStructuredBinaryData calls are synchronous after the first call resolves', () async {
      final bundle = TestAssetBundle();
      await bundle.loadStructuredBinaryData('one', (ByteData data) => 1);
      final Future<int> data = bundle.loadStructuredBinaryData('one', (ByteData data) => 2);
      expect(data, isA<SynchronousFuture<int>>());
      expect(await data, 1);
    });

    testWidgets('loadStructuredData handles exceptions correctly', (WidgetTester tester) async {
      final bundle = TestAssetBundle();
      try {
        await bundle.loadStructuredData(
          'AssetManifest.json',
          (String value) => Future<String>.error('what do they say?'),
        );
        fail('expected exception did not happen');
      } catch (e) {
        expect(e.toString(), contains('what do they say?'));
      }
    });

    testWidgets('loadStructuredBinaryData handles exceptions correctly', (
      WidgetTester tester,
    ) async {
      final bundle = TestAssetBundle();
      try {
        await bundle.loadStructuredBinaryData(
          'AssetManifest.bin',
          (ByteData value) => Future<String>.error('buy more crystals'),
        );
        fail('expected exception did not happen');
      } catch (e) {
        expect(e.toString(), contains('buy more crystals'));
      }
    });
  });

  test('AssetImage.obtainKey succeeds with ImageConfiguration.empty', () async {
    // This is a regression test for https://github.com/flutter/flutter/issues/12392
    final assetImage = AssetImage('one', bundle: TestAssetBundle());
    final AssetBundleImageKey key = await assetImage.obtainKey(ImageConfiguration.empty);
    expect(key.name, 'one');
    expect(key.scale, 1.0);
  });

  test('NetworkAssetBundle control test', () async {
    final uri = Uri.http('example.org', '/path');
    final bundle = NetworkAssetBundle(uri);
    late FlutterError error;
    try {
      await bundle.load('key');
    } on FlutterError catch (e) {
      error = e;
    }
    expect(error, isNotNull);
    expect(error.diagnostics.length, 2);
    expect(error.diagnostics.last, isA<IntProperty>());
    expect(
      error.toStringDeep(),
      'FlutterError\n'
      '   Unable to load asset: "key".\n'
      '   HTTP status code: 400\n',
    );
  }, skip: isBrowser); // https://github.com/flutter/flutter/issues/39998

  test('toString works as intended', () {
    final uri = Uri.http('example.org', '/path');
    final bundle = NetworkAssetBundle(uri);

    expect(bundle.toString(), 'NetworkAssetBundle#${shortHash(bundle)}($uri)');
  }, skip: isBrowser); // https://github.com/flutter/flutter/issues/39998

  test('Throws expected exceptions when loading not exists asset', () async {
    late final FlutterError error;
    try {
      await rootBundle.load('not-exists');
    } on FlutterError catch (e) {
      error = e;
    }
    expect(
      error.message,
      equals(
        'Unable to load asset: "not-exists".\n'
        'The asset does not exist or has empty data.',
      ),
    );
  });

  test('loadStructuredBinaryData correctly loads ByteData', () async {
    final bundle = TestAssetBundle();
    final Map<Object?, Object?> assetManifest = await bundle.loadStructuredBinaryData(
      'AssetManifest.bin',
      (ByteData data) => const StandardMessageCodec().decodeMessage(data) as Map<Object?, Object?>,
    );
    expect(assetManifest.keys.toList(), equals(<String>['one']));
    expect(assetManifest['one'], <Object>[]);
  });

  group('CachingAssetBundle.loadString caching edge cases', () {
    test('deduplicates concurrent loads and ignores evicted or cleared in-flight loads', () async {
      final completers = <Completer<ByteData>>[];
      final bundle = _CompleterAssetBundle(completers);

      final Future<String> first = bundle.loadString('k');
      final Future<String> duplicate = bundle.loadString('k');
      expect(completers, hasLength(1));

      completers[0].complete(ByteData.sublistView(utf8.encode('first')));
      expect(await first, 'first');
      expect(await duplicate, 'first');
      expect(await bundle.loadString('k'), 'first');
      expect(completers, hasLength(1));

      // Evict while in-flight and replace with a newer load.
      final Future<String> stale = bundle.loadString('replaced');
      bundle.evict('replaced');
      final Future<String> fresh = bundle.loadString('replaced');
      expect(completers, hasLength(3));

      completers[1].complete(ByteData.sublistView(utf8.encode('stale')));
      expect(await stale, 'stale');
      completers[2].complete(ByteData.sublistView(utf8.encode('fresh')));
      expect(await fresh, 'fresh');
      expect(await bundle.loadString('replaced'), 'fresh');
      expect(completers, hasLength(3));

      // Evict while in-flight without a replacement must not resurrect the key.
      final Future<String> evicted = bundle.loadString('evicted');
      bundle.evict('evicted');
      completers[3].complete(ByteData.sublistView(utf8.encode('old')));
      expect(await evicted, 'old');

      final Future<String> reloaded = bundle.loadString('evicted');
      expect(completers, hasLength(5));
      completers[4].complete(ByteData.sublistView(utf8.encode('new')));
      expect(await reloaded, 'new');

      // Clear while in-flight must not populate the cache when the load finishes.
      final Future<String> cleared = bundle.loadString('cleared');
      bundle.clear();
      completers[5].complete(ByteData.sublistView(utf8.encode('before-clear')));
      expect(await cleared, 'before-clear');

      final Future<String> afterClear = bundle.loadString('cleared');
      expect(completers, hasLength(7));
      completers[6].complete(ByteData.sublistView(utf8.encode('after-clear')));
      expect(await afterClear, 'after-clear');

      // A failing stale load after evict must not remove a newer in-flight load.
      final Future<String> staleFail = bundle.loadString('stale-fail');
      bundle.evict('stale-fail');
      final Future<String> replacement = bundle.loadString('stale-fail');
      completers[7].completeError(FlutterError('stale error'));
      await expectLater(staleFail, throwsFlutterError);
      expect(bundle.loadString('stale-fail'), same(replacement));
      completers[8].complete(ByteData.sublistView(utf8.encode('ok')));
      expect(await replacement, 'ok');
    });

    test('does not cache failures and retries on subsequent calls', () async {
      final completers = <Completer<ByteData>>[];
      final bundle = _CompleterAssetBundle(completers);

      final Future<String> failed = bundle.loadString('retry');
      completers[0].completeError(FlutterError('transient'));
      await expectLater(failed, throwsFlutterError);

      final Future<String> succeeded = bundle.loadString('retry');
      expect(completers, hasLength(2));
      completers[1].complete(ByteData.sublistView(utf8.encode('ok')));
      expect(await succeeded, 'ok');

      // Subsequent call hits the cache.
      expect(await bundle.loadString('retry'), 'ok');
      expect(completers, hasLength(2));
    });

    test('supports catchError on cached values and remains asynchronous', () async {
      final bundle = TestAssetBundle();
      expect(await bundle.loadString('one'), '1');

      var completedSynchronously = false;
      final Future<String> cached = bundle
          .loadString('one')
          .catchError((Object _) => 'fallback')
          .whenComplete(() => completedSynchronously = true);
      expect(completedSynchronously, isFalse);
      expect(await cached, '1');
      expect(completedSynchronously, isTrue);
    });

    test('caches empty strings and respects cache: false', () async {
      final bundle = _SyncStringAssetBundle(<String, String>{'empty': ''});
      expect(await bundle.loadString('empty'), '');
      expect(await bundle.loadString('empty'), '');
      expect(bundle.loadCallCount['empty'], 1);

      expect(await bundle.loadString('empty', cache: false), '');
      expect(bundle.loadCallCount['empty'], 2);

      expect(await bundle.loadString('empty'), '');
      expect(bundle.loadCallCount['empty'], 2);
    });
  });

  group('CachingAssetBundle.loadString across widget tests', () {
    final loadCounts = <String, int>{};
    var shouldFailFlaky = false;
    String? firstSharedResult;
    final sharedBundle = _SyncStringAssetBundle(<String, String>{'widget.txt': 'hello-widget'});

    setUpAll(() async {
      rootBundle.clear();
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMessageHandler(
        'flutter/assets',
        (ByteData? message) {
          final String key = utf8.decode(Uint8List.sublistView(message!));
          loadCounts[key] = (loadCounts[key] ?? 0) + 1;
          if (key == 'flaky.txt' && shouldFailFlaky) {
            return SynchronousFuture<ByteData?>(null);
          }
          return SynchronousFuture<ByteData>(ByteData.sublistView(utf8.encode('content:$key')));
        },
      );
      expect(await rootBundle.loadString('preloaded.txt'), 'content:preloaded.txt');
    });

    tearDownAll(() {
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMessageHandler(
        'flutter/assets',
        null,
      );
      rootBundle.clear();
    });

    testWidgets('rootBundle.loadString completes when loading the same asset (first)', (
      WidgetTester tester,
    ) async {
      final String result = await rootBundle.loadString('shared.txt');
      expect(result, 'content:shared.txt');
      expect(loadCounts['shared.txt'], 1);
      if (firstSharedResult != null) {
        expect(result, same(firstSharedResult));
      }
      firstSharedResult = result;
    });

    testWidgets('rootBundle.loadString completes when loading the same asset (second)', (
      WidgetTester tester,
    ) async {
      final String result = await rootBundle.loadString('shared.txt');
      expect(result, 'content:shared.txt');
      expect(loadCounts['shared.txt'], 1);
      if (firstSharedResult != null) {
        expect(result, same(firstSharedResult));
      }
      firstSharedResult = result;
    });

    test('rootBundle.loadString failure in one FakeAsync zone does not hang a later zone', () {
      addTearDown(() {
        shouldFailFlaky = false;
        rootBundle.evict('flaky.txt');
      });
      Object? caughtError;
      FakeAsync().run((FakeAsync async) {
        shouldFailFlaky = true;
        rootBundle
            .loadString('flaky.txt')
            .then<void>((String _) {}, onError: (Object error) => caughtError = error);
        async.flushMicrotasks();
      });
      expect(caughtError, isFlutterError);

      String? recovered;
      FakeAsync().run((FakeAsync async) {
        shouldFailFlaky = false;
        rootBundle.loadString('flaky.txt').then<void>((String value) => recovered = value);
        async.flushMicrotasks();
      });
      expect(recovered, 'content:flaky.txt');
    });

    Widget buildLoaderWidget() {
      return Directionality(
        textDirection: TextDirection.ltr,
        child: FutureBuilder<String>(
          future: sharedBundle.loadString('widget.txt'),
          builder: (BuildContext context, AsyncSnapshot<String> snapshot) {
            return snapshot.hasData ? Text(snapshot.data!) : const SizedBox.shrink();
          },
        ),
      );
    }

    testWidgets('shared CachingAssetBundle resolves in FutureBuilder across tests (first)', (
      WidgetTester tester,
    ) async {
      await tester.pumpWidget(buildLoaderWidget());
      await tester.pumpAndSettle();
      expect(find.text('hello-widget'), findsOneWidget);
      expect(sharedBundle.loadCallCount['widget.txt'], 1);
    });

    testWidgets('shared CachingAssetBundle resolves in FutureBuilder across tests (second)', (
      WidgetTester tester,
    ) async {
      await tester.pumpWidget(buildLoaderWidget());
      await tester.pumpAndSettle();
      expect(find.text('hello-widget'), findsOneWidget);
      expect(sharedBundle.loadCallCount['widget.txt'], 1);
    });

    testWidgets('rootBundle.loadString preloaded in setUpAll resolves inside testWidgets', (
      WidgetTester tester,
    ) async {
      expect(await rootBundle.loadString('preloaded.txt'), 'content:preloaded.txt');
      expect(loadCounts['preloaded.txt'], 1);
    });

    test('rootBundle.loadString loaded in a FakeAsync zone resolves in the outer zone', () async {
      addTearDown(() => rootBundle.evict('cross-zone.txt'));
      String? fakeAsyncResult;
      FakeAsync().run((FakeAsync async) {
        rootBundle.loadString('cross-zone.txt').then<void>((String value) {
          fakeAsyncResult = value;
        });
        async.flushMicrotasks();
      });
      expect(fakeAsyncResult, 'content:cross-zone.txt');
      expect(loadCounts['cross-zone.txt'], 1);

      String? outerResult;
      unawaited(
        rootBundle.loadString('cross-zone.txt').then<void>((String value) => outerResult = value),
      );
      await pumpEventQueue();
      expect(outerResult, 'content:cross-zone.txt');
      expect(loadCounts['cross-zone.txt'], 1);
    });
  });
}

class _CompleterAssetBundle extends CachingAssetBundle {
  _CompleterAssetBundle(this.completers);

  final List<Completer<ByteData>> completers;

  @override
  Future<ByteData> load(String key) {
    final completer = Completer<ByteData>();
    completers.add(completer);
    return completer.future;
  }
}

class _SyncStringAssetBundle extends CachingAssetBundle {
  _SyncStringAssetBundle(this.assets);

  final Map<String, String> assets;
  final Map<String, int> loadCallCount = <String, int>{};

  @override
  Future<ByteData> load(String key) {
    loadCallCount[key] = (loadCallCount[key] ?? 0) + 1;
    final String? value = assets[key];
    if (value == null) {
      throw FlutterError('key not found');
    }
    return SynchronousFuture<ByteData>(ByteData.sublistView(utf8.encode(value)));
  }
}
