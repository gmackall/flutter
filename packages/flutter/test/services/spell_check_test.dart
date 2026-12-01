// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:ui';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  final TestWidgetsFlutterBinding binding = TestWidgetsFlutterBinding.ensureInitialized();

  test('SuggestionSpan.toString', () {
    const suggestionSpan = SuggestionSpan(TextRange(start: 12, end: 17), <String>['weird']);

    expect(
      suggestionSpan.toString(),
      'SuggestionSpan(range: TextRange(start: 12, end: 17), suggestions: [weird])',
    );
  });

  test('SpellCheckResults.toString', () {
    const suggestionSpan = SuggestionSpan(TextRange(start: 12, end: 17), <String>['weird']);
    const spellCheckResults = SpellCheckResults(
      'i before e except after c is so wierd.',
      <SuggestionSpan>[suggestionSpan],
    );

    expect(
      spellCheckResults.toString(),
      'SpellCheckResults(spellCheckText: i before e except after c is so wierd., suggestionSpans: [SuggestionSpan(range: TextRange(start: 12, end: 17), suggestions: [weird])])',
    );
  });

  test('DefaultSpellCheckService returns null when platform returns null', () async {
    addTearDown(
      () =>
          binding.defaultBinaryMessenger.setMockMethodCallHandler(SystemChannels.spellCheck, null),
    );
    binding.defaultBinaryMessenger.setMockMethodCallHandler(
      SystemChannels.spellCheck,
      (MethodCall call) async => null,
    );

    final service = DefaultSpellCheckService();
    final List<SuggestionSpan>? spans = await service.fetchSpellCheckSuggestions(
      const Locale('en', 'US'),
      'wrold',
    );

    expect(spans, isNull);
  });

  test('DefaultSpellCheckService parses spell check suggestions', () async {
    addTearDown(
      () =>
          binding.defaultBinaryMessenger.setMockMethodCallHandler(SystemChannels.spellCheck, null),
    );
    binding.defaultBinaryMessenger.setMockMethodCallHandler(
      SystemChannels.spellCheck,
      (MethodCall call) async => <Map<String, Object>>[
        <String, Object>{
          'startIndex': 0,
          'endIndex': 5,
          'suggestions': <String>['world', 'word'],
        },
      ],
    );

    final service = DefaultSpellCheckService();
    final List<SuggestionSpan>? spans = await service.fetchSpellCheckSuggestions(
      const Locale('en', 'US'),
      'wrold',
    );

    expect(spans, const <SuggestionSpan>[
      SuggestionSpan(TextRange(start: 0, end: 5), <String>['world', 'word']),
    ]);
  });

  test('DefaultSpellCheckService propagates unexpected PlatformException', () async {
    addTearDown(
      () =>
          binding.defaultBinaryMessenger.setMockMethodCallHandler(SystemChannels.spellCheck, null),
    );
    binding.defaultBinaryMessenger.setMockMethodCallHandler(SystemChannels.spellCheck, (
      MethodCall call,
    ) async {
      throw PlatformException(code: 'error', message: 'NullPointerException');
    });

    final service = DefaultSpellCheckService();
    await expectLater(
      service.fetchSpellCheckSuggestions(const Locale('en', 'US'), 'wrold'),
      throwsA(isA<PlatformException>()),
    );
  });
}
