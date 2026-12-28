// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

import 'clipboard_utils.dart';
import 'keyboard_utils.dart';

Iterable<SingleActivator> allModifierVariants(LogicalKeyboardKey trigger) {
  const Iterable<bool> trueFalse = <bool>[false, true];
  return trueFalse.expand((bool shift) {
    return trueFalse.expand((bool control) {
      return trueFalse.expand((bool alt) {
        return trueFalse.map(
          (bool meta) =>
              SingleActivator(trigger, shift: shift, control: control, alt: alt, meta: meta),
        );
      });
    });
  });
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final mockClipboard = MockClipboard();

  setUp(() async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMethodCallHandler(
      SystemChannels.platform,
      mockClipboard.handleMethodCall,
    );
    await Clipboard.setData(const ClipboardData(text: 'empty'));
  });

  tearDown(() {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.setMockMethodCallHandler(
      SystemChannels.platform,
      null,
    );
  });

  const testText =
      'Now is the time for\n' // 20
      'all good people\n' // 20 + 16 => 36
      'to come to the aid\n' // 36 + 19 => 55
      'of their country.'; // 55 + 17 => 72
  const testCluster = '👨‍👩‍👦👨‍👩‍👦👨‍👩‍👦'; // 8 * 3

  // Exactly 20 characters each line.
  const testSoftwrapText =
      '0123456789ABCDEFGHIJ'
      '0123456789ABCDEFGHIJ'
      '0123456789ABCDEFGHIJ'
      '0123456789ABCDEFGHIJ';

  const testVerticalText = '1\n2\n3\n4\n5\n6\n7\n8\n9';
  const longText =
      'Lorem ipsum dolor sit amet, consectetur adipiscing elit, '
      'sed do eiusmod tempor incididunt ut labore et dolore magna aliqua. '
      'Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris '
      'nisi ut aliquip ex ea commodo consequat. '
      'Lorem ipsum dolor sit amet, consectetur adipiscing elit, '
      'sed do eiusmod tempor incididunt ut labore et dolore magna aliqua. '
      'Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris '
      'nisi ut aliquip ex ea commodo consequat. ';
  final controller = TextEditingController(text: testText);
  final scrollController = ScrollController();

  final focusNode = FocusNode();
  Widget buildEditableText({
    TextAlign textAlign = TextAlign.left,
    bool readOnly = false,
    bool obscured = false,
    int? maxLines,
    TextStyle style = const TextStyle(fontSize: 10.0),
    bool enableInteractiveSelection = true,
  }) {
    return TestWidgetsApp(
      home: Align(
        alignment: Alignment.topLeft,
        child: SizedBox(
          // Softwrap at exactly 20 characters.
          width: 201,
          height: 200,
          child: EditableText(
            controller: controller,
            showSelectionHandles: true,
            autofocus: true,
            focusNode: focusNode,
            style: style,
            textScaleFactor: 1,
            // Avoid the cursor from taking up width.
            cursorWidth: 0,
            cursorColor: const Color(0xFF2196F3),
            backgroundCursorColor: const Color(0xFF9E9E9E),
            selectionControls: emptyTextSelectionControls,
            keyboardType: TextInputType.text,
            maxLines: obscured ? 1 : maxLines,
            readOnly: readOnly,
            textAlign: textAlign,
            obscureText: obscured,
            enableInteractiveSelection: enableInteractiveSelection,
            scrollController: scrollController,
          ),
        ),
      ),
    );
  }

  group(
    'Common text editing shortcuts: ',
    () {
      final allExceptApple = TargetPlatformVariant.all(
        excluding: <TargetPlatform>{TargetPlatform.macOS, TargetPlatform.iOS},
      );

      group('backspace', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.backspace;

        testWidgets('backspace', (WidgetTester tester) async {
          controller.text = testText;
          // Move the selection to the beginning of the 2nd line (after the newline
          // character).
          controller.selection = const TextSelection.collapsed(
            offset: 20,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'Now is the time forall good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 19));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('backspace readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 20,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 20, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('backspace at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('backspace at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 71));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('backspace inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('backspace at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));
      });

      group('delete: ', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.delete;

        testWidgets('delete', (WidgetTester tester) async {
          controller.text = testText;
          // Move the selection to the beginning of the 2nd line (after the newline
          // character).
          controller.selection = const TextSelection.collapsed(
            offset: 20,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'Now is the time for\n'
            'll good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 20));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('delete readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 20,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 20, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('delete at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'ow is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('delete at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 72, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('delete inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('delete at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 8));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));
      });

      group('Non-collapsed delete', () {
        // This shares the same logic as backspace.
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.delete;

        testWidgets('inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection(baseOffset: 9, extentOffset: 12);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 8));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('at the boundaries of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection(baseOffset: 8, extentOffset: 16);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 8));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('cross-cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection(baseOffset: 1, extentOffset: 9);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, const SingleActivator(trigger));

          expect(controller.text, '👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('cross-cluster obscured text', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection(baseOffset: 1, extentOffset: 9);

          await tester.pumpWidget(buildEditableText(obscured: true));
          await sendKeyCombination(tester, const SingleActivator(trigger));

          // Both emojis that were partially selected are deleted entirely.
          expect(controller.text, '‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));
      });

      group('word modifier + backspace', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.backspace;
        SingleActivator wordModifierBackspace() {
          final bool isApple =
              defaultTargetPlatform == TargetPlatform.macOS ||
              defaultTargetPlatform == TargetPlatform.iOS;
          return SingleActivator(trigger, control: !isApple, alt: isApple);
        }

        testWidgets('WordModifier-backspace', (WidgetTester tester) async {
          controller.text = testText;
          // Place the caret before "people".
          controller.selection = const TextSelection.collapsed(
            offset: 29,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'all people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 24));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 29,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 29, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their ',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 64));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierBackspace());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));
      });

      group('word modifier + delete', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.delete;
        SingleActivator wordModifierDelete() {
          final bool isApple =
              defaultTargetPlatform == TargetPlatform.macOS ||
              defaultTargetPlatform == TargetPlatform.iOS;
          return SingleActivator(trigger, control: !isApple, alt: isApple);
        }

        testWidgets('WordModifier-delete', (WidgetTester tester) async {
          controller.text = testText;
          // Place the caret after "all".
          controller.selection = const TextSelection.collapsed(
            offset: 23,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierDelete());

          expect(
            controller.text,
            'Now is the time for\n'
            'all people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 23));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 23,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, wordModifierDelete());

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 23, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierDelete());

          expect(
            controller.text,
            ' is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierDelete());

          expect(controller.text, testText);
          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 72, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierDelete());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));

        testWidgets('at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, wordModifierDelete());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 8));
        }, variant: TargetPlatformVariant.all(excluding: <TargetPlatform>{TargetPlatform.iOS}));
      });

      group('line modifier + backspace', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.backspace;
        SingleActivator lineModifierBackspace() {
          final bool isApple =
              defaultTargetPlatform == TargetPlatform.macOS ||
              defaultTargetPlatform == TargetPlatform.iOS;
          return SingleActivator(trigger, meta: isApple, alt: !isApple);
        }

        testWidgets('alt-backspace', (WidgetTester tester) async {
          controller.text = testText;
          // Place the caret before "people".
          controller.selection = const TextSelection.collapsed(
            offset: 29,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 20));
        }, variant: TargetPlatformVariant.all());

        testWidgets('softwrap line boundary, upstream', (WidgetTester tester) async {
          controller.text = testSoftwrapText;
          // Place the caret at the end of the 2nd line.
          controller.selection = const TextSelection.collapsed(
            offset: 40,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(
            controller.text,
            '0123456789ABCDEFGHIJ'
            '0123456789ABCDEFGHIJ'
            '0123456789ABCDEFGHIJ',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 20));
        }, variant: TargetPlatformVariant.all());

        testWidgets('softwrap line boundary, downstream', (WidgetTester tester) async {
          controller.text = testSoftwrapText;
          // Place the caret at the beginning of the 3rd line.
          controller.selection = const TextSelection.collapsed(offset: 40);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(controller.selection, const TextSelection.collapsed(offset: 40));
          expect(controller.text, testSoftwrapText);
        }, variant: TargetPlatformVariant.all());

        testWidgets('readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 29,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 29, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(
            controller.text,
            'Now is the time for\n'
            'all good people\n'
            'to come to the aid\n',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 55));
        }, variant: TargetPlatformVariant.all());

        testWidgets('inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierBackspace());

          expect(controller.text, '👨‍👩‍👦👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());
      });

      group('line modifier + delete', () {
        const LogicalKeyboardKey trigger = LogicalKeyboardKey.delete;
        SingleActivator lineModifierDelete() {
          final bool isApple =
              defaultTargetPlatform == TargetPlatform.macOS ||
              defaultTargetPlatform == TargetPlatform.iOS;
          return SingleActivator(trigger, meta: isApple, alt: !isApple);
        }

        testWidgets('alt-delete', (WidgetTester tester) async {
          controller.text = testText;
          // Place the caret after "all".
          controller.selection = const TextSelection.collapsed(
            offset: 23,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(
            controller.text,
            'Now is the time for\n'
            'all\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 23));
        }, variant: TargetPlatformVariant.all());

        testWidgets('softwrap line boundary, upstream', (WidgetTester tester) async {
          controller.text = testSoftwrapText;
          // Place the caret at the end of the 2nd line.
          controller.selection = const TextSelection.collapsed(
            offset: 40,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(controller.text, testSoftwrapText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 40, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('softwrap line boundary, downstream', (WidgetTester tester) async {
          controller.text = testSoftwrapText;
          // Place the caret at the beginning of the 3rd line.
          controller.selection = const TextSelection.collapsed(offset: 40);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(
            controller.text,
            '0123456789ABCDEFGHIJ'
            '0123456789ABCDEFGHIJ'
            '0123456789ABCDEFGHIJ',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 40));
        }, variant: TargetPlatformVariant.all());

        testWidgets('readonly', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 23,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText(readOnly: true));
          await sendKeyCombination(tester, lineModifierDelete());

          expect(controller.text, testText);

          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 23, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('at start', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(
            controller.text,
            '\n'
            'all good people\n'
            'to come to the aid\n'
            'of their country.',
          );

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('at end', (WidgetTester tester) async {
          controller.text = testText;
          controller.selection = const TextSelection.collapsed(
            offset: 72,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(controller.text, testText);
          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 72, affinity: TextAffinity.upstream),
          );
        }, variant: TargetPlatformVariant.all());

        testWidgets('inside of a cluster', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 1,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(controller.text, isEmpty);

          expect(controller.selection, const TextSelection.collapsed(offset: 0));
        }, variant: TargetPlatformVariant.all());

        testWidgets('at cluster boundary', (WidgetTester tester) async {
          controller.text = testCluster;
          controller.selection = const TextSelection.collapsed(
            offset: 8,
            affinity: TextAffinity.upstream,
          );

          await tester.pumpWidget(buildEditableText());
          await sendKeyCombination(tester, lineModifierDelete());

          expect(controller.text, '👨‍👩‍👦');

          expect(controller.selection, const TextSelection.collapsed(offset: 8));
        }, variant: TargetPlatformVariant.all());
      });

      group('Arrow Movement', () {
        group('left', () {
          const LogicalKeyboardKey trigger = LogicalKeyboardKey.arrowLeft;

          testWidgets('at start', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 0);

            await tester.pumpWidget(buildEditableText());

            for (final SingleActivator activator in allModifierVariants(trigger)) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 0),
                reason: activator.toString(),
              );
            }
          }, variant: TargetPlatformVariant.all());

          testWidgets('base arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 20);
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 19));
          }, variant: TargetPlatformVariant.all());

          testWidgets('word modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(
              offset: 7, // Before the first "the"
            );
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger, control: true));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 4));
          }, variant: allExceptApple);

          testWidgets('line modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(
              offset: 24, // Before the "good".
            );
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger, alt: true));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 20));
          }, variant: allExceptApple);
        });

        group('right', () {
          const LogicalKeyboardKey trigger = LogicalKeyboardKey.arrowRight;

          testWidgets('at end', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 72);

            await tester.pumpWidget(buildEditableText());

            for (final SingleActivator activator in allModifierVariants(trigger)) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(controller.selection.isCollapsed, isTrue, reason: activator.toString());
              expect(controller.selection.baseOffset, 72, reason: activator.toString());
            }
          }, variant: TargetPlatformVariant.all());

          testWidgets('base arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 20);
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 21));
          }, variant: TargetPlatformVariant.all());

          testWidgets('word modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(
              offset: 7, // Before the first "the"
            );
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger, control: true));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 10));
          }, variant: allExceptApple);

          testWidgets('line modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(
              offset: 24, // Before the "good".
            );
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(trigger, alt: true));
            await tester.pump();

            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 35, // Before the newline character.
                affinity: TextAffinity.upstream,
              ),
            );
          }, variant: allExceptApple);
        });

        group('With initial non-collapsed selection', () {
          testWidgets('base arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            // The word "all" is selected.
            controller.selection = const TextSelection(baseOffset: 20, extentOffset: 23);
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowLeft));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 20));

            // The word "all" is selected.
            controller.selection = const TextSelection(baseOffset: 23, extentOffset: 20);
            await tester.pump();
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowLeft));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 20));

            // The word "all" is selected.
            controller.selection = const TextSelection(baseOffset: 20, extentOffset: 23);
            await tester.pump();
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowRight));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 23));

            // The word "all" is selected.
            controller.selection = const TextSelection(baseOffset: 23, extentOffset: 20);
            await tester.pump();
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowRight));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 23));
          }, variant: TargetPlatformVariant.all());

          testWidgets('word modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowLeft, control: true),
            );
            await tester.pump();

            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 39, // Before "come".
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowLeft, control: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 20, // Before "all".
                //offset: 39, // Before "come".
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowRight, control: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 46, // After "to".
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowRight, control: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 28, // After "good".
              ),
            );
          }, variant: allExceptApple);

          testWidgets('line modifier + arrow key movement', (WidgetTester tester) async {
            controller.text = testText;
            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
            await tester.pumpWidget(buildEditableText());
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
            );
            await tester.pump();

            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 36, // Before "to".
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 20, // Before "all".
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 54, // After "aid".
                affinity: TextAffinity.upstream,
              ),
            );

            // "good" to "come" is selected.
            controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
            await tester.pump();
            await sendKeyCombination(
              tester,
              const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
            );
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 35, // After "people".
                affinity: TextAffinity.upstream,
              ),
            );
          }, variant: allExceptApple);
        });

        group('vertical movement', () {
          testWidgets('at start', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 0);

            await tester.pumpWidget(buildEditableText());

            for (final SingleActivator activator in allModifierVariants(
              LogicalKeyboardKey.arrowUp,
            )) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(controller.text, testText);
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 0),
                reason: activator.toString(),
              );
            }

            for (final SingleActivator activator in allModifierVariants(
              LogicalKeyboardKey.pageUp,
            )) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(controller.text, testText);
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 0),
                reason: activator.toString(),
              );
            }
          }, variant: TargetPlatformVariant.all());

          testWidgets('at end', (WidgetTester tester) async {
            controller.text = testText;
            controller.selection = const TextSelection.collapsed(offset: 72);

            await tester.pumpWidget(buildEditableText());

            for (final SingleActivator activator in allModifierVariants(
              LogicalKeyboardKey.arrowDown,
            )) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(controller.text, testText);
              expect(controller.selection.baseOffset, 72, reason: activator.toString());
              expect(controller.selection.extentOffset, 72, reason: activator.toString());
            }

            for (final SingleActivator activator in allModifierVariants(
              LogicalKeyboardKey.pageDown,
            )) {
              await sendKeyCombination(tester, activator);
              await tester.pump();

              expect(controller.text, testText);
              expect(controller.selection.baseOffset, 72, reason: activator.toString());
              expect(controller.selection.extentOffset, 72, reason: activator.toString());
            }
          }, variant: TargetPlatformVariant.all());

          testWidgets('run', (WidgetTester tester) async {
            controller.text =
                'aa\n' // 3
                'a\n' // 3 + 2 = 5
                'aa\n' // 5 + 3 = 8
                'aaa\n' // 8 + 4 = 12
                'aaaa'; // 12 + 4 = 16

            controller.selection = const TextSelection.collapsed(offset: 2);
            await tester.pumpWidget(buildEditableText());
            await tester.pump(); // Wait for autofocus to take effect.

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 4, affinity: TextAffinity.upstream),
            );

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 7, affinity: TextAffinity.upstream),
            );

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 10));

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 14));

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 16));

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 10));

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 7, affinity: TextAffinity.upstream),
            );

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 4, affinity: TextAffinity.upstream),
            );

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 2, affinity: TextAffinity.upstream),
            );

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 0));

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(offset: 4, affinity: TextAffinity.upstream),
            );
          }, variant: TargetPlatformVariant.all());

          // Regression test for https://github.com/flutter/flutter/issues/139201.
          // A single line field lays the text out with an unbounded width, so the
          // paint offset of a paragraph that is not left aligned is not zero. That
          // used to invalidate the vertical caret run as soon as it was created,
          // which asserted in debug mode and left the caret in place otherwise.
          testWidgets('run in a single line field that is not left aligned', (
            WidgetTester tester,
          ) async {
            for (final textAlign in <TextAlign>[TextAlign.center, TextAlign.right, TextAlign.end]) {
              controller.text = 'aaaa';
              controller.selection = const TextSelection.collapsed(offset: 2);
              await tester.pumpWidget(buildEditableText(textAlign: textAlign, maxLines: 1));
              await tester.pump(); // Wait for autofocus to take effect.

              // There is only one line, so moving down goes to the end of the
              // text and moving back up goes to the beginning of the text.
              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
              await tester.pump();
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 4),
                reason: '$textAlign',
              );

              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
              await tester.pump();
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 0),
                reason: '$textAlign',
              );
            }
          }, variant: TargetPlatformVariant.all());

          testWidgets(
            'run with page down/up',
            (WidgetTester tester) async {
              controller.text =
                  'aa\n' // 3
                  'a\n' // 3 + 2 = 5
                  'aa\n' // 5 + 3 = 8
                  'aaa\n' // 8 + 4 = 12
                  '${"aaa\n" * 50}'
                  'aaaa';

              controller.selection = const TextSelection.collapsed(offset: 2);
              await tester.pumpWidget(buildEditableText());

              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
              await tester.pump();
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 4, affinity: TextAffinity.upstream),
              );

              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.pageDown));
              await tester.pump();
              expect(controller.selection, const TextSelection.collapsed(offset: 82));

              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
              await tester.pump();
              expect(controller.selection, const TextSelection.collapsed(offset: 78));

              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.pageUp));
              await tester.pump();
              expect(
                controller.selection,
                const TextSelection.collapsed(offset: 2, affinity: TextAffinity.upstream),
              );
            },
            variant: TargetPlatformVariant.all(
              excluding: <TargetPlatform>{TargetPlatform.iOS, TargetPlatform.macOS},
            ),
          ); // intended: on macOS Page Up/Down only scrolls

          testWidgets('run can be interrupted by layout changes', (WidgetTester tester) async {
            controller.text =
                'aa\n' // 3
                'a\n' // 3 + 2 = 5
                'aa\n' // 5 + 3 = 8
                'aaa\n' // 8 + 4 = 12
                'aaaa'; // 12 + 4 = 16

            controller.selection = const TextSelection.collapsed(offset: 2);
            await tester.pumpWidget(buildEditableText());

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 0));

            // Layout changes.
            await tester.pumpWidget(buildEditableText(textAlign: TextAlign.right));
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();

            expect(controller.selection, const TextSelection.collapsed(offset: 3));
          }, variant: TargetPlatformVariant.all());

          testWidgets('run can be interrupted by selection changes', (WidgetTester tester) async {
            controller.text =
                'aa\n' // 3
                'a\n' // 3 + 2 = 5
                'aa\n' // 5 + 3 = 8
                'aaa\n' // 8 + 4 = 12
                'aaaa'; // 12 + 4 = 16

            controller.selection = const TextSelection.collapsed(offset: 2);
            await tester.pumpWidget(buildEditableText());

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
            await tester.pump();
            expect(controller.selection, const TextSelection.collapsed(offset: 0));

            controller.selection = const TextSelection.collapsed(offset: 1);
            await tester.pump();
            controller.selection = const TextSelection.collapsed(offset: 0);
            await tester.pump();

            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
            await tester.pump();
            expect(
              controller.selection,
              const TextSelection.collapsed(
                offset: 3, // Would have been 4 if the run wasn't interrupted.
              ),
            );
          }, variant: TargetPlatformVariant.all());

          testWidgets('long run with fractional text height', (WidgetTester tester) async {
            controller.text = "${'źdźbło\n' * 49}źdźbło";
            controller.selection = const TextSelection.collapsed(offset: 2);
            await tester.pumpWidget(
              buildEditableText(style: const TextStyle(fontSize: 13.0, height: 1.17)),
            );

            for (var i = 1; i <= 49; i++) {
              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
              await tester.pump();
              expect(
                controller.selection,
                TextSelection.collapsed(offset: 2 + i * 7),
                reason: 'line $i',
              );
            }

            for (var i = 49; i >= 1; i--) {
              await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowUp));
              await tester.pump();
              expect(
                controller.selection,
                TextSelection.collapsed(offset: 2 + (i - 1) * 7),
                reason: 'line $i',
              );
            }
          }, variant: TargetPlatformVariant.all());

          // Regression test for https://github.com/flutter/flutter/issues/139196.
          testWidgets('does not create invalid selection', (WidgetTester tester) async {
            controller.value = const TextEditingValue(
              text: 'A',
              selection: TextSelection.collapsed(offset: 1),
            );
            await tester.pumpWidget(buildEditableText());
            controller.value = const TextEditingValue(
              text: 'AA',
              selection: TextSelection.collapsed(offset: 2),
            );
            await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.arrowDown));
          }, variant: TargetPlatformVariant.all());
        });
      });
    },
    skip: kIsWeb, // [intended] on web these keys are handled by the browser.
  );

  group('macOS shortcuts', () {
    final macOSOnly = TargetPlatformVariant.only(TargetPlatform.macOS);

    testWidgets('word modifier + arrowLeft', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(
        offset: 7, // Before the first "the"
      );
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
      );
      await tester.pump();

      expect(controller.selection, const TextSelection.collapsed(offset: 4));
    }, variant: macOSOnly);

    testWidgets('word modifier + arrowRight', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(
        offset: 7, // Before the first "the"
      );
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
      );
      await tester.pump();

      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 10, // after the first "the"
        ),
      );
    }, variant: macOSOnly);

    testWidgets('line modifier + arrowLeft', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(
        offset: 24, // Before the "good".
      );
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
      );
      await tester.pump();

      expect(controller.selection, const TextSelection.collapsed(offset: 20));
    }, variant: macOSOnly);

    testWidgets('line modifier + arrowRight', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(
        offset: 24, // Before the "good".
      );
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
      );
      await tester.pump();

      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 35, // Before the newline character.
          affinity: TextAffinity.upstream,
        ),
      );
    }, variant: macOSOnly);

    testWidgets('word modifier + arrow key movement', (WidgetTester tester) async {
      controller.text = testText;
      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
      );
      await tester.pump();

      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 39, // Before "come".
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 20, // Before "all".
          //offset: 39, // Before "come".
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 46, // After "to".
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 28, // After "good".
        ),
      );
    }, variant: macOSOnly);

    testWidgets('line modifier + arrow key movement', (WidgetTester tester) async {
      controller.text = testText;
      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
      );
      await tester.pump();

      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 36, // Before "to".
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 20, // Before "all".
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 54, // After "aid".
          affinity: TextAffinity.upstream,
        ),
      );

      // "good" to "come" is selected.
      controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
      await tester.pump();
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
      );
      await tester.pump();
      expect(
        controller.selection,
        const TextSelection.collapsed(
          offset: 35, // After "people".
          affinity: TextAffinity.upstream,
        ),
      );
    }, variant: macOSOnly);
  }, skip: kIsWeb); // [intended] on web these keys are handled by the browser.

  group('Web does not accept', () {
    final allExceptApple = TargetPlatformVariant.all(
      excluding: <TargetPlatform>{TargetPlatform.iOS, TargetPlatform.macOS},
    );
    const appleOnly = TargetPlatformVariant(<TargetPlatform>{
      TargetPlatform.macOS,
      TargetPlatform.iOS,
    });
    group('macOS shortcuts', () {
      testWidgets('word modifier + arrowLeft', (WidgetTester tester) async {
        controller.text = testText;
        controller.selection = const TextSelection.collapsed(
          offset: 7, // Before the first "the"
        );
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
        );
        await tester.pump();

        expect(controller.selection, const TextSelection.collapsed(offset: 7));
      }, variant: appleOnly);

      testWidgets('word modifier + arrowRight', (WidgetTester tester) async {
        controller.text = testText;
        controller.selection = const TextSelection.collapsed(
          offset: 7, // Before the first "the"
        );
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
        );
        await tester.pump();

        expect(controller.selection, const TextSelection.collapsed(offset: 7));
      }, variant: appleOnly);

      testWidgets('line modifier + arrowLeft', (WidgetTester tester) async {
        controller.text = testText;
        controller.selection = const TextSelection.collapsed(
          offset: 24, // Before the "good".
        );
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
        );
        await tester.pump();

        expect(controller.selection, const TextSelection.collapsed(offset: 24));
      }, variant: appleOnly);

      testWidgets('line modifier + arrowRight', (WidgetTester tester) async {
        controller.text = testText;
        controller.selection = const TextSelection.collapsed(
          offset: 24, // Before the "good".
        );
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
        );
        await tester.pump();

        expect(
          controller.selection,
          const TextSelection.collapsed(
            offset: 24, // Before the newline character.
          ),
        );
      }, variant: appleOnly);

      testWidgets('word modifier + arrow key movement', (WidgetTester tester) async {
        controller.text = testText;
        controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
        );
        await tester.pump();

        expect(controller.selection, const TextSelection(baseOffset: 24, extentOffset: 43));

        controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, alt: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 43, extentOffset: 24));

        controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 24, extentOffset: 43));

        // "good" to "come" is selected.
        controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, alt: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 43, extentOffset: 24));
      }, variant: appleOnly);

      testWidgets('line modifier + arrow key movement', (WidgetTester tester) async {
        controller.text = testText;
        // "good" to "come" is selected.
        controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
        await tester.pumpWidget(buildEditableText());
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
        );
        await tester.pump();

        expect(controller.selection, const TextSelection(baseOffset: 24, extentOffset: 43));

        // "good" to "come" is selected.
        controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowLeft, meta: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 43, extentOffset: 24));

        // "good" to "come" is selected.
        controller.selection = const TextSelection(baseOffset: 24, extentOffset: 43);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 24, extentOffset: 43));

        // "good" to "come" is selected.
        controller.selection = const TextSelection(baseOffset: 43, extentOffset: 24);
        await tester.pump();
        await sendKeyCombination(
          tester,
          const SingleActivator(LogicalKeyboardKey.arrowRight, meta: true),
        );
        await tester.pump();
        expect(controller.selection, const TextSelection(baseOffset: 43, extentOffset: 24));
      }, variant: appleOnly);
    });

    testWidgets('vertical movement outside of selection', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(offset: 0);

      await tester.pumpWidget(buildEditableText());

      for (final SingleActivator activator in allModifierVariants(LogicalKeyboardKey.arrowDown)) {
        // Skip for the shift shortcut since web accepts it.
        if (activator.shift) {
          continue;
        }
        await sendKeyCombination(tester, activator);
        await tester.pump();

        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection.collapsed(offset: 0),
          reason: activator.toString(),
        );
      }
    }, variant: TargetPlatformVariant.all());

    testWidgets('select all non apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(offset: 0);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.keyA, control: true),
      );
      await tester.pump();

      expect(controller.selection, const TextSelection.collapsed(offset: 0));
    }, variant: allExceptApple);

    testWidgets('select all apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(offset: 0);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.keyA, meta: true));
      await tester.pump();

      expect(controller.selection, const TextSelection.collapsed(offset: 0));
    }, variant: appleOnly);

    testWidgets('copy non apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection(baseOffset: 0, extentOffset: 4);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.keyC, control: true),
      );
      await tester.pump();

      final clipboardData = mockClipboard.clipboardData as Map<String, dynamic>;
      expect(clipboardData['text'], 'empty');
    }, variant: allExceptApple);

    testWidgets('copy apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection(baseOffset: 0, extentOffset: 4);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.keyC, meta: true));
      await tester.pump();

      final clipboardData = mockClipboard.clipboardData as Map<String, dynamic>;
      expect(clipboardData['text'], 'empty');
    }, variant: appleOnly);

    testWidgets('cut non apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection(baseOffset: 0, extentOffset: 4);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.keyX, control: true),
      );
      await tester.pump();

      final clipboardData = mockClipboard.clipboardData as Map<String, dynamic>;
      expect(clipboardData['text'], 'empty');
      expect(controller.selection, const TextSelection(baseOffset: 0, extentOffset: 4));
    }, variant: allExceptApple);

    testWidgets('cut apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection(baseOffset: 0, extentOffset: 4);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.keyX, meta: true));
      await tester.pump();

      final clipboardData = mockClipboard.clipboardData as Map<String, dynamic>;
      expect(clipboardData['text'], 'empty');
      expect(controller.selection, const TextSelection(baseOffset: 0, extentOffset: 4));
    }, variant: appleOnly);

    testWidgets('paste non apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(offset: 0);
      mockClipboard.clipboardData = <String, dynamic>{'text': 'some text'};
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(
        tester,
        const SingleActivator(LogicalKeyboardKey.keyV, control: true),
      );
      await tester.pump();
      expect(controller.selection, const TextSelection.collapsed(offset: 0));
      expect(controller.text, testText);
    }, variant: allExceptApple);

    testWidgets('paste apple', (WidgetTester tester) async {
      controller.text = testText;
      controller.selection = const TextSelection.collapsed(offset: 0);
      mockClipboard.clipboardData = <String, dynamic>{'text': 'some text'};
      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, const SingleActivator(LogicalKeyboardKey.keyV, meta: true));
      await tester.pump();
      expect(controller.selection, const TextSelection.collapsed(offset: 0));
      expect(controller.text, testText);
    }, variant: appleOnly);
  }, skip: !kIsWeb); // [intended] specific tests target web.

  group('Web does accept', () {
    final macOSOnly = TargetPlatformVariant.only(TargetPlatform.macOS);
    const desktopExceptMacOS = TargetPlatformVariant(<TargetPlatform>{
      TargetPlatform.linux,
      TargetPlatform.windows,
    });

    testWidgets('select up', (WidgetTester tester) async {
      const selectUp = SingleActivator(LogicalKeyboardKey.arrowUp, shift: true);
      controller.text = testVerticalText;
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectUp);
      await tester.pump();

      expect(controller.text, testVerticalText);
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 3), // selection extends upwards from 5
        reason: selectUp.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select down', (WidgetTester tester) async {
      const selectDown = SingleActivator(LogicalKeyboardKey.arrowDown, shift: true);
      controller.text = testVerticalText;
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectDown);
      await tester.pump();

      expect(controller.text, testVerticalText);
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 7), // selection extends downwards from 5
        reason: selectDown.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select all up', (WidgetTester tester) async {
      final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
      final selectAllUp = isMacOS
          ? const SingleActivator(LogicalKeyboardKey.arrowUp, shift: true, meta: true)
          : const SingleActivator(LogicalKeyboardKey.arrowUp, shift: true, alt: true);
      controller.text = testVerticalText;
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectAllUp);
      await tester.pump();

      expect(controller.text, testVerticalText);
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 0), // selection extends all the way up
        reason: selectAllUp.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select all down', (WidgetTester tester) async {
      final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
      final selectAllDown = isMacOS
          ? const SingleActivator(LogicalKeyboardKey.arrowDown, shift: true, meta: true)
          : const SingleActivator(LogicalKeyboardKey.arrowDown, shift: true, alt: true);
      controller.text = testVerticalText;
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectAllDown);
      await tester.pump();

      expect(controller.text, testVerticalText);
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 17), // selection extends all the way down
        reason: selectAllDown.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select left', (WidgetTester tester) async {
      const selectLeft = SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectLeft);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 4),
        reason: selectLeft.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select right', (WidgetTester tester) async {
      const selectRight = SingleActivator(LogicalKeyboardKey.arrowRight, shift: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectRight);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 6),
        reason: selectRight.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select left should not expand selection if selection is disabled', (
      WidgetTester tester,
    ) async {
      const selectLeft = SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText(enableInteractiveSelection: false));
      await sendKeyCombination(tester, selectLeft);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection.collapsed(offset: 4), // should not expand selection
        reason: selectLeft.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select right should not expand selection if selection is disabled', (
      WidgetTester tester,
    ) async {
      const selectRight = SingleActivator(LogicalKeyboardKey.arrowRight, shift: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText(enableInteractiveSelection: false));
      await sendKeyCombination(tester, selectRight);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection.collapsed(offset: 6), // should not expand selection
        reason: selectRight.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select all left', (WidgetTester tester) async {
      final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
      final selectAllLeft = isMacOS
          ? const SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true, meta: true)
          : const SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true, alt: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectAllLeft);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 0),
        reason: selectAllLeft.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());

    testWidgets('select all right', (WidgetTester tester) async {
      final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
      final selectAllRight = isMacOS
          ? const SingleActivator(LogicalKeyboardKey.arrowRight, shift: true, meta: true)
          : const SingleActivator(LogicalKeyboardKey.arrowRight, shift: true, alt: true);
      controller.text = 'testing';
      controller.selection = const TextSelection.collapsed(offset: 5);

      await tester.pumpWidget(buildEditableText());
      await sendKeyCombination(tester, selectAllRight);
      await tester.pump();

      expect(controller.text, 'testing');
      expect(
        controller.selection,
        const TextSelection(baseOffset: 5, extentOffset: 7),
        reason: selectAllRight.toString(),
      );
    }, variant: TargetPlatformVariant.desktop());
    group('macOS only', () {
      testWidgets('pageUp scrolls 80% of viewport dimension upwards', (WidgetTester tester) async {
        const pageUp = SingleActivator(LogicalKeyboardKey.pageUp);

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: controller.text.length);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, pageUp);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          TextSelection.collapsed(offset: controller.text.length), // selection stays the same.
          reason: pageUp.toString(),
        );

        // default page up/down scroll increment is 80% of viewport dimension.
        final double newOffset =
            initialScrollOffset - (0.8 * scrollController.position.viewportDimension);

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);

      testWidgets('pageUp + shift scrolls upwards and modifies selection', (
        WidgetTester tester,
      ) async {
        const pageUp = SingleActivator(LogicalKeyboardKey.pageUp, shift: true);

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: controller.text.length);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, pageUp);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          TextSelection(baseOffset: controller.text.length, extentOffset: 232),
          reason: pageUp.toString(),
        );

        expect(scrollController.offset, lessThan(initialScrollOffset));
      }, variant: macOSOnly);

      testWidgets('pageDown scrolls 80% of viewport dimension downwards', (
        WidgetTester tester,
      ) async {
        const pageDown = SingleActivator(LogicalKeyboardKey.pageDown);

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: 0);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, pageDown);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          const TextSelection.collapsed(offset: 0), // selection stays the same.
          reason: pageDown.toString(),
        );

        // default page up/down scroll increment is 80% of viewport dimension.
        final double newOffset =
            initialScrollOffset + (0.8 * scrollController.position.viewportDimension);

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);

      testWidgets('pageDown + shift scrolls downwards and modifies selection', (
        WidgetTester tester,
      ) async {
        const pageDown = SingleActivator(LogicalKeyboardKey.pageDown, shift: true);

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: 0);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, pageDown);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 238),
          reason: pageDown.toString(),
        );

        expect(scrollController.offset, greaterThan(initialScrollOffset));
      }, variant: macOSOnly);

      testWidgets('end scrolls to the end of the text field', (WidgetTester tester) async {
        const end = SingleActivator(LogicalKeyboardKey.end);

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: 0);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, end);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          const TextSelection.collapsed(offset: 0), // selection stays the same.
          reason: end.toString(),
        );

        // scrolls to end.
        final double newOffset = scrollController.position.maxScrollExtent;

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);

      testWidgets('end + shift scrolls to the end of the text field and selects everything', (
        WidgetTester tester,
      ) async {
        const end = SingleActivator(LogicalKeyboardKey.end, shift: true);

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: 0);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, end);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          TextSelection(baseOffset: 0, extentOffset: controller.text.length), // selection changes.
          reason: end.toString(),
        );

        // scrolls to end.
        final double newOffset = scrollController.position.maxScrollExtent;

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);

      testWidgets('home scrolls to the beginning of the text field', (WidgetTester tester) async {
        const home = SingleActivator(LogicalKeyboardKey.home);

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: controller.text.length);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, home);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          TextSelection.collapsed(offset: controller.text.length), // selection stays the same.
          reason: home.toString(),
        );

        // scrolls to beginning.
        const double newOffset = 0;

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);

      testWidgets('home + shift scrolls to the beginning of text field and selects everything', (
        WidgetTester tester,
      ) async {
        const home = SingleActivator(LogicalKeyboardKey.home, shift: true);

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: controller.text.length);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, home);
        await tester.pump();

        expect(controller.text, longText);
        expect(
          controller.selection,
          TextSelection(baseOffset: controller.text.length, extentOffset: 0), // selection changes.
          reason: home.toString(),
        );

        // scrolls to beginning.
        const double newOffset = 0;

        expect(scrollController.offset, newOffset);
      }, variant: macOSOnly);
    });

    group('non-macOS', () {
      testWidgets('pageUp scrolls up and modifies selection', (WidgetTester tester) async {
        const pageUp = SingleActivator(LogicalKeyboardKey.pageUp);

        final int initialSelectionOffset = controller.text.length;

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, pageUp);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isTrue);
        expect(controller.selection.baseOffset, lessThan(initialSelectionOffset));
        expect(scrollController.offset, lessThan(initialScrollOffset));
      }, variant: desktopExceptMacOS);

      testWidgets('pageUp + shift scrolls up and modifies selection', (WidgetTester tester) async {
        const pageUp = SingleActivator(LogicalKeyboardKey.pageUp, shift: true);

        final int initialSelectionOffset = controller.text.length;

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, pageUp);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isFalse);
        expect(controller.selection.baseOffset, initialSelectionOffset);
        expect(controller.selection.extentOffset, lessThan(initialSelectionOffset));
        expect(scrollController.offset, lessThan(initialScrollOffset));
      }, variant: desktopExceptMacOS);

      testWidgets('pageDown scrolls down and modifies selection', (WidgetTester tester) async {
        const pageDown = SingleActivator(LogicalKeyboardKey.pageDown);

        const initialSelectionOffset = 0;

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, pageDown);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isTrue);
        expect(controller.selection.baseOffset, greaterThan(initialSelectionOffset));
        expect(scrollController.offset, greaterThan(initialScrollOffset));
      }, variant: desktopExceptMacOS);

      testWidgets('pageDown + shift scrolls down and modifies selection', (
        WidgetTester tester,
      ) async {
        const pageDown = SingleActivator(LogicalKeyboardKey.pageDown, shift: true);

        const initialSelectionOffset = 0;

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, pageDown);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isFalse);
        expect(controller.selection.baseOffset, initialSelectionOffset);
        expect(controller.selection.extentOffset, greaterThan(initialSelectionOffset));
        expect(scrollController.offset, greaterThan(initialScrollOffset));
      }, variant: desktopExceptMacOS);

      testWidgets('end moves selection to the end of the line, no scroll', (
        WidgetTester tester,
      ) async {
        const end = SingleActivator(LogicalKeyboardKey.end);
        const initialSelectionOffset = 0;

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, end);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isTrue);
        expect(controller.selection.baseOffset, greaterThan(initialSelectionOffset));
        expect(scrollController.offset, initialScrollOffset); // no scroll.
      }, variant: desktopExceptMacOS);

      testWidgets('end + shift highlights selection to the end of the line, no scroll', (
        WidgetTester tester,
      ) async {
        const end = SingleActivator(LogicalKeyboardKey.end, shift: true);
        const initialSelectionOffset = 0;

        controller.text = longText;
        controller.selection = const TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, 0);
        await sendKeyCombination(tester, end);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isFalse);
        expect(controller.selection.baseOffset, initialSelectionOffset);
        expect(controller.selection.extentOffset, greaterThan(initialSelectionOffset));
        expect(scrollController.offset, initialScrollOffset); // no scroll.
      }, variant: desktopExceptMacOS);

      testWidgets('home moves selection to the beginning of the line, no scroll', (
        WidgetTester tester,
      ) async {
        const home = SingleActivator(LogicalKeyboardKey.home);
        final int initialSelectionOffset = controller.text.length;

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, home);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isTrue);
        expect(controller.selection.baseOffset, lessThan(initialSelectionOffset));
        expect(scrollController.offset, initialScrollOffset); // no scroll.
      }, variant: desktopExceptMacOS);

      testWidgets('home + shift highlights selection to the beginning of the line, no scroll', (
        WidgetTester tester,
      ) async {
        const home = SingleActivator(LogicalKeyboardKey.home, shift: true);
        final int initialSelectionOffset = controller.text.length;

        controller.text = longText;
        controller.selection = TextSelection.collapsed(offset: initialSelectionOffset);

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        final double initialScrollOffset = scrollController.offset;

        expect(initialScrollOffset, scrollController.position.maxScrollExtent);
        await sendKeyCombination(tester, home);
        await tester.pump();

        expect(controller.text, longText);
        expect(controller.selection.isCollapsed, isFalse);
        expect(controller.selection.baseOffset, initialSelectionOffset);
        expect(controller.selection.extentOffset, lessThan(initialSelectionOffset));
        expect(scrollController.offset, initialScrollOffset); // no scroll.
      }, variant: desktopExceptMacOS);

      testWidgets(
        'end + ctrl scrolls to the end of the text field and changes selection on Windows',
        (WidgetTester tester) async {
          const end = SingleActivator(LogicalKeyboardKey.end, control: true);

          controller.text = longText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
          await tester.pumpAndSettle();

          final double initialScrollOffset = scrollController.offset;

          expect(initialScrollOffset, 0);
          await sendKeyCombination(tester, end);
          await tester.pump();

          expect(controller.text, longText);
          expect(
            controller.selection,
            TextSelection.collapsed(offset: controller.text.length), // selection goes to end.
            reason: end.toString(),
          );

          // scrolls to end.
          final double newOffset = scrollController.position.maxScrollExtent;

          expect(scrollController.offset, newOffset);
        },
        variant: TargetPlatformVariant.only(TargetPlatform.windows),
      );

      testWidgets(
        'end + shift + ctrl scrolls to the end of the text field and highlights everything on Windows',
        (WidgetTester tester) async {
          const end = SingleActivator(LogicalKeyboardKey.end, control: true, shift: true);

          controller.text = longText;
          controller.selection = const TextSelection.collapsed(offset: 0);

          await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
          await tester.pumpAndSettle();

          final double initialScrollOffset = scrollController.offset;

          expect(initialScrollOffset, 0);
          await sendKeyCombination(tester, end);
          await tester.pump();

          expect(controller.text, longText);
          expect(
            controller.selection,
            TextSelection(
              baseOffset: 0,
              extentOffset: controller.text.length,
            ), // selection goes to end.
            reason: end.toString(),
          );

          // scrolls to end.
          final double newOffset = scrollController.position.maxScrollExtent;

          expect(scrollController.offset, newOffset);
        },
        variant: TargetPlatformVariant.only(TargetPlatform.windows),
      );

      testWidgets(
        'home + ctrl scrolls to the beginning of the text field and changes selection on Windows',
        (WidgetTester tester) async {
          const home = SingleActivator(LogicalKeyboardKey.home, control: true);

          controller.text = longText;
          controller.selection = TextSelection.collapsed(offset: controller.text.length);

          await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
          await tester.pumpAndSettle();

          final double initialScrollOffset = scrollController.offset;

          expect(initialScrollOffset, scrollController.position.maxScrollExtent);
          await sendKeyCombination(tester, home);
          await tester.pump();

          expect(controller.text, longText);
          expect(
            controller.selection,
            const TextSelection.collapsed(offset: 0), // selection goes to beginning.
            reason: home.toString(),
          );

          // scrolls to beginning.
          const double newOffset = 0;

          expect(scrollController.offset, newOffset);
        },
        variant: TargetPlatformVariant.only(TargetPlatform.windows),
      );

      testWidgets(
        'home + shift + ctrl scrolls to the beginning of the text field and highlights everything on Windows',
        (WidgetTester tester) async {
          const home = SingleActivator(LogicalKeyboardKey.home, control: true, shift: true);

          controller.text = longText;
          controller.selection = TextSelection.collapsed(offset: controller.text.length);

          await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
          await tester.pumpAndSettle();

          final double initialScrollOffset = scrollController.offset;

          expect(initialScrollOffset, scrollController.position.maxScrollExtent);
          await sendKeyCombination(tester, home);
          await tester.pump();

          expect(controller.text, longText);
          expect(
            controller.selection,
            TextSelection(
              baseOffset: controller.text.length,
              extentOffset: 0,
            ), // selection goes to beginning.
            reason: home.toString(),
          );

          // scrolls to beginning.
          const double newOffset = 0;

          expect(scrollController.offset, newOffset);
        },
        variant: TargetPlatformVariant.only(TargetPlatform.windows),
      );
    });
  }, skip: !kIsWeb); // [intended] specific tests target web.

  group(
    'Web does not accept',
    () {
      testWidgets('character modifier + arrowLeft in composing', (WidgetTester tester) async {
        const arrowLeft = SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, arrowLeft);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: arrowLeft.toString(),
        );
      });

      testWidgets('character modifier + arrowRight in composing', (WidgetTester tester) async {
        const arrowRight = SingleActivator(LogicalKeyboardKey.arrowLeft, shift: true);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, arrowRight);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: arrowRight.toString(),
        );
      });

      testWidgets('character modifier + arrowUp in composing', (WidgetTester tester) async {
        const arrowUp = SingleActivator(LogicalKeyboardKey.arrowUp, shift: true);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, arrowUp);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: arrowUp.toString(),
        );
      });

      testWidgets('character modifier + arrowDown in composing', (WidgetTester tester) async {
        const arrowDown = SingleActivator(LogicalKeyboardKey.arrowDown, shift: true);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, arrowDown);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: arrowDown.toString(),
        );
      });

      testWidgets('home in composing', (WidgetTester tester) async {
        const home = SingleActivator(LogicalKeyboardKey.home);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, home);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: home.toString(),
        );
      });

      testWidgets('end in composing', (WidgetTester tester) async {
        const end = SingleActivator(LogicalKeyboardKey.end);

        controller.value = const TextEditingValue(
          text: testText,
          selection: TextSelection(baseOffset: 0, extentOffset: 3),
          composing: TextRange(start: 0, end: 3),
        );

        await tester.pumpWidget(buildEditableText(style: const TextStyle(fontSize: 12)));
        await tester.pumpAndSettle();

        await sendKeyCombination(tester, end);
        await tester.pump();

        // selection should not change.
        expect(controller.text, testText);
        expect(
          controller.selection,
          const TextSelection(baseOffset: 0, extentOffset: 3),
          reason: end.toString(),
        );
      });
    },
    skip: !kIsWeb, // [intended] specific tests target web.
  );

  group('Nested EditableText in WidgetSpan', () {
    Widget buildNestedEditableTexts({
      required _WidgetSpanTextEditingController parentController,
      required FocusNode parentFocusNode,
      bool parentReadOnly = false,
      Map<Type, Action<Intent>>? ancestorActions,
    }) {
      Widget editor = Align(
        alignment: Alignment.topLeft,
        child: SizedBox(
          width: 300,
          height: 300,
          child: EditableText(
            controller: parentController,
            focusNode: parentFocusNode,
            readOnly: parentReadOnly,
            maxLines: null,
            style: const TextStyle(fontSize: 12),
            cursorColor: const Color(0xFF000000),
            backgroundCursorColor: const Color(0xFF999999),
          ),
        ),
      );
      if (ancestorActions != null) {
        editor = Actions(actions: ancestorActions, child: editor);
      }
      return TestWidgetsApp(home: editor);
    }

    Widget buildChildEditableText({
      required TextEditingController controller,
      required FocusNode focusNode,
      bool readOnly = false,
    }) {
      return SizedBox(
        width: 200,
        height: 40,
        child: EditableText(
          controller: controller,
          focusNode: focusNode,
          readOnly: readOnly,
          style: const TextStyle(fontSize: 12),
          cursorColor: const Color(0xFF000000),
          backgroundCursorColor: const Color(0xFF999999),
        ),
      );
    }

    testWidgets(
      'delete, backspace, and arrow keys operate on child without copying parent text',
      (WidgetTester tester) async {
        final childController = TextEditingController(text: 'child');
        addTearDown(childController.dispose);
        final childFocusNode = FocusNode();
        addTearDown(childFocusNode.dispose);

        final parentController = _WidgetSpanTextEditingController(
          text: 'Initial text in parent',
          child: buildChildEditableText(controller: childController, focusNode: childFocusNode),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
          ),
        );

        // Focus parent first so it has an explicit selection, then focus child.
        parentFocusNode.requestFocus();
        await tester.pump();
        parentController.selection = const TextSelection.collapsed(offset: 7);
        await tester.pump();

        childFocusNode.requestFocus();
        await tester.pump();
        childController.selection = const TextSelection.collapsed(offset: 5);
        await tester.pump();

        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(childController.text, 'chil');
        expect(childController.selection, const TextSelection.collapsed(offset: 4));
        expect(parentController.text, 'Initial text in parent');

        await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
        await tester.pump();
        expect(childController.text, 'chil');
        expect(childController.selection, const TextSelection.collapsed(offset: 3));

        await tester.sendKeyEvent(LogicalKeyboardKey.delete);
        await tester.pump();
        expect(childController.text, 'chi');
        expect(childController.selection, const TextSelection.collapsed(offset: 3));

        await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
        await tester.sendKeyEvent(LogicalKeyboardKey.arrowRight);
        await tester.pump();
        expect(childController.text, 'chi');
        expect(childController.selection, const TextSelection.collapsed(offset: 3));
        expect(parentController.text, 'Initial text in parent');
        expect(parentController.selection, const TextSelection.collapsed(offset: 7));
      },
      skip: kIsWeb, // [intended] browser handles editing shortcuts on web.
    );

    testWidgets(
      'direct focus on child handles arrow and editing actions without parent text',
      (WidgetTester tester) async {
        final childController = TextEditingController(text: 'child');
        addTearDown(childController.dispose);
        final childFocusNode = FocusNode();
        addTearDown(childFocusNode.dispose);

        final parentController = _WidgetSpanTextEditingController(
          text: 'Initial text in parent',
          child: buildChildEditableText(controller: childController, focusNode: childFocusNode),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
          ),
        );

        // Focus child directly without focusing parent first.
        childFocusNode.requestFocus();
        await tester.pump();
        childController.selection = const TextSelection.collapsed(offset: 5);
        await tester.pump();

        await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
        await tester.pump();
        expect(childController.text, 'child');
        expect(childController.selection, const TextSelection.collapsed(offset: 4));

        // Select all, copy, paste, and transpose all target the child.
        Actions.invoke(
          childFocusNode.context!,
          const SelectAllTextIntent(SelectionChangedCause.keyboard),
        );
        await tester.pump();
        expect(childController.text, 'child');
        expect(childController.selection, const TextSelection(baseOffset: 0, extentOffset: 5));

        Actions.invoke(childFocusNode.context!, CopySelectionTextIntent.copy);
        await tester.pump();
        expect((await Clipboard.getData(Clipboard.kTextPlain))?.text, 'child');

        await Clipboard.setData(const ClipboardData(text: 'xy'));
        Actions.invoke(
          childFocusNode.context!,
          const PasteTextIntent(SelectionChangedCause.keyboard),
        );
        await tester.pump();
        expect(childController.text, 'xy');
        expect(parentController.text, 'Initial text in parent');

        childController.selection = const TextSelection.collapsed(offset: 2);
        await tester.pump();
        expect(
          Actions.find<TransposeCharactersIntent>(childFocusNode.context!).isActionEnabled,
          isTrue,
        );
        expect(
          Actions.find<ScrollToDocumentBoundaryIntent>(childFocusNode.context!).isActionEnabled,
          isTrue,
        );
        Actions.invoke(childFocusNode.context!, const TransposeCharactersIntent());
        await tester.pump();
        expect(childController.text, 'yx');
        expect(parentController.text, 'Initial text in parent');
      },
      skip: kIsWeb, // [intended] browser handles editing shortcuts on web.
    );

    testWidgets(
      'readOnly state is checked against the focused child, not the parent',
      (WidgetTester tester) async {
        final childController = TextEditingController(text: 'child');
        addTearDown(childController.dispose);
        final childFocusNode = FocusNode();
        addTearDown(childFocusNode.dispose);

        final parentController = _WidgetSpanTextEditingController(
          text: 'parent',
          child: buildChildEditableText(controller: childController, focusNode: childFocusNode),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        // Parent is readOnly, child is editable.
        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
            parentReadOnly: true,
          ),
        );
        childFocusNode.requestFocus();
        await tester.pump();
        childController.selection = const TextSelection.collapsed(offset: 5);
        await tester.pump();

        const deleteBackward = DeleteCharacterIntent(forward: false);
        expect(
          Actions.find<DeleteCharacterIntent>(childFocusNode.context!).isActionEnabled,
          isTrue,
        );
        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(childController.text, 'chil');
        expect(parentController.text, 'parent');

        // Parent is editable, child is readOnly.
        final readOnlyChildController = TextEditingController(text: 'locked');
        addTearDown(readOnlyChildController.dispose);
        final readOnlyChildFocusNode = FocusNode();
        addTearDown(readOnlyChildFocusNode.dispose);
        final editableParentController = _WidgetSpanTextEditingController(
          text: 'parent',
          child: buildChildEditableText(
            controller: readOnlyChildController,
            focusNode: readOnlyChildFocusNode,
            readOnly: true,
          ),
        );
        addTearDown(editableParentController.dispose);
        final editableParentFocusNode = FocusNode();
        addTearDown(editableParentFocusNode.dispose);

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: editableParentController,
            parentFocusNode: editableParentFocusNode,
          ),
        );
        readOnlyChildFocusNode.requestFocus();
        await tester.pump();
        readOnlyChildController.selection = const TextSelection.collapsed(offset: 6);
        await tester.pump();

        final Action<DeleteCharacterIntent> readOnlyAction = Actions.find<DeleteCharacterIntent>(
          readOnlyChildFocusNode.context!,
        );
        expect(readOnlyAction.isActionEnabled, isFalse);
        expect(readOnlyAction.isEnabled(deleteBackward), isFalse);
        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(readOnlyChildController.text, 'locked');
        expect(editableParentController.text, 'parent');
      },
      skip: kIsWeb, // [intended] browser handles editing shortcuts on web.
    );

    testWidgets(
      'ancestor Actions override above parent still intercepts and delegates to child',
      (WidgetTester tester) async {
        final childController = TextEditingController(text: 'child');
        addTearDown(childController.dispose);
        final childFocusNode = FocusNode();
        addTearDown(childFocusNode.dispose);

        final parentController = _WidgetSpanTextEditingController(
          text: 'parent',
          child: buildChildEditableText(controller: childController, focusNode: childFocusNode),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        var overrideCalls = 0;
        var shouldForward = false;
        final overrideAction = _ForwardingDeleteAction(
          onInvokeCallback: (DeleteCharacterIntent intent) => overrideCalls += 1,
          shouldForward: () => shouldForward,
        );

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
            ancestorActions: <Type, Action<Intent>>{DeleteCharacterIntent: overrideAction},
          ),
        );
        childFocusNode.requestFocus();
        await tester.pump();
        childController.selection = const TextSelection.collapsed(offset: 5);
        await tester.pump();

        // Without forwarding, the ancestor override blocks default deletion.
        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(overrideCalls, 1);
        expect(childController.text, 'child');
        expect(parentController.text, 'parent');

        // With forwarding, callingAction invokes the child's deletion, not the parent's.
        shouldForward = true;
        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(overrideCalls, 2);
        expect(childController.text, 'chil');
        expect(parentController.text, 'parent');
      },
      skip: kIsWeb, // [intended] browser handles editing shortcuts on web.
    );

    testWidgets(
      'forwards context-aware isEnabled and consumesKey to descendant overridable action',
      (WidgetTester tester) async {
        late BuildContext leafContext;
        BuildContext? receivedIsEnabledContext;
        BuildContext? receivedInvokeContext;
        final descendantAction = _RecordingOverridableContextAction(
          enabled: true,
          consumes: false,
          onIsEnabled: (BuildContext? ctx) => receivedIsEnabledContext = ctx,
          onInvoke: (BuildContext? ctx) => receivedInvokeContext = ctx,
        );

        final parentController = _WidgetSpanTextEditingController(
          text: 'parent',
          child: Builder(
            builder: (BuildContext context) {
              return Actions(
                actions: <Type, Action<Intent>>{
                  DeleteCharacterIntent: Action<DeleteCharacterIntent>.overridable(
                    context: context,
                    defaultAction: descendantAction,
                  ),
                },
                child: Builder(
                  builder: (BuildContext context) {
                    leafContext = context;
                    return const SizedBox(width: 50, height: 20);
                  },
                ),
              );
            },
          ),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
            parentReadOnly: true,
          ),
        );

        const intent = DeleteCharacterIntent(forward: false);
        final Action<DeleteCharacterIntent> found = Actions.find<DeleteCharacterIntent>(
          leafContext,
        );
        expect(found.isActionEnabled, isTrue);
        expect(found.consumesKey(intent), isFalse);
        expect(
          (found as ContextAction<DeleteCharacterIntent>).isEnabled(intent, leafContext),
          isTrue,
        );
        expect(receivedIsEnabledContext, same(leafContext));

        Actions.invoke(leafContext, intent);
        expect(receivedInvokeContext, same(leafContext));
        expect(parentController.text, 'parent');
      },
    );

    testWidgets(
      'editing actions still target parent when parent itself is focused',
      (WidgetTester tester) async {
        final childController = TextEditingController(text: 'child');
        addTearDown(childController.dispose);
        final childFocusNode = FocusNode();
        addTearDown(childFocusNode.dispose);

        final parentController = _WidgetSpanTextEditingController(
          text: 'parent',
          child: buildChildEditableText(controller: childController, focusNode: childFocusNode),
        );
        addTearDown(parentController.dispose);
        final parentFocusNode = FocusNode();
        addTearDown(parentFocusNode.dispose);

        await tester.pumpWidget(
          buildNestedEditableTexts(
            parentController: parentController,
            parentFocusNode: parentFocusNode,
          ),
        );

        parentFocusNode.requestFocus();
        await tester.pump();
        parentController.selection = const TextSelection.collapsed(offset: 6);
        await tester.pump();

        await tester.sendKeyEvent(LogicalKeyboardKey.backspace);
        await tester.pump();
        expect(parentController.text, 'paren');
        expect(childController.text, 'child');

        await tester.sendKeyEvent(LogicalKeyboardKey.arrowLeft);
        await tester.pump();
        expect(parentController.selection, const TextSelection.collapsed(offset: 4));
        expect(childController.text, 'child');
      },
      skip: kIsWeb, // [intended] browser handles editing shortcuts on web.
    );
  });
}

class _WidgetSpanTextEditingController extends TextEditingController {
  _WidgetSpanTextEditingController({required super.text, required this.child});

  final Widget child;

  @override
  TextSpan buildTextSpan({
    required BuildContext context,
    TextStyle? style,
    required bool withComposing,
  }) {
    return TextSpan(
      style: style,
      children: <InlineSpan>[
        const TextSpan(text: 'before\n'),
        WidgetSpan(child: child),
        const TextSpan(text: '\nafter'),
      ],
    );
  }
}

class _ForwardingDeleteAction extends Action<DeleteCharacterIntent> {
  _ForwardingDeleteAction({required this.onInvokeCallback, required this.shouldForward});

  final void Function(DeleteCharacterIntent intent) onInvokeCallback;
  final bool Function() shouldForward;

  @override
  bool get isActionEnabled => callingAction?.isActionEnabled ?? false;

  @override
  Object? invoke(DeleteCharacterIntent intent) {
    onInvokeCallback(intent);
    if (shouldForward()) {
      return callingAction?.invoke(intent);
    }
    return null;
  }
}

class _RecordingOverridableContextAction extends ContextAction<DeleteCharacterIntent> {
  _RecordingOverridableContextAction({
    required this.enabled,
    required this.consumes,
    required this.onIsEnabled,
    required this.onInvoke,
  });

  final bool enabled;
  final bool consumes;
  final void Function(BuildContext? context) onIsEnabled;
  final void Function(BuildContext? context) onInvoke;

  @override
  bool get isActionEnabled => enabled;

  @override
  bool isEnabled(DeleteCharacterIntent intent, [BuildContext? context]) {
    onIsEnabled(context);
    return enabled;
  }

  @override
  bool consumesKey(DeleteCharacterIntent intent) => consumes;

  @override
  Object? invoke(DeleteCharacterIntent intent, [BuildContext? context]) {
    onInvoke(context);
    return null;
  }
}
