// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

/// @docImport 'package:flutter/material.dart';
library;

import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

import 'editable_text_tester.dart';
import 'two_dimensional_utils.dart';

Widget? _testChildBuilder(BuildContext context, ChildVicinity vicinity) {
  return SizedBox.square(
    dimension: 200.0,
    child: Center(child: Text('C${vicinity.xIndex}:R${vicinity.yIndex}')),
  );
}

void main() {
  group('TwoDimensionalScrollView', () {
    testWidgets('asserts the axis directions do not conflict with one another', (
      WidgetTester tester,
    ) async {
      final exceptions = <Object>[];
      final FlutterExceptionHandler? oldHandler = FlutterError.onError;
      FlutterError.onError = (FlutterErrorDetails details) {
        exceptions.add(details.exception);
      };
      // Horizontal wrong
      late final TwoDimensionalChildBuilderDelegate delegate1;
      addTearDown(() => delegate1.dispose());
      await tester.pumpWidget(
        TestWidgetsApp(
          home: SimpleBuilderTableView(
            delegate: delegate1 = TwoDimensionalChildBuilderDelegate(builder: (_, _) => null),
            horizontalDetails: const ScrollableDetails.vertical(),
            // Horizontal has default const ScrollableDetails.horizontal()
          ),
        ),
      );

      // Vertical wrong
      late final TwoDimensionalChildBuilderDelegate delegate2;
      addTearDown(() => delegate2.dispose());
      await tester.pumpWidget(
        TestWidgetsApp(
          home: SimpleBuilderTableView(
            delegate: delegate2 = TwoDimensionalChildBuilderDelegate(builder: (_, _) => null),
            verticalDetails: const ScrollableDetails.horizontal(),
            // Horizontal has default const ScrollableDetails.horizontal()
          ),
        ),
      );

      // Both wrong
      late final TwoDimensionalChildBuilderDelegate delegate3;
      addTearDown(() => delegate3.dispose());
      await tester.pumpWidget(
        TestWidgetsApp(
          home: SimpleBuilderTableView(
            delegate: delegate3 = TwoDimensionalChildBuilderDelegate(builder: (_, _) => null),
            verticalDetails: const ScrollableDetails.horizontal(),
            horizontalDetails: const ScrollableDetails.vertical(),
          ),
        ),
      );

      FlutterError.onError = oldHandler;
      expect(exceptions.length, 3);
      for (final exception in exceptions) {
        expect(exception, isAssertionError);
        expect((exception as AssertionError).message, contains('are not Axis'));
      }
    }, variant: TargetPlatformVariant.all());

    testWidgets(
      'ScrollableDetails.controller can set initial scroll positions, modify within bounds',
      (WidgetTester tester) async {
        final verticalController = ScrollController(initialScrollOffset: 100);
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController(initialScrollOffset: 50);
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          TestWidgetsApp(
            home: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                builder: _testChildBuilder,
                maxXIndex: 99,
                maxYIndex: 99,
              ),
            ),
          ),
        );
        await tester.pumpAndSettle();

        expect(verticalController.position.pixels, 100);
        expect(verticalController.position.maxScrollExtent, 19400);
        expect(horizontalController.position.pixels, 50);
        expect(horizontalController.position.maxScrollExtent, 19200);

        verticalController.jumpTo(verticalController.position.maxScrollExtent);
        horizontalController.jumpTo(horizontalController.position.maxScrollExtent);
        await tester.pump();

        expect(verticalController.position.pixels, 19400);
        expect(horizontalController.position.pixels, 19200);

        // Out of bounds
        verticalController.jumpTo(verticalController.position.maxScrollExtent + 100);
        horizontalController.jumpTo(horizontalController.position.maxScrollExtent + 100);
        // Account for varying scroll physics for different platforms (overscroll)
        await tester.pumpAndSettle();

        expect(verticalController.position.pixels, 19400);
        expect(horizontalController.position.pixels, 19200);
      },
      variant: TargetPlatformVariant.all(),
    );

    testWidgets(
      'Properly assigns the PrimaryScrollController to the main axis on the correct platform',
      (WidgetTester tester) async {
        late ScrollController controller;
        Widget buildForPrimaryScrollController({
          bool? explicitPrimary,
          Axis mainAxis = Axis.vertical,
          bool addControllerConflict = false,
        }) {
          final verticalController = ScrollController();
          addTearDown(verticalController.dispose);
          final horizontalController = ScrollController();
          addTearDown(horizontalController.dispose);
          late final TwoDimensionalChildBuilderDelegate delegate;
          addTearDown(() => delegate.dispose());

          return TestWidgetsApp(
            home: PrimaryScrollController(
              controller: controller,
              child: SimpleBuilderTableView(
                mainAxis: mainAxis,
                primary: explicitPrimary,
                verticalDetails: ScrollableDetails.vertical(
                  controller: addControllerConflict && mainAxis == Axis.vertical
                      ? verticalController
                      : null,
                ),
                horizontalDetails: ScrollableDetails.horizontal(
                  controller: addControllerConflict && mainAxis == Axis.horizontal
                      ? horizontalController
                      : null,
                ),
                delegate: delegate = TwoDimensionalChildBuilderDelegate(
                  builder: _testChildBuilder,
                  maxXIndex: 99,
                  maxYIndex: 99,
                ),
              ),
            ),
          );
        }

        // Horizontal default - horizontal never automatically adopts PSC
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(buildForPrimaryScrollController(mainAxis: Axis.horizontal));
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isFalse);
        }

        // Horizontal explicitly true
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(
          buildForPrimaryScrollController(mainAxis: Axis.horizontal, explicitPrimary: true),
        );
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          // Primary explicitly true is always adopted.
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isTrue);
            expect(controller.position.axis, Axis.horizontal);
        }

        // Horizontal explicitly false
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(
          buildForPrimaryScrollController(mainAxis: Axis.horizontal, explicitPrimary: false),
        );
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          // Primary explicitly false is never adopted.
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isFalse);
        }

        // Vertical default
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(buildForPrimaryScrollController());
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          // Mobile platforms inherit the PSC without explicitly setting
          // primary
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
            expect(controller.hasClients, isTrue);
            expect(controller.position.axis, Axis.vertical);
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isFalse);
        }

        // Vertical explicitly true
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(buildForPrimaryScrollController(explicitPrimary: true));
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          // Primary explicitly true is always adopted.
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isTrue);
            expect(controller.position.axis, Axis.vertical);
        }

        // Vertical explicitly false
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(buildForPrimaryScrollController(explicitPrimary: false));
        await tester.pumpAndSettle();

        switch (defaultTargetPlatform) {
          // Primary explicitly false is never adopted.
          case TargetPlatform.android:
          case TargetPlatform.fuchsia:
          case TargetPlatform.iOS:
          case TargetPlatform.linux:
          case TargetPlatform.macOS:
          case TargetPlatform.windows:
            expect(controller.hasClients, isFalse);
        }

        // Assertions
        final exceptions = <Object>[];
        final FlutterExceptionHandler? oldHandler = FlutterError.onError;
        FlutterError.onError = (FlutterErrorDetails details) {
          exceptions.add(details.exception);
        };
        // Vertical asserts ScrollableDetails.controller has not been provided if
        // primary is explicitly set
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(
          buildForPrimaryScrollController(explicitPrimary: true, addControllerConflict: true),
        );
        expect(exceptions.length, 1);
        expect(exceptions[0], isAssertionError);
        expect(
          (exceptions[0] as AssertionError).message,
          contains('TwoDimensionalScrollView.primary was explicitly set to true'),
        );
        exceptions.clear();

        // Horizontal asserts ScrollableDetails.controller has not been provided
        // if primary is explicitly set true
        controller = ScrollController();
        addTearDown(controller.dispose);
        await tester.pumpWidget(
          buildForPrimaryScrollController(
            mainAxis: Axis.horizontal,
            explicitPrimary: true,
            addControllerConflict: true,
          ),
        );
        expect(exceptions.length, 1);
        expect(exceptions[0], isAssertionError);
        expect(
          (exceptions[0] as AssertionError).message,
          contains('TwoDimensionalScrollView.primary was explicitly set to true'),
        );
        FlutterError.onError = oldHandler;
      },
      variant: TargetPlatformVariant.all(),
    );

    testWidgets(
      'TwoDimensionalScrollable receives the correct details from TwoDimensionalScrollView',
      (WidgetTester tester) async {
        late BuildContext capturedContext;
        // Default
        late final TwoDimensionalChildBuilderDelegate delegate1;
        addTearDown(() => delegate1.dispose());
        await tester.pumpWidget(
          TestWidgetsApp(
            home: SimpleBuilderTableView(
              delegate: delegate1 = TwoDimensionalChildBuilderDelegate(
                builder: (BuildContext context, ChildVicinity vicinity) {
                  capturedContext = context;
                  return Text(vicinity.toString());
                },
              ),
            ),
          ),
        );
        await tester.pumpAndSettle();
        TwoDimensionalScrollableState scrollable = TwoDimensionalScrollable.of(capturedContext);
        expect(scrollable.widget.verticalDetails.direction, AxisDirection.down);
        expect(scrollable.widget.horizontalDetails.direction, AxisDirection.right);
        expect(scrollable.widget.diagonalDragBehavior, DiagonalDragBehavior.none);
        expect(scrollable.widget.dragStartBehavior, DragStartBehavior.start);

        // Customized
        late final TwoDimensionalChildBuilderDelegate delegate2;
        addTearDown(() => delegate2.dispose());
        await tester.pumpWidget(
          TestWidgetsApp(
            home: SimpleBuilderTableView(
              verticalDetails: const ScrollableDetails.vertical(reverse: true),
              horizontalDetails: const ScrollableDetails.horizontal(reverse: true),
              diagonalDragBehavior: DiagonalDragBehavior.weightedContinuous,
              dragStartBehavior: DragStartBehavior.down,
              delegate: delegate2 = TwoDimensionalChildBuilderDelegate(builder: _testChildBuilder),
            ),
          ),
        );
        await tester.pumpAndSettle();
        scrollable = TwoDimensionalScrollable.of(capturedContext);
        expect(scrollable.widget.verticalDetails.direction, AxisDirection.up);
        expect(scrollable.widget.horizontalDetails.direction, AxisDirection.left);
        expect(scrollable.widget.diagonalDragBehavior, DiagonalDragBehavior.weightedContinuous);
        expect(scrollable.widget.dragStartBehavior, DragStartBehavior.down);
      },
      variant: TargetPlatformVariant.all(),
    );

    testWidgets(
      'TwoDimensionalScrollable with hitTestBehavior.translucent lets widgets underneath catch the hit',
      (WidgetTester tester) async {
        var tapped = false;
        final Key key = UniqueKey();
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());
        await tester.pumpWidget(
          TestWidgetsApp(
            home: Stack(
              children: <Widget>[
                Positioned.fill(
                  child: GestureDetector(
                    behavior: HitTestBehavior.opaque,
                    onTap: () => tapped = true,
                    child: SizedBox(key: key, height: 300),
                  ),
                ),
                SimpleBuilderTableView(
                  hitTestBehavior: HitTestBehavior.translucent,
                  delegate: delegate = TwoDimensionalChildBuilderDelegate(
                    builder: (BuildContext context, ChildVicinity vicinity) {
                      return const SizedBox(width: 50, height: 50);
                    },
                  ),
                ),
              ],
            ),
          ),
        );
        await tester.pumpAndSettle();
        await tester.tapAt(tester.getCenter(find.byKey(key)));
        expect(tapped, isTrue);
      },
      variant: TargetPlatformVariant.all(),
    );

    testWidgets('Interrupt fling with tap stops scrolling', (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/133529
      final log = <String>[];
      final verticalController = ScrollController();
      addTearDown(verticalController.dispose);
      final horizontalController = ScrollController();
      addTearDown(horizontalController.dispose);
      late final TwoDimensionalChildBuilderDelegate delegate;
      addTearDown(() => delegate.dispose());

      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: SimpleBuilderTableView(
            verticalDetails: ScrollableDetails.vertical(controller: verticalController),
            horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
            diagonalDragBehavior: DiagonalDragBehavior.free,
            delegate: delegate = TwoDimensionalChildBuilderDelegate(
              maxXIndex: 100,
              maxYIndex: 100,
              builder: (BuildContext context, ChildVicinity vicinity) {
                return GestureDetector(
                  onTapUp: (TapUpDetails details) {
                    log.add('Tapped: $vicinity');
                  },
                  child: Text('$vicinity'),
                );
              },
            ),
          ),
        ),
      );

      await tester.pumpAndSettle();
      expect(log, equals(<String>[]));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Tap once
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Fling the scrollview to get it scrolling, verify that no tap occurs.
      await tester.fling(find.byType(TwoDimensionalScrollable), const Offset(0.0, -200.0), 2000.0);
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, greaterThan(170.0));
      double unchangedOffset = verticalController.position.pixels;
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity!.isScrolling, isTrue);
      expect(horizontalController.position.activity!.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, greaterThan(1500));
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Tap to stop the scroll movement, this should stop the fling but not tap anything
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, unchangedOffset);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Another tap.
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, <String>['Tapped: (xIndex: 0, yIndex: 0)', 'Tapped: (xIndex: 0, yIndex: 0)']);
      expect(verticalController.position.pixels, unchangedOffset);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      log.clear();
      verticalController.jumpTo(0.0);
      await tester.pump();
      // Fling off in the other direction now ----------------------------------
      expect(log, equals(<String>[]));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Tap once
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Fling the scrollview to get it scrolling, verify that no tap occurs.
      await tester.fling(find.byType(TwoDimensionalScrollable), const Offset(-200.0, 0.0), 2000.0);
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(horizontalController.position.pixels, greaterThan(170.0));
      unchangedOffset = horizontalController.position.pixels;
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.activity!.isScrolling, isTrue);
      expect(verticalController.position.activity!.isScrolling, isFalse);
      expect(horizontalController.position.activity!.velocity, greaterThan(1500));
      expect(verticalController.position.activity!.velocity, 0.0);

      // Tap to stop the scroll movement, this should stop the fling but not tap anything
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(horizontalController.position.pixels, unchangedOffset);
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity!.velocity, 0.0);
      expect(verticalController.position.activity!.velocity, 0.0);

      // Another tap.
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, <String>['Tapped: (xIndex: 0, yIndex: 0)', 'Tapped: (xIndex: 0, yIndex: 0)']);
      expect(horizontalController.position.pixels, unchangedOffset);
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity!.velocity, 0.0);
      expect(verticalController.position.activity!.velocity, 0.0);
    }, variant: TargetPlatformVariant.all());

    testWidgets('Fling, wait to stop and tap', (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/133529
      final log = <String>[];
      final verticalController = ScrollController();
      addTearDown(verticalController.dispose);
      final horizontalController = ScrollController();
      addTearDown(horizontalController.dispose);
      late final TwoDimensionalChildBuilderDelegate delegate;
      addTearDown(() => delegate.dispose());

      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: SimpleBuilderTableView(
            verticalDetails: ScrollableDetails.vertical(controller: verticalController),
            horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
            diagonalDragBehavior: DiagonalDragBehavior.free,
            delegate: delegate = TwoDimensionalChildBuilderDelegate(
              maxXIndex: 100,
              maxYIndex: 100,
              builder: (BuildContext context, ChildVicinity vicinity) {
                return GestureDetector(
                  onTapUp: (TapUpDetails details) {
                    log.add('Tapped: $vicinity');
                  },
                  child: Text('$vicinity'),
                );
              },
            ),
          ),
        ),
      );

      await tester.pumpAndSettle();
      expect(log, equals(<String>[]));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Tap once
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, 0.0);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Fling the scrollview to get it scrolling, verify that no tap occurs.
      await tester.fling(find.byType(TwoDimensionalScrollable), const Offset(0.0, -200.0), 2000.0);
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, greaterThan(170.0));
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity!.isScrolling, isTrue);
      expect(horizontalController.position.activity!.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, greaterThan(1500));
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Wait for the fling to finish.
      await tester.pumpAndSettle();
      expect(log, equals(<String>['Tapped: (xIndex: 0, yIndex: 0)']));
      expect(verticalController.position.pixels, greaterThan(800.0));
      final double unchangedOffset = verticalController.position.pixels;
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity!.velocity, 0.0);
      expect(horizontalController.position.activity!.velocity, 0.0);

      // Another tap.
      await tester.tap(find.byType(TwoDimensionalScrollable));
      await tester.pump(const Duration(milliseconds: 50));
      expect(log, <String>['Tapped: (xIndex: 0, yIndex: 0)', 'Tapped: (xIndex: 0, yIndex: 4)']);
      expect(horizontalController.position.pixels, 0.0);
      expect(verticalController.position.pixels, unchangedOffset);
      expect(horizontalController.position.activity?.isScrolling, isFalse);
      expect(verticalController.position.activity?.isScrolling, isFalse);
      expect(horizontalController.position.activity!.velocity, 0.0);
      expect(verticalController.position.activity!.velocity, 0.0);
    });

    group('Can drag horizontally when there is not enough vertical content', () {
      testWidgets('DiagonalDragBehavior.free', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.free,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 20,
                maxYIndex: 1,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 0.0);
        expect(horizontalController.position.maxScrollExtent, 3400.0);
        // Fling vertically, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling horizontally, the horizontal position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, greaterThan(840.0));
      });

      testWidgets('DiagonalDragBehavior.weightedEvent', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.weightedEvent,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 20,
                maxYIndex: 1,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 0.0);
        expect(horizontalController.position.maxScrollExtent, 3400.0);
        // Fling vertically, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling horizontally, the horizontal position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, greaterThan(840.0));
      });

      testWidgets('DiagonalDragBehavior.weightedContinuous', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.weightedContinuous,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 20,
                maxYIndex: 1,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 0.0);
        expect(horizontalController.position.maxScrollExtent, 3400.0);
        // Fling vertically, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling horizontally, the horizontal position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, greaterThan(840.0));
      });
    });

    group('Can drag vertically when there is not enough horizontal content', () {
      testWidgets('DiagonalDragBehavior.free', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.free,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 1,
                maxYIndex: 20,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 3600.0);
        expect(horizontalController.position.maxScrollExtent, 0.0);
        // Fling horizontally, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling vertically, the vertical position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, greaterThan(840.0));
        expect(horizontalController.position.pixels, 0.0);
      });

      testWidgets('DiagonalDragBehavior.weightedEvent', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.weightedEvent,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 1,
                maxYIndex: 20,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 3600.0);
        expect(horizontalController.position.maxScrollExtent, 0.0);
        // Fling horizontally, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling vertically, the vertical position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, greaterThan(840.0));
        expect(horizontalController.position.pixels, 0.0);
      });

      testWidgets('DiagonalDragBehavior.weightedContinuous', (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/144982
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        late final TwoDimensionalChildBuilderDelegate delegate;
        addTearDown(() => delegate.dispose());

        await tester.pumpWidget(
          Directionality(
            textDirection: TextDirection.ltr,
            child: SimpleBuilderTableView(
              verticalDetails: ScrollableDetails.vertical(controller: verticalController),
              horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
              diagonalDragBehavior: DiagonalDragBehavior.weightedContinuous,
              delegate: delegate = TwoDimensionalChildBuilderDelegate(
                maxXIndex: 1,
                maxYIndex: 20,
                builder: _testChildBuilder,
              ),
            ),
          ),
        );

        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        expect(verticalController.position.maxScrollExtent, 3600.0);
        expect(horizontalController.position.maxScrollExtent, 0.0);
        // Fling horizontally, nothing should happen.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(-200.0, 0.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, 0.0);
        expect(horizontalController.position.pixels, 0.0);
        // Fling vertically, the vertical position should change.
        await tester.fling(
          find.byType(TwoDimensionalScrollable),
          const Offset(0.0, -200.0),
          2000.0,
        );
        await tester.pumpAndSettle();
        expect(verticalController.position.pixels, greaterThan(840.0));
        expect(horizontalController.position.pixels, 0.0);
      });
    });

    testWidgets('Dismiss keyboard onDrag and keep dismissed on drawer opened', (
      WidgetTester tester,
    ) async {
      late final TwoDimensionalChildBuilderDelegate delegate;
      final overlayKey = GlobalKey<_DrawerLikeContainerState>();
      addTearDown(() => delegate.dispose());

      await tester.pumpWidget(
        TestWidgetsApp(
          home: _DrawerLikeContainer(
            key: overlayKey,
            child: Column(
              children: <Widget>[
                const TestTextField(),
                Expanded(
                  child: SimpleBuilderTableView(
                    keyboardDismissBehavior: ScrollViewKeyboardDismissBehavior.onDrag,
                    delegate: delegate = TwoDimensionalChildBuilderDelegate(
                      builder: _testChildBuilder,
                      maxXIndex: 99,
                      maxYIndex: 99,
                    ),
                  ),
                ),
              ],
            ),
          ),
        ),
      );

      await tester.pumpAndSettle();

      expect(tester.testTextInput.isVisible, isFalse);
      final Finder finder = find.byType(TestTextField).first;
      await tester.tap(finder);
      expect(tester.testTextInput.isVisible, isTrue);

      await tester.drag(find.byType(SimpleBuilderTableView).first, const Offset(-40.0, -40.0));
      await tester.pumpAndSettle();

      expect(tester.testTextInput.isVisible, isFalse);
      overlayKey.currentState!.showOverlay();
      await tester.pumpAndSettle();

      expect(tester.testTextInput.isVisible, isFalse);
    });

    testWidgets('cacheExtentStyle is passed to viewport', (WidgetTester tester) async {
      late final TwoDimensionalChildBuilderDelegate delegate;
      addTearDown(() => delegate.dispose());
      await tester.pumpWidget(
        TestWidgetsApp(
          home: SimpleBuilderTableView(
            cacheExtent: 1.0,
            cacheExtentStyle: CacheExtentStyle.viewport,
            delegate: delegate = TwoDimensionalChildBuilderDelegate(
              builder: _testChildBuilder,
              maxXIndex: 5,
              maxYIndex: 5,
            ),
          ),
        ),
      );
      await tester.pumpAndSettle();

      final SimpleBuilderTableViewport viewport = tester.widget(
        find.byType(SimpleBuilderTableViewport),
      );
      expect(viewport.cacheExtent, 1.0);
      expect(viewport.cacheExtentStyle, CacheExtentStyle.viewport);
    });

    testWidgets(
      'Locking ScrollBehavior.dragDevices and diagonalDragBehavior disables dragging on both axes',
      (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/152308
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        final delegate = TwoDimensionalChildBuilderDelegate(
          maxXIndex: 9,
          maxYIndex: 9,
          builder: _testChildBuilder,
        );
        addTearDown(delegate.dispose);

        Widget buildFrame({
          required Set<PointerDeviceKind> dragDevices,
          required DiagonalDragBehavior diagonalDragBehavior,
        }) {
          return Directionality(
            textDirection: TextDirection.ltr,
            child: ScrollConfiguration(
              behavior: const ScrollBehavior().copyWith(
                scrollbars: false,
                dragDevices: dragDevices,
              ),
              child: SimpleBuilderTableView(
                verticalDetails: ScrollableDetails.vertical(controller: verticalController),
                horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
                diagonalDragBehavior: diagonalDragBehavior,
                delegate: delegate,
              ),
            ),
          );
        }

        final Finder scrollableFinder = find.byType(TwoDimensionalScrollable);

        await tester.pumpWidget(
          buildFrame(
            dragDevices: PointerDeviceKind.values.toSet(),
            diagonalDragBehavior: DiagonalDragBehavior.free,
          ),
        );
        await tester.pumpAndSettle();

        // Diagonal mouse drag works initially on both axes.
        await tester.drag(
          scrollableFinder,
          const Offset(-100.0, -100.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 100.0);
        expect(horizontalController.offset, 100.0);

        // Lock dragging: empty dragDevices and DiagonalDragBehavior.none.
        await tester.pumpWidget(
          buildFrame(
            dragDevices: const <PointerDeviceKind>{},
            diagonalDragBehavior: DiagonalDragBehavior.none,
          ),
        );
        await tester.pump();

        // Scroll offsets are preserved and recognizers switch to axis-locked ones.
        expect(verticalController.offset, 100.0);
        expect(horizontalController.offset, 100.0);
        expect(
          _activeGestures(tester, find.byType(RawGestureDetector).first),
          equals(<String>['vertical drag']),
        );
        expect(
          _activeGestures(tester, find.byType(RawGestureDetector).last),
          equals(<String>['horizontal drag']),
        );

        // Neither mouse nor touch drags scroll vertically, horizontally, or diagonally.
        for (final kind in const <PointerDeviceKind>[
          PointerDeviceKind.mouse,
          PointerDeviceKind.touch,
        ]) {
          await tester.drag(scrollableFinder, const Offset(0.0, -100.0), kind: kind);
          await tester.drag(scrollableFinder, const Offset(-100.0, 0.0), kind: kind);
          await tester.drag(scrollableFinder, const Offset(-100.0, -100.0), kind: kind);
          await tester.pumpAndSettle();
          expect(verticalController.offset, 100.0);
          expect(horizontalController.offset, 100.0);
        }

        // Pointer scroll events (mouse wheel) still scroll while dragDevices is empty.
        final Offset center = tester.getCenter(scrollableFinder);
        final pointer = TestPointer(1, PointerDeviceKind.mouse);
        pointer.hover(center);
        await tester.sendEventToBinding(pointer.scroll(const Offset(0.0, 60.0)));
        await tester.sendEventToBinding(pointer.scroll(const Offset(40.0, 0.0)));
        await tester.pumpAndSettle();
        expect(verticalController.offset, 160.0);
        expect(horizontalController.offset, 140.0);

        // Unlocking restores diagonal dragging on both axes.
        await tester.pumpWidget(
          buildFrame(
            dragDevices: PointerDeviceKind.values.toSet(),
            diagonalDragBehavior: DiagonalDragBehavior.free,
          ),
        );
        await tester.pump();
        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, -50.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 210.0);
        expect(horizontalController.offset, 190.0);
      },
    );

    testWidgets(
      'Updating ScrollBehavior.dragDevices at runtime applies to diagonal drag behaviors',
      (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/152308
        for (final behavior in const <DiagonalDragBehavior>[
          DiagonalDragBehavior.free,
          DiagonalDragBehavior.weightedEvent,
          DiagonalDragBehavior.weightedContinuous,
        ]) {
          final verticalController = ScrollController();
          addTearDown(verticalController.dispose);
          final horizontalController = ScrollController();
          addTearDown(horizontalController.dispose);
          final delegate = TwoDimensionalChildBuilderDelegate(
            maxXIndex: 9,
            maxYIndex: 9,
            builder: _testChildBuilder,
          );
          addTearDown(delegate.dispose);

          Widget buildFrame(Set<PointerDeviceKind> dragDevices) {
            return Directionality(
              key: ValueKey<DiagonalDragBehavior>(behavior),
              textDirection: TextDirection.ltr,
              child: ScrollConfiguration(
                behavior: const ScrollBehavior().copyWith(
                  scrollbars: false,
                  dragDevices: dragDevices,
                ),
                child: SimpleBuilderTableView(
                  verticalDetails: ScrollableDetails.vertical(controller: verticalController),
                  horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
                  diagonalDragBehavior: behavior,
                  delegate: delegate,
                ),
              ),
            );
          }

          final Finder scrollableFinder = find.byType(TwoDimensionalScrollable);

          await tester.pumpWidget(buildFrame(const <PointerDeviceKind>{PointerDeviceKind.mouse}));
          await tester.pumpAndSettle();

          await tester.drag(
            scrollableFinder,
            const Offset(-100.0, -100.0),
            kind: PointerDeviceKind.mouse,
          );
          await tester.pumpAndSettle();
          expect(verticalController.offset, 100.0, reason: '$behavior initial mouse vertical');
          expect(horizontalController.offset, 100.0, reason: '$behavior initial mouse horizontal');

          // Disable all drag devices without changing diagonalDragBehavior.
          await tester.pumpWidget(buildFrame(const <PointerDeviceKind>{}));
          await tester.pump();
          await tester.drag(
            scrollableFinder,
            const Offset(-100.0, -100.0),
            kind: PointerDeviceKind.mouse,
          );
          await tester.pumpAndSettle();
          expect(verticalController.offset, 100.0, reason: '$behavior locked vertical');
          expect(horizontalController.offset, 100.0, reason: '$behavior locked horizontal');

          // Switch to stylus only.
          await tester.pumpWidget(buildFrame(const <PointerDeviceKind>{PointerDeviceKind.stylus}));
          await tester.pump();
          await tester.drag(
            scrollableFinder,
            const Offset(-100.0, -100.0),
            kind: PointerDeviceKind.mouse,
          );
          await tester.pumpAndSettle();
          expect(verticalController.offset, 100.0, reason: '$behavior stylus-only blocks mouse y');
          expect(
            horizontalController.offset,
            100.0,
            reason: '$behavior stylus-only blocks mouse x',
          );

          await tester.drag(
            scrollableFinder,
            const Offset(-100.0, -100.0),
            kind: PointerDeviceKind.stylus,
          );
          await tester.pumpAndSettle();
          expect(verticalController.offset, greaterThan(100.0), reason: '$behavior stylus y');
          expect(horizontalController.offset, greaterThan(100.0), reason: '$behavior stylus x');
        }
      },
    );

    testWidgets(
      'Switching diagonalDragBehavior between free and none updates recognizers at runtime',
      (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/152308
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        final delegate = TwoDimensionalChildBuilderDelegate(
          maxXIndex: 9,
          maxYIndex: 9,
          builder: _testChildBuilder,
        );
        addTearDown(delegate.dispose);

        Widget buildFrame({
          required DiagonalDragBehavior diagonalDragBehavior,
          Set<PointerDeviceKind>? dragDevices,
        }) {
          return Directionality(
            textDirection: TextDirection.ltr,
            child: ScrollConfiguration(
              behavior: const ScrollBehavior().copyWith(
                scrollbars: false,
                dragDevices: dragDevices ?? PointerDeviceKind.values.toSet(),
              ),
              child: SimpleBuilderTableView(
                verticalDetails: ScrollableDetails.vertical(controller: verticalController),
                horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
                diagonalDragBehavior: diagonalDragBehavior,
                delegate: delegate,
              ),
            ),
          );
        }

        final Finder scrollableFinder = find.byType(TwoDimensionalScrollable);

        await tester.pumpWidget(buildFrame(diagonalDragBehavior: DiagonalDragBehavior.free));
        await tester.pumpAndSettle();

        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, -50.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 50.0);
        expect(horizontalController.offset, 50.0);

        // Switch from free to none without changing dragDevices.
        await tester.pumpWidget(buildFrame(diagonalDragBehavior: DiagonalDragBehavior.none));
        await tester.pump();

        // Both axes remain independently draggable, and diagonal drags lock to the dominant axis.
        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, 0.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 50.0);
        expect(horizontalController.offset, 80.0);

        await tester.drag(scrollableFinder, const Offset(-20.0, -50.0));
        await tester.pumpAndSettle();
        expect(verticalController.offset, 80.0);
        expect(horizontalController.offset, 80.0);

        // Switch back from none to free without changing dragDevices.
        await tester.pumpWidget(buildFrame(diagonalDragBehavior: DiagonalDragBehavior.free));
        await tester.pump();
        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, -50.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 130.0);
        expect(horizontalController.offset, 130.0);

        // Switch from free to none while narrowing dragDevices to touch only.
        await tester.pumpWidget(
          buildFrame(
            diagonalDragBehavior: DiagonalDragBehavior.none,
            dragDevices: const <PointerDeviceKind>{PointerDeviceKind.touch},
          ),
        );
        await tester.pump();
        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, -50.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(verticalController.offset, 130.0);
        expect(horizontalController.offset, 130.0);

        await tester.drag(scrollableFinder, const Offset(-100.0, 0.0));
        await tester.pumpAndSettle();
        expect(horizontalController.offset, greaterThan(130.0));
        expect(verticalController.offset, 130.0);

        final double horizontalAfterTouch = horizontalController.offset;
        await tester.drag(scrollableFinder, const Offset(0.0, -100.0));
        await tester.pumpAndSettle();
        expect(verticalController.offset, greaterThan(130.0));
        expect(horizontalController.offset, horizontalAfterTouch);
      },
    );

    testWidgets(
      'Switching diagonalDragBehavior during an active drag or with single-axis content',
      (WidgetTester tester) async {
        // Regression test for https://github.com/flutter/flutter/issues/152308
        final verticalController = ScrollController();
        addTearDown(verticalController.dispose);
        final horizontalController = ScrollController();
        addTearDown(horizontalController.dispose);
        final bothAxesDelegate = TwoDimensionalChildBuilderDelegate(
          maxXIndex: 9,
          maxYIndex: 9,
          builder: _testChildBuilder,
        );
        addTearDown(bothAxesDelegate.dispose);
        final horizontalOnlyDelegate = TwoDimensionalChildBuilderDelegate(
          maxXIndex: 20,
          maxYIndex: 1,
          builder: _testChildBuilder,
        );
        addTearDown(horizontalOnlyDelegate.dispose);
        final nonScrollableDelegate = TwoDimensionalChildBuilderDelegate(
          maxXIndex: 0,
          maxYIndex: 0,
          builder: _testChildBuilder,
        );
        addTearDown(nonScrollableDelegate.dispose);

        Widget buildFrame({
          required DiagonalDragBehavior diagonalDragBehavior,
          required TwoDimensionalChildBuilderDelegate delegate,
        }) {
          return Directionality(
            textDirection: TextDirection.ltr,
            child: ScrollConfiguration(
              behavior: const ScrollBehavior().copyWith(
                scrollbars: false,
                dragDevices: PointerDeviceKind.values.toSet(),
              ),
              child: SimpleBuilderTableView(
                verticalDetails: ScrollableDetails.vertical(controller: verticalController),
                horizontalDetails: ScrollableDetails.horizontal(controller: horizontalController),
                diagonalDragBehavior: diagonalDragBehavior,
                delegate: delegate,
              ),
            ),
          );
        }

        final Finder scrollableFinder = find.byType(TwoDimensionalScrollable);

        // Active drag during free -> none cancels cleanly on both axes.
        await tester.pumpWidget(
          buildFrame(diagonalDragBehavior: DiagonalDragBehavior.free, delegate: bothAxesDelegate),
        );
        await tester.pumpAndSettle();

        final TestGesture gesture = await tester.startGesture(
          tester.getCenter(scrollableFinder),
          kind: PointerDeviceKind.mouse,
        );
        await gesture.moveBy(const Offset(-50.0, -50.0));
        await tester.pump();
        expect(verticalController.offset, greaterThan(0.0));
        expect(horizontalController.offset, greaterThan(0.0));
        final double verticalBeforeSwitch = verticalController.offset;
        final double horizontalBeforeSwitch = horizontalController.offset;

        await tester.pumpWidget(
          buildFrame(diagonalDragBehavior: DiagonalDragBehavior.none, delegate: bothAxesDelegate),
        );
        await tester.pump();
        await gesture.moveBy(const Offset(-50.0, -50.0));
        await gesture.up();
        await tester.pumpAndSettle();
        expect(verticalController.offset, verticalBeforeSwitch);
        expect(horizontalController.offset, horizontalBeforeSwitch);
        expect(verticalController.position.activity?.isScrolling, isFalse);
        expect(horizontalController.position.activity?.isScrolling, isFalse);

        // Single-axis (horizontal only) content: free -> none removes outer PanGestureRecognizer
        // and installs inner HorizontalDragGestureRecognizer.
        await tester.pumpWidget(
          buildFrame(
            diagonalDragBehavior: DiagonalDragBehavior.free,
            delegate: horizontalOnlyDelegate,
          ),
        );
        await tester.pumpAndSettle();
        await tester.pumpWidget(
          buildFrame(
            diagonalDragBehavior: DiagonalDragBehavior.none,
            delegate: horizontalOnlyDelegate,
          ),
        );
        await tester.pump();
        expect(_activeGestures(tester, find.byType(RawGestureDetector).first), isEmpty);
        expect(
          _activeGestures(tester, find.byType(RawGestureDetector).last),
          equals(<String>['horizontal drag']),
        );

        // Horizontal dragging still works after switching from free to none on horizontal-only content.
        final double horizontalStart = horizontalController.offset;
        await tester.drag(
          scrollableFinder,
          const Offset(-50.0, 0.0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pumpAndSettle();
        expect(horizontalController.offset, greaterThan(horizontalStart));
        expect(verticalController.offset, 0.0);

        // Switching none -> free while shrinking content to be non-scrollable leaves no stale
        // single-axis recognizers behind.
        await tester.pumpWidget(
          buildFrame(diagonalDragBehavior: DiagonalDragBehavior.none, delegate: bothAxesDelegate),
        );
        await tester.pumpAndSettle();
        verticalController.jumpTo(0.0);
        horizontalController.jumpTo(0.0);
        await tester.pump();
        await tester.pumpWidget(
          buildFrame(
            diagonalDragBehavior: DiagonalDragBehavior.free,
            delegate: nonScrollableDelegate,
          ),
        );
        await tester.pump();
        expect(_activeGestures(tester, find.byType(RawGestureDetector).first), isEmpty);
        expect(_activeGestures(tester, find.byType(RawGestureDetector).last), isEmpty);
      },
    );
  });
}

List<String> _activeGestures(WidgetTester tester, Finder finder) {
  final RawGestureDetectorState state = tester.state<RawGestureDetectorState>(finder);
  final IterableProperty<String> property = state
      .toDiagnosticsNode()
      .getProperties()
      .whereType<IterableProperty<String>>()
      .firstWhere((IterableProperty<String> p) => p.name == 'gestures');
  return property.value!.toList();
}

/// A simple container that can show an overlay on top of its child,
/// used to simulate the effect of opening a drawer without depending
/// on [Scaffold] from the Material library.
class _DrawerLikeContainer extends StatefulWidget {
  const _DrawerLikeContainer({super.key, required this.child});

  final Widget child;

  @override
  State<_DrawerLikeContainer> createState() => _DrawerLikeContainerState();
}

class _DrawerLikeContainerState extends State<_DrawerLikeContainer> {
  bool _showOverlay = false;

  void showOverlay() {
    setState(() {
      _showOverlay = true;
    });
  }

  @override
  Widget build(BuildContext context) {
    return Stack(
      children: <Widget>[
        widget.child,
        if (_showOverlay) Positioned.fill(child: Container(color: const Color(0x88000000))),
      ],
    );
  }
}
