// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'package:collection/collection.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

import 'list_tile_tester.dart';
import 'semantics_tester.dart';

const _kRedColor = Color(0xFFFF0000);
const _kGreenColor = Color(0xFF00FF00);
const _kDragHandleIconData = IconData(0xe25d, fontFamily: 'MaterialIcons');

void main() {
  testWidgets('SliverReorderableList works well when having gestureSettings', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/103404
    const itemCount = 5;
    var onReorderCallCount = 0;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorder(int fromIndex, int toIndex) {
      onReorderCallCount += 1;
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    // The list has five elements of height 100
    await tester.pumpWidget(
      TestWidgetsApp(
        home: MediaQuery(
          data: const MediaQueryData(gestureSettings: DeviceGestureSettings(touchSlop: 8.0)),
          child: CustomScrollView(
            slivers: <Widget>[
              SliverReorderableList(
                itemCount: itemCount,
                itemBuilder: (BuildContext context, int index) {
                  return SizedBox(
                    key: ValueKey<int>(items[index]),
                    height: 100,
                    child: ReorderableDragStartListener(
                      index: index,
                      child: Text('item ${items[index]}'),
                    ),
                  );
                },
                onReorderItem: handleReorder,
              ),
            ],
          ),
        ),
      ),
    );

    // Start gesture on first item
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag a little bit to make `ImmediateMultiDragGestureRecognizer` compete with `VerticalDragGestureRecognizer`
    await drag.moveBy(const Offset(0, 10));
    await tester.pump();
    // Drag enough to move down the first item
    await drag.moveBy(const Offset(0, 40));
    await tester.pump();
    await drag.up();
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 1);
    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));
  });

  testWidgets('SliverReorderableList item has correct semantics', (WidgetTester tester) async {
    final semantics = SemanticsTester(tester);
    const itemCount = 5;
    var onReorderCallCount = 0;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorder(int fromIndex, int toIndex) {
      onReorderCallCount += 1;
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    // The list has five elements of height 100
    await tester.pumpWidget(
      TestWidgetsApp(
        home: MediaQuery(
          data: const MediaQueryData(gestureSettings: DeviceGestureSettings(touchSlop: 8.0)),
          child: CustomScrollView(
            slivers: <Widget>[
              SliverReorderableList(
                itemCount: itemCount,
                itemBuilder: (BuildContext context, int index) {
                  return SizedBox(
                    key: ValueKey<int>(items[index]),
                    height: 100,
                    child: ReorderableDragStartListener(
                      index: index,
                      child: Text('item ${items[index]}'),
                    ),
                  );
                },
                onReorderItem: handleReorder,
              ),
            ],
          ),
        ),
      ),
    );

    expect(
      semantics,
      includesNodeWith(label: 'item 0', actions: <SemanticsAction>[SemanticsAction.customAction]),
    );
    final SemanticsNode node = tester.getSemantics(find.text('item 0'));

    // perform custom action 'move down'.
    final int customActionId = CustomSemanticsAction.getIdentifier(
      const CustomSemanticsAction(label: 'Move down'),
    );
    tester.binding.pipelineOwner.semanticsOwner!.performAction(
      node.id,
      SemanticsAction.customAction,
      customActionId,
    );
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 1);
    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));

    semantics.dispose();
  });

  testWidgets('SliverReorderableList custom semantics action has correct label', (
    WidgetTester tester,
  ) async {
    const itemCount = 5;
    final items = List<int>.generate(itemCount, (int index) => index);
    // The list has five elements of height 100
    await tester.pumpWidget(
      TestWidgetsApp(
        home: MediaQuery(
          data: const MediaQueryData(gestureSettings: DeviceGestureSettings(touchSlop: 8.0)),
          child: CustomScrollView(
            slivers: <Widget>[
              SliverReorderableList(
                itemCount: itemCount,
                itemBuilder: (BuildContext context, int index) {
                  return SizedBox(
                    key: ValueKey<int>(items[index]),
                    height: 100,
                    child: ReorderableDragStartListener(
                      index: index,
                      child: Text('item ${items[index]}'),
                    ),
                  );
                },
                onReorderItem: (_, _) {},
              ),
            ],
          ),
        ),
      ),
    );
    final SemanticsNode node = tester.getSemantics(find.text('item 0'));
    final SemanticsData data = node.getSemanticsData();
    expect(data.customSemanticsActionIds!.length, 2);
    final CustomSemanticsAction action1 = CustomSemanticsAction.getAction(
      data.customSemanticsActionIds![0],
    )!;
    expect(action1.label, 'Move down');
    final CustomSemanticsAction action2 = CustomSemanticsAction.getAction(
      data.customSemanticsActionIds![1],
    )!;
    expect(action2.label, 'Move to the end');
  });

  // Regression test for https://github.com/flutter/flutter/issues/100451
  testWidgets('SliverReorderableList.builder respects findChildIndexCallback', (
    WidgetTester tester,
  ) async {
    var finderCalled = false;
    var itemCount = 7;
    late StateSetter stateSetter;

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            stateSetter = setState;
            return CustomScrollView(
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: itemCount,
                  itemBuilder: (_, int index) => Container(key: Key('$index'), height: 2000.0),
                  findChildIndexCallback: (Key key) {
                    finderCalled = true;
                    return null;
                  },
                  onReorderItem: (_, _) {},
                ),
              ],
            );
          },
        ),
      ),
    );
    expect(finderCalled, false);

    // Trigger update.
    stateSetter(() => itemCount = 77);
    await tester.pump();

    expect(finderCalled, true);
  });

  // Regression test for https://github.com/flutter/flutter/issues/88191
  testWidgets('Do not crash when dragging with two fingers simultaneously', (
    WidgetTester tester,
  ) async {
    final items = List<int>.generate(3, (int index) => index);
    void handleReorder(int fromIndex, int toIndex) {
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: ReorderableList(
          itemBuilder: (BuildContext context, int index) {
            return ReorderableDragStartListener(
              index: index,
              key: ValueKey<int>(items[index]),
              child: SizedBox(
                height: 100,
                child: Row(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: <Widget>[Text('item ${items[index]}')],
                ),
              ),
            );
          },
          itemCount: items.length,
          onReorderItem: handleReorder,
        ),
      ),
    );

    final TestGesture drag1 = await tester.startGesture(tester.getCenter(find.text('item 0')));
    final TestGesture drag2 = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kLongPressTimeout);

    await drag1.moveBy(const Offset(0, 100));
    await drag2.moveBy(const Offset(0, 100));
    await tester.pumpAndSettle();

    await drag1.up();
    await drag2.up();
    await tester.pumpAndSettle();

    expect(tester.takeException(), isNull);
  });

  testWidgets('negative itemCount should assert', (WidgetTester tester) async {
    final items = <int>[1, 2, 3];
    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext outerContext, StateSetter setState) {
            return CustomScrollView(
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: -1,
                  onReorderItem: (int fromIndex, int toIndex) {
                    setState(() {
                      items.insert(toIndex, items.removeAt(fromIndex));
                    });
                  },
                  itemBuilder: (BuildContext context, int index) {
                    return SizedBox(height: 100, child: Text('item ${items[index]}'));
                  },
                ),
              ],
            );
          },
        ),
      ),
    );
    expect(tester.takeException(), isA<AssertionError>());
  });

  testWidgets('zero itemCount should not build widget', (WidgetTester tester) async {
    final items = <int>[1, 2, 3];
    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext outerContext, StateSetter setState) {
            return CustomScrollView(
              slivers: <Widget>[
                SliverFixedExtentList.list(
                  itemExtent: 50.0,
                  children: const <Widget>[Text('before')],
                ),
                SliverReorderableList(
                  itemCount: 0,
                  onReorderItem: (int fromIndex, int toIndex) {
                    setState(() {
                      items.insert(toIndex, items.removeAt(fromIndex));
                    });
                  },
                  itemBuilder: (BuildContext context, int index) {
                    return SizedBox(height: 100, child: Text('item ${items[index]}'));
                  },
                ),
                SliverFixedExtentList.list(
                  itemExtent: 50.0,
                  children: const <Widget>[Text('after')],
                ),
              ],
            );
          },
        ),
      ),
    );

    expect(find.text('before'), findsOneWidget);
    expect(find.byType(SliverReorderableList), findsNothing);
    expect(find.text('after'), findsOneWidget);
  });

  testWidgets('SliverReorderableList, drag and drop, fixed height items', (
    WidgetTester tester,
  ) async {
    final items = List<int>.generate(8, (int index) => index);

    Future<void> pressDragRelease(Offset start, Offset delta) async {
      final TestGesture drag = await tester.startGesture(start);
      await tester.pump(kPressTimeout);
      await drag.moveBy(delta);
      await tester.pump(kPressTimeout);
      await drag.up();
      await tester.pumpAndSettle();
    }

    void check({List<int> visible = const <int>[], List<int> hidden = const <int>[]}) {
      for (final i in visible) {
        expect(find.text('item $i'), findsOneWidget);
      }
      for (final i in hidden) {
        expect(find.text('item $i'), findsNothing);
      }
    }

    // The SliverReorderableList is 800x600, 8 items, each item is 800x100 with
    // an "item $index" text widget at the item's origin.  Drags are initiated by
    // a simple press on the text widget.
    await tester.pumpWidget(TestList(items: items));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);

    // Drag item 0 downwards less than halfway and let it snap back. List
    // should remain as it is.
    await pressDragRelease(const Offset(12, 50), const Offset(12, 60));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));
    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4, 5, 6, 7]));

    // Drag item 0 downwards more than halfway to displace item 1.
    await pressDragRelease(tester.getCenter(find.text('item 0')), const Offset(0, 51));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);
    expect(tester.getTopLeft(find.text('item 1')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 100));
    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4, 5, 6, 7]));

    // Drag item 0 back to where it was.
    await pressDragRelease(tester.getCenter(find.text('item 0')), const Offset(0, -51));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));
    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4, 5, 6, 7]));

    // Drag item 1 to item 3
    await pressDragRelease(tester.getCenter(find.text('item 1')), const Offset(0, 151));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 300));
    expect(tester.getTopLeft(find.text('item 3')), const Offset(0, 200));
    expect(items, orderedEquals(<int>[0, 2, 3, 1, 4, 5, 6, 7]));

    // Drag item 1 back to where it was
    await pressDragRelease(tester.getCenter(find.text('item 1')), const Offset(0, -200));
    check(visible: <int>[0, 1, 2, 3, 4, 5], hidden: <int>[6, 7]);
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));
    expect(tester.getTopLeft(find.text('item 3')), const Offset(0, 300));
    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4, 5, 6, 7]));
  });

  testWidgets('SliverReorderableList, items inherit DefaultTextStyle, IconTheme', (
    WidgetTester tester,
  ) async {
    const textColor = Color(0xffffffff);
    const iconColor = Color(0xff0000ff);

    TextStyle getIconStyle() {
      return tester
          .widget<RichText>(find.descendant(of: find.byType(Icon), matching: find.byType(RichText)))
          .text
          .style!;
    }

    TextStyle getTextStyle() {
      return tester
          .widget<RichText>(
            find.descendant(of: find.text('item 0'), matching: find.byType(RichText)),
          )
          .text
          .style!;
    }

    // This SliverReorderableList has just one item: "item 0".
    await tester.pumpWidget(
      TestList(items: List<int>.of(<int>[0]), textColor: textColor, iconColor: iconColor),
    );
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(getIconStyle().color, iconColor);
    expect(getTextStyle().color, textColor);

    // Dragging item 0 causes it to be reparented in the overlay. The item
    // should still inherit the IconTheme and DefaultTextStyle because they are
    // InheritedThemes.
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 50));
    await tester.pump(kPressTimeout);
    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 50));
    expect(getIconStyle().color, iconColor);
    expect(getTextStyle().color, textColor);

    // Drag is complete, item 0 returns to where it was.
    await drag.up();
    await tester.pumpAndSettle();
    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(getIconStyle().color, iconColor);
    expect(getTextStyle().color, textColor);
  });

  testWidgets('SliverReorderableList - custom proxyDecorator', (WidgetTester tester) async {
    const fadeTransitionKey = ValueKey<String>('reordered-fade');

    await tester.pumpWidget(
      TestList(
        items: List<int>.of(<int>[0, 1, 2, 3]),
        proxyDecorator: (Widget child, int index, Animation<double> animation) {
          return AnimatedBuilder(
            animation: animation,
            builder: (BuildContext context, Widget? child) {
              final fadeValues = Tween<double>(begin: 1.0, end: 0.5);
              final Animation<double> fadeAnimation = animation.drive(fadeValues);
              return FadeTransition(key: fadeTransitionKey, opacity: fadeAnimation, child: child);
            },
            child: child,
          );
        },
      ),
    );

    Finder getItemFadeTransition() => find.byKey(fadeTransitionKey);

    expect(getItemFadeTransition(), findsNothing);

    // Start gesture on first item
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough for transition animation defined in proxyDecorator to start.
    await drag.moveBy(const Offset(0, 50));
    await tester.pump();

    // At the start, opacity should be at 1.0.
    expect(getItemFadeTransition(), findsOneWidget);
    FadeTransition fadeTransition = tester.widget(getItemFadeTransition());
    expect(fadeTransition.opacity.value, 1.0);

    // Let animation run halfway.
    await tester.pump(const Duration(milliseconds: 125));
    fadeTransition = tester.widget(getItemFadeTransition());
    expect(fadeTransition.opacity.value, greaterThan(0.5));
    expect(fadeTransition.opacity.value, lessThan(1.0));

    // Allow animation to run to the end.
    await tester.pumpAndSettle();
    expect(find.byKey(fadeTransitionKey), findsOneWidget);
    fadeTransition = tester.widget(getItemFadeTransition());
    expect(fadeTransition.opacity.value, 0.5);

    // Finish reordering.
    await drag.up();
    await tester.pumpAndSettle();
    expect(getItemFadeTransition(), findsNothing);
  });

  testWidgets(
    'ReorderableList supports items with nested list views without throwing layout exception.',
    (WidgetTester tester) async {
      await tester.pumpWidget(
        TestWidgetsApp(
          builder: (BuildContext context, Widget? child) {
            return MediaQuery(
              // Ensure there is always a top padding to simulate a phone with
              // safe area at the top. If the nested list doesn't have the
              // padding removed before it is put into the overlay it will
              // overflow the layout by the top padding.
              data: MediaQuery.of(context).copyWith(padding: const EdgeInsets.only(top: 50)),
              child: child!,
            );
          },
          home: ReorderableList(
            itemCount: 10,
            itemBuilder: (BuildContext context, int index) {
              return ReorderableDragStartListener(
                index: index,
                key: ValueKey<int>(index),
                child: Column(
                  children: <Widget>[
                    ListView(
                      shrinkWrap: true,
                      physics: const ClampingScrollPhysics(),
                      children: const <Widget>[
                        Text('Other data'),
                        Text('Other data'),
                        Text('Other data'),
                      ],
                    ),
                  ],
                ),
              );
            },
            onReorderItem: (_, _) {},
          ),
        ),
      );

      // Start gesture on first item
      final TestGesture drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<int>(0))),
      );
      await tester.pump(kPressTimeout);

      // Drag enough for move to start
      await drag.moveBy(const Offset(0, 50));
      await tester.pumpAndSettle();

      // There shouldn't be a layout overflow exception.
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets(
    'ReorderableList supports items with nested list views without throwing layout exception.',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/83224.
      await tester.pumpWidget(
        TestWidgetsApp(
          builder: (BuildContext context, Widget? child) {
            return MediaQuery(
              // Ensure there is always a top padding to simulate a phone with
              // safe area at the top. If the nested list doesn't have the
              // padding removed before it is put into the overlay it will
              // overflow the layout by the top padding.
              data: MediaQuery.of(context).copyWith(padding: const EdgeInsets.only(top: 50)),
              child: child!,
            );
          },
          home: ReorderableList(
            itemCount: 10,
            itemBuilder: (BuildContext context, int index) {
              return ReorderableDragStartListener(
                index: index,
                key: ValueKey<int>(index),
                child: Column(
                  children: <Widget>[
                    ListView(
                      shrinkWrap: true,
                      physics: const ClampingScrollPhysics(),
                      children: const <Widget>[
                        Text('Other data'),
                        Text('Other data'),
                        Text('Other data'),
                      ],
                    ),
                  ],
                ),
              );
            },
            onReorderItem: (_, _) {},
          ),
        ),
      );

      // Start gesture on first item.
      final TestGesture drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<int>(0))),
      );
      await tester.pump(kPressTimeout);

      // Drag enough for move to start.
      await drag.moveBy(const Offset(0, 50));
      await tester.pumpAndSettle();

      // There shouldn't be a layout overflow exception.
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets('SliverReorderableList - properly animates the drop in a reversed list', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/110949
    final items = List<int>.generate(8, (int index) => index);

    Future<void> pressDragRelease(Offset start, Offset delta) async {
      final TestGesture drag = await tester.startGesture(start);
      await tester.pump(kPressTimeout);
      await drag.moveBy(delta);
      await tester.pumpAndSettle();
      await drag.up();
      await tester.pump();
    }

    // The TestList is 800x600 SliverReorderableList with 8 items 800x100 each.
    // Each item has a text widget with 'item $index' that can be moved by a
    // press and drag gesture. For this test we are reversing the order so
    // the first item is at the bottom.
    await tester.pumpWidget(TestList(items: items, reverse: true));

    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 500));
    expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 300));

    // Drag item 0 up and insert it between item 1 and item 2. It should
    // smoothly animate.
    await pressDragRelease(tester.getCenter(find.text('item 0')), const Offset(0, -50));
    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 450));
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 500));
    expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 300));

    // After the first several frames we should be moving closer to the final position,
    // not further away as was the case with the original bug.
    await tester.pump(const Duration(milliseconds: 10));
    expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(450));
    expect(tester.getTopLeft(find.text('item 0')).dy, greaterThan(400));

    // Sample the middle (don't use exact values as it depends on the internal
    // curve being used).
    await tester.pump(const Duration(milliseconds: 125));
    expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(450));
    expect(tester.getTopLeft(find.text('item 0')).dy, greaterThan(400));

    // Sample the end of the animation.
    await tester.pump(const Duration(milliseconds: 100));
    expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(450));
    expect(tester.getTopLeft(find.text('item 0')).dy, greaterThan(400));

    // Wait for it to finish, it should be back to the original position
    await tester.pumpAndSettle();
    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 400));
  });

  testWidgets(
    'SliverReorderableList - properly animates the drop at starting position in a reversed list',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/84625
      final items = List<int>.generate(8, (int index) => index);

      Future<void> pressDragRelease(Offset start, Offset delta) async {
        final TestGesture drag = await tester.startGesture(start);
        await tester.pump(kPressTimeout);
        await drag.moveBy(delta);
        await tester.pumpAndSettle();
        await drag.up();
        await tester.pump();
      }

      // The TestList is 800x600 SliverReorderableList with 8 items 800x100 each.
      // Each item has a text widget with 'item $index' that can be moved by a
      // press and drag gesture. For this test we are reversing the order so
      // the first item is at the bottom.
      await tester.pumpWidget(TestList(items: items, reverse: true));

      expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 500));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 400));

      // Drag item 0 downwards off the edge and let it snap back. It should
      // smoothly animate back up.
      await pressDragRelease(tester.getCenter(find.text('item 0')), const Offset(0, 50));
      expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 550));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 400));

      // After the first several frames we should be moving closer to the final position,
      // not further away as was the case with the original bug.
      await tester.pump(const Duration(milliseconds: 10));
      expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(550));

      // Sample the middle (don't use exact values as it depends on the internal
      // curve being used).
      await tester.pump(const Duration(milliseconds: 125));
      expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(550));

      // Wait for it to finish, it should be back to the original position
      await tester.pumpAndSettle();
      expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 500));
    },
  );

  testWidgets('SliverReorderableList - properly animates the drop at starting position', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/150843
    // This tests the overshoot case where an item is dragged back 110% of the way
    final items = List<int>.generate(3, (int index) => index);

    // The TestList is 300x100 SliverReorderableList with 3 items 100x100 each.
    // Each item has a text widget with 'item $index' that can be moved by a
    // press and drag gesture. For this test the first item is at the top
    await tester.pumpWidget(TestList(items: items));

    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));

    // Drag item 0 downwards and then upwards.
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 100));
    await tester.pumpAndSettle();
    await drag.moveBy(const Offset(0, -110));
    await tester.pump();
    expect(tester.getTopLeft(find.text('item 0')), const Offset(0, -10));
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));

    // Now leave the drag, it should go to index 0.
    await drag.up();
    await tester.pump();

    // It should not go to index 1 and come back
    await tester.pump(const Duration(milliseconds: 200));
    expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(50));
  });

  testWidgets(
    'SliverReorderableList - properly animates the drop at starting position with reverse:true',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/150843
      // This tests the overshoot case where an item is dragged back 110% of the way in a reverse list
      final items = List<int>.generate(3, (int index) => index);

      // The TestList is 300x100 SliverReorderableList with 3 items 100x100 each.
      // Each item has a text widget with 'item $index' that can be moved by a
      // press and drag gesture. For this test the first item is at the top
      await tester.pumpWidget(TestList(items: items, reverse: true));

      expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 300.0));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 400.0));

      // Drag item 2 downwards and then upwards.
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 2')));
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 100));
      await tester.pumpAndSettle();
      await drag.moveBy(const Offset(0, -110));
      await tester.pump();
      expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 290));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 300));

      // Now leave the drag, it should go to index 1.
      await drag.up();
      await tester.pump();

      // It should not go to index 0 and come back
      await tester.pump(const Duration(milliseconds: 200));
      expect(tester.getTopLeft(find.text('item 2')).dy, greaterThan(350));
    },
  );

  testWidgets(
    'SliverReorderableList - properly animates the drop at starting position (undershoot)',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/88331
      // This tests the edge case where an item is dragged back only 90% of the way
      final items = List<int>.generate(3, (int index) => index);

      // The TestList is 300x100 SliverReorderableList with 3 items 100x100 each.
      // Each item has a text widget with 'item $index' that can be moved by a
      // press and drag gesture. For this test the first item is at the top
      await tester.pumpWidget(TestList(items: items));

      expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));

      // Drag item 0 downwards and then upwards (but not all the way back).
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 100));
      await tester.pumpAndSettle();
      await drag.moveBy(const Offset(0, -90));
      await tester.pump();
      expect(tester.getTopLeft(find.text('item 0')), const Offset(0, 10));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));

      // Now leave the drag, it should go to index 0.
      await drag.up();
      await tester.pump();

      // It should animate back to the original position
      await tester.pump(const Duration(milliseconds: 200));
      expect(tester.getTopLeft(find.text('item 0')).dy, lessThan(10));
    },
  );

  testWidgets(
    'SliverReorderableList - properly animates the drop at starting position with reverse:true (undershoot)',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/88331
      // This tests the edge case where an item is dragged back only 90% of the way in a reverse list
      final items = List<int>.generate(3, (int index) => index);

      // The TestList is 300x100 SliverReorderableList with 3 items 100x100 each.
      // Each item has a text widget with 'item $index' that can be moved by a
      // press and drag gesture. For this test the first item is at the top
      await tester.pumpWidget(TestList(items: items, reverse: true));

      expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 300.0));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 400.0));

      // Drag item 2 downwards and then upwards (but not all the way back).
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 2')));
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 100));
      await tester.pumpAndSettle();
      await drag.moveBy(const Offset(0, -90));
      await tester.pump();
      expect(tester.getTopLeft(find.text('item 2')), const Offset(0, 310));
      expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 300));

      // Now leave the drag, it should go to index 1.
      await drag.up();
      await tester.pump();

      // It should animate back to the original position
      await tester.pump(const Duration(milliseconds: 200));
      expect(tester.getTopLeft(find.text('item 2')).dy, closeTo(300, 10));
    },
  );

  testWidgets('ReorderableList animation jumping on interruption', (WidgetTester tester) async {
    // Regression test for https://github.com/flutter/flutter/issues/173243
    final items = List<int>.generate(3, (int index) => index);

    await tester.pumpWidget(TestList(items: items));
    await tester.pumpAndSettle();

    expect(tester.getTopLeft(find.text('item 0')), Offset.zero);
    expect(tester.getTopLeft(find.text('item 1')), const Offset(0, 100));

    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag item 0 down past the swap threshold at 50px.
    for (var i = 0; i < 6; i++) {
      await drag.moveBy(const Offset(0, 10));
      await tester.pump(const Duration(milliseconds: 50));
    }

    final double item1YBeforeInterrupt = tester.getCenter(find.text('item 1')).dy;

    // Drag back to trigger swap reversal.
    await drag.moveBy(const Offset(0, -10));
    await tester.pump(const Duration(milliseconds: 50));

    final double item1YAfterInterrupt = tester.getCenter(find.text('item 1')).dy;

    // Position should not jump when animation is interrupted.
    expect(
      item1YAfterInterrupt,
      closeTo(item1YBeforeInterrupt, 5.0),
      reason:
          'Animation jumping detected! Position changed from '
          '$item1YBeforeInterrupt to $item1YAfterInterrupt',
    );

    for (var i = 0; i < 5; i++) {
      await drag.moveBy(const Offset(0, -10));
      await tester.pump(const Duration(milliseconds: 50));
    }

    await drag.up();
    await tester.pumpAndSettle();
  });

  testWidgets('SliverReorderableList calls onReorderStart and onReorderEnd correctly', (
    WidgetTester tester,
  ) async {
    final items = List<int>.generate(8, (int index) => index);
    int? startIndex, endIndex;
    final Finder item0 = find.textContaining('item 0');

    await tester.pumpWidget(
      TestList(
        items: items,
        onReorderStart: (int index) {
          startIndex = index;
        },
        onReorderEnd: (int index) {
          endIndex = index;
        },
      ),
    );

    TestGesture drag = await tester.startGesture(tester.getCenter(item0));
    await tester.pump(kPressTimeout);
    // Drag enough for move to start.
    await drag.moveBy(const Offset(0, 20));

    expect(startIndex, equals(0));
    expect(endIndex, isNull);

    // Move item0 from index 0 to index 3
    await drag.moveBy(const Offset(0, 300));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(endIndex, equals(3));

    startIndex = null;
    endIndex = null;

    drag = await tester.startGesture(tester.getCenter(item0));
    await tester.pump(kPressTimeout);
    // Drag enough for move to start.
    await drag.moveBy(const Offset(0, 20));

    expect(startIndex, equals(2));
    expect(endIndex, isNull);

    // Move item0 from index 2 to index 0
    await drag.moveBy(const Offset(0, -200));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(endIndex, equals(0));
  });

  testWidgets('ReorderableList calls onReorderStart and onReorderEnd correctly', (
    WidgetTester tester,
  ) async {
    final items = List<int>.generate(8, (int index) => index);
    int? startIndex, endIndex;
    final Finder item0 = find.textContaining('item 0');

    void handleReorder(int fromIndex, int toIndex) {
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: ReorderableList(
          itemCount: items.length,
          itemBuilder: (BuildContext context, int index) {
            return SizedBox(
              key: ValueKey<int>(items[index]),
              height: 100,
              child: ReorderableDelayedDragStartListener(
                index: index,
                child: Text('item ${items[index]}'),
              ),
            );
          },
          onReorderItem: handleReorder,
          onReorderStart: (int index) {
            startIndex = index;
          },
          onReorderEnd: (int index) {
            endIndex = index;
          },
        ),
      ),
    );

    TestGesture drag = await tester.startGesture(tester.getCenter(item0));
    await tester.pump(kLongPressTimeout);
    // Drag enough for move to start.
    await drag.moveBy(const Offset(0, 20));

    expect(startIndex, equals(0));
    expect(endIndex, isNull);

    // Move item0 from index 0 to index 3
    await drag.moveBy(const Offset(0, 300));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(endIndex, equals(3));

    startIndex = null;
    endIndex = null;

    drag = await tester.startGesture(tester.getCenter(item0));
    await tester.pump(kLongPressTimeout);
    // Drag enough for move to start.
    await drag.moveBy(const Offset(0, 20));

    expect(startIndex, equals(2));
    expect(endIndex, isNull);

    // Move item0 from index 2 to index 0
    await drag.moveBy(const Offset(0, -200));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(endIndex, equals(0));
  });

  testWidgets('SliverReorderableList calls old onReorder callback correctly', (
    WidgetTester tester,
  ) async {
    const itemCount = 5;
    var onReorderCallCount = 0;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorder(int fromIndex, int toIndex) {
      onReorderCallCount += 1;

      if (fromIndex < toIndex) {
        toIndex -= 1;
      }

      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: CustomScrollView(
          slivers: <Widget>[
            SliverReorderableList(
              itemCount: items.length,
              itemBuilder: (BuildContext context, int index) {
                return SizedBox(
                  key: ValueKey<int>(items[index]),
                  height: 100,
                  child: ReorderableDragStartListener(
                    index: index,
                    child: Text('item ${items[index]}'),
                  ),
                );
              },
              onReorder: handleReorder,
            ),
          ],
        ),
      ),
    );

    // Start gesture on the first item.
    final TestGesture dragDown = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move down the first item.
    await dragDown.moveBy(const Offset(0, 50));
    await tester.pump();
    await dragDown.up();
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 1);
    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));

    // Now do the reverse.
    final TestGesture dragUp = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move up the first item.
    await dragUp.moveBy(const Offset(0, -50));
    await tester.pump();
    await dragUp.up();
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 2);
    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
  });

  testWidgets('SliverReorderableList calls onReorderItem callback correctly', (
    WidgetTester tester,
  ) async {
    const itemCount = 5;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorderItem(int fromIndex, int toIndex) {
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: CustomScrollView(
          slivers: <Widget>[
            SliverReorderableList(
              itemCount: items.length,
              itemBuilder: (BuildContext context, int index) {
                return SizedBox(
                  key: ValueKey<int>(items[index]),
                  height: 100,
                  child: ReorderableDragStartListener(
                    index: index,
                    child: Text('item ${items[index]}'),
                  ),
                );
              },
              onReorderItem: handleReorderItem,
            ),
          ],
        ),
      ),
    );

    // Start gesture on the first item.
    final TestGesture dragDown = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move down the first item.
    await dragDown.moveBy(const Offset(0, 50));
    await tester.pump();
    await dragDown.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));

    // Now do the reverse.
    final TestGesture dragUp = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move up the first item.
    await dragUp.moveBy(const Offset(0, -50));
    await tester.pump();
    await dragUp.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
  });

  testWidgets('SliverReorderableList asserts if neither onReorder and onReorderItem are provided', (
    WidgetTester tester,
  ) async {
    expect(
      () => SliverReorderableList(itemBuilder: (_, _) => const SizedBox(), itemCount: 0),
      throwsAssertionError,
    );
  });

  testWidgets('SliverReorderableList asserts if both onReorder and onReorderItem are provided', (
    WidgetTester tester,
  ) async {
    expect(
      () => SliverReorderableList(
        onReorder: (_, _) {},
        onReorderItem: (_, _) {},
        itemBuilder: (_, _) => const SizedBox(),
        itemCount: 0,
      ),
      throwsAssertionError,
    );
  });

  testWidgets('ReorderableList calls old onReorder callback correctly', (
    WidgetTester tester,
  ) async {
    const itemCount = 5;
    var onReorderCallCount = 0;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorder(int fromIndex, int toIndex) {
      onReorderCallCount += 1;

      if (fromIndex < toIndex) {
        toIndex -= 1;
      }

      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: ReorderableList(
          itemCount: items.length,
          itemBuilder: (BuildContext context, int index) {
            return SizedBox(
              key: ValueKey<int>(items[index]),
              height: 100,
              child: ReorderableDragStartListener(
                index: index,
                child: Text('item ${items[index]}'),
              ),
            );
          },
          onReorder: handleReorder,
        ),
      ),
    );

    // Start gesture on the first item.
    final TestGesture dragDown = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move down the first item.
    await dragDown.moveBy(const Offset(0, 50));
    await tester.pump();
    await dragDown.up();
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 1);
    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));

    // Now do the reverse.
    final TestGesture dragUp = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move up the first item.
    await dragUp.moveBy(const Offset(0, -50));
    await tester.pump();
    await dragUp.up();
    await tester.pumpAndSettle();

    expect(onReorderCallCount, 2);
    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
  });

  testWidgets('ReorderableList calls onReorderItem callback correctly', (
    WidgetTester tester,
  ) async {
    const itemCount = 5;
    final items = List<int>.generate(itemCount, (int index) => index);

    void handleReorderItem(int fromIndex, int toIndex) {
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    await tester.pumpWidget(
      TestWidgetsApp(
        home: ReorderableList(
          itemCount: items.length,
          itemBuilder: (BuildContext context, int index) {
            return SizedBox(
              key: ValueKey<int>(items[index]),
              height: 100,
              child: ReorderableDragStartListener(
                index: index,
                child: Text('item ${items[index]}'),
              ),
            );
          },
          onReorderItem: handleReorderItem,
        ),
      ),
    );

    // Start gesture on the first item.
    final TestGesture dragDown = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move down the first item.
    await dragDown.moveBy(const Offset(0, 50));
    await tester.pump();
    await dragDown.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));

    // Now do the reverse.
    final TestGesture dragUp = await tester.startGesture(tester.getCenter(find.text('item 0')));
    await tester.pump(kPressTimeout);

    // Drag enough to move up the first item.
    await dragUp.moveBy(const Offset(0, -50));
    await tester.pump();
    await dragUp.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
  });

  testWidgets('ReorderableList asserts if neither onReorder and onReorderItem are provided', (
    WidgetTester tester,
  ) async {
    expect(
      () => ReorderableList(itemBuilder: (_, _) => const SizedBox(), itemCount: 0),
      throwsAssertionError,
    );
  });

  testWidgets('ReorderableList asserts if both onReorder and onReorderItem are provided', (
    WidgetTester tester,
  ) async {
    expect(
      () => ReorderableList(
        onReorder: (_, _) {},
        onReorderItem: (_, _) {},
        itemBuilder: (_, _) => const SizedBox(),
        itemCount: 0,
      ),
      throwsAssertionError,
    );
  });

  testWidgets('ReorderableList asserts on both non-null itemExtent and prototypeItem', (
    WidgetTester tester,
  ) async {
    final numbers = <int>[0, 1, 2];
    expect(
      () => ReorderableList(
        itemBuilder: (BuildContext context, int index) {
          return SizedBox(
            key: ValueKey<int>(numbers[index]),
            height: 20 + numbers[index] * 10,
            child: ReorderableDragStartListener(
              index: index,
              child: Text(numbers[index].toString()),
            ),
          );
        },
        itemCount: numbers.length,
        itemExtent: 30,
        prototypeItem: const SizedBox(),
        onReorderItem: (_, _) {},
      ),
      throwsAssertionError,
    );
  });

  testWidgets('ReorderableList passes itemExtentBuilder to SliverReorderableList', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/155936
    const itemCount = 5;
    const items = <double>[10.0, 20.0, 30.0, 40.0, 50.0];

    void handleReorder(int fromIndex, int toIndex) {
      items.insert(toIndex, items.removeAt(fromIndex));
    }

    // The list has five elements, that indicate the extent for the item at the given index.
    await tester.pumpWidget(
      TestWidgetsApp(
        home: ReorderableList(
          itemBuilder: (_, int index) {
            return SizedBox(key: ValueKey<double>(items[index]), child: Text('Item $index'));
          },
          itemCount: itemCount,
          onReorderItem: handleReorder,
          itemExtentBuilder: (int index, SliverLayoutDimensions dimensions) {
            return items[index];
          },
        ),
      ),
    );

    const expectedExtents = <int, double>{0: 10.0, 1: 20.0, 2: 30.0, 3: 40.0, 4: 50.0};

    final itemExtents = <int, double>{
      for (int i = 0; i < itemCount; i++) i: tester.getSize(find.text('Item $i')).height,
    };

    expect(const MapEquality<int, double>().equals(itemExtents, expectedExtents), isTrue);
  });

  testWidgets('SliverReorderableList asserts on both non-null itemExtent and prototypeItem', (
    WidgetTester tester,
  ) async {
    final numbers = <int>[0, 1, 2];
    expect(
      () => SliverReorderableList(
        itemBuilder: (BuildContext context, int index) {
          return SizedBox(
            key: ValueKey<int>(numbers[index]),
            height: 20 + numbers[index] * 10,
            child: ReorderableDragStartListener(
              index: index,
              child: Text(numbers[index].toString()),
            ),
          );
        },
        itemCount: numbers.length,
        itemExtent: 30,
        prototypeItem: const SizedBox(),
        onReorderItem: (_, _) {},
      ),
      throwsAssertionError,
    );
  });

  testWidgets('if itemExtent is non-null, children have same extent in the scroll direction', (
    WidgetTester tester,
  ) async {
    final numbers = <int>[0, 1, 2];

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return ReorderableList(
              itemBuilder: (BuildContext context, int index) {
                return SizedBox(
                  key: ValueKey<int>(numbers[index]),
                  // children with different heights
                  height: 20 + numbers[index] * 10,
                  child: ReorderableDragStartListener(
                    index: index,
                    child: Text(numbers[index].toString()),
                  ),
                );
              },
              itemCount: numbers.length,
              itemExtent: 30,
              onReorderItem: (int fromIndex, int toIndex) {
                final int value = numbers.removeAt(fromIndex);
                numbers.insert(toIndex, value);
              },
            );
          },
        ),
      ),
    );

    final double item0Height = tester.getSize(find.text('0').hitTestable()).height;
    final double item1Height = tester.getSize(find.text('1').hitTestable()).height;
    final double item2Height = tester.getSize(find.text('2').hitTestable()).height;

    expect(item0Height, 30.0);
    expect(item1Height, 30.0);
    expect(item2Height, 30.0);
  });

  testWidgets('if prototypeItem is non-null, children have same extent in the scroll direction', (
    WidgetTester tester,
  ) async {
    final numbers = <int>[0, 1, 2];

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return ReorderableList(
              itemBuilder: (BuildContext context, int index) {
                return SizedBox(
                  key: ValueKey<int>(numbers[index]),
                  // children with different heights
                  height: 20 + numbers[index] * 10,
                  child: ReorderableDragStartListener(
                    index: index,
                    child: Text(numbers[index].toString()),
                  ),
                );
              },
              itemCount: numbers.length,
              prototypeItem: const SizedBox(height: 30, child: Text('3')),
              onReorderItem: (_, _) {},
            );
          },
        ),
      ),
    );

    final double item0Height = tester.getSize(find.text('0').hitTestable()).height;
    final double item1Height = tester.getSize(find.text('1').hitTestable()).height;
    final double item2Height = tester.getSize(find.text('2').hitTestable()).height;

    expect(item0Height, 30.0);
    expect(item1Height, 30.0);
    expect(item2Height, 30.0);
  });

  group('ReorderableDragStartListener', () {
    testWidgets('It should allow the item to be dragged when enabled is true', (
      WidgetTester tester,
    ) async {
      const itemCount = 5;
      var onReorderCallCount = 0;
      final items = List<int>.generate(itemCount, (int index) => index);

      void handleReorder(int fromIndex, int toIndex) {
        onReorderCallCount += 1;
        items.insert(toIndex, items.removeAt(fromIndex));
      }

      // The list has five elements of height 100
      await tester.pumpWidget(
        TestWidgetsApp(
          home: ReorderableList(
            itemCount: itemCount,
            itemBuilder: (BuildContext context, int index) {
              return SizedBox(
                key: ValueKey<int>(items[index]),
                height: 100,
                child: ReorderableDragStartListener(
                  index: index,
                  child: Text('item ${items[index]}'),
                ),
              );
            },
            onReorderItem: handleReorder,
          ),
        ),
      );

      // Start gesture on first item
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
      await tester.pump(kPressTimeout);

      // Drag enough to move down the first item
      await drag.moveBy(const Offset(0, 50));
      await tester.pump();
      await drag.up();
      await tester.pumpAndSettle();

      expect(onReorderCallCount, 1);
      expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));
    });

    testWidgets('It should not allow the item to be dragged when enabled is false', (
      WidgetTester tester,
    ) async {
      const itemCount = 5;
      var onReorderCallCount = 0;
      final items = List<int>.generate(itemCount, (int index) => index);

      void handleReorder(int fromIndex, int toIndex) {
        onReorderCallCount += 1;
        items.insert(toIndex, items.removeAt(fromIndex));
      }

      // The list has five elements of height 100
      await tester.pumpWidget(
        TestWidgetsApp(
          home: ReorderableList(
            itemCount: itemCount,
            itemBuilder: (BuildContext context, int index) {
              return SizedBox(
                key: ValueKey<int>(items[index]),
                height: 100,
                child: ReorderableDragStartListener(
                  index: index,
                  enabled: false,
                  child: Text('item ${items[index]}'),
                ),
              );
            },
            onReorderItem: handleReorder,
          ),
        ),
      );

      // Start gesture on first item
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
      await tester.pump(kLongPressTimeout);

      // Drag enough to move down the first item
      await drag.moveBy(const Offset(0, 50));
      await tester.pump();
      await drag.up();
      await tester.pumpAndSettle();

      expect(onReorderCallCount, 0);
      expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
    });
  });

  group('ReorderableDelayedDragStartListener', () {
    testWidgets('It should allow the item to be dragged when enabled is true', (
      WidgetTester tester,
    ) async {
      const itemCount = 5;
      var onReorderCallCount = 0;
      final items = List<int>.generate(itemCount, (int index) => index);

      void handleReorder(int fromIndex, int toIndex) {
        onReorderCallCount += 1;
        items.insert(toIndex, items.removeAt(fromIndex));
      }

      // The list has five elements of height 100
      await tester.pumpWidget(
        TestWidgetsApp(
          home: ReorderableList(
            itemCount: itemCount,
            itemBuilder: (BuildContext context, int index) {
              return SizedBox(
                key: ValueKey<int>(items[index]),
                height: 100,
                child: ReorderableDelayedDragStartListener(
                  index: index,
                  child: Text('item ${items[index]}'),
                ),
              );
            },
            onReorderItem: handleReorder,
          ),
        ),
      );
      await tester.pumpAndSettle();

      // Start gesture on first item
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
      await tester.pump(kLongPressTimeout);

      // Drag enough to move down the first item
      await drag.moveBy(const Offset(0, 50));
      await tester.pump();
      await drag.up();
      await tester.pumpAndSettle();

      expect(onReorderCallCount, 1);
      expect(items, orderedEquals(<int>[1, 0, 2, 3, 4]));
    });

    testWidgets('It should not allow the item to be dragged when enabled is false', (
      WidgetTester tester,
    ) async {
      const itemCount = 5;
      var onReorderCallCount = 0;
      final items = List<int>.generate(itemCount, (int index) => index);

      void handleReorder(int fromIndex, int toIndex) {
        onReorderCallCount += 1;
        items.insert(toIndex, items.removeAt(fromIndex));
      }

      // The list has five elements of height 100
      await tester.pumpWidget(
        TestWidgetsApp(
          home: ReorderableList(
            itemCount: itemCount,
            itemBuilder: (BuildContext context, int index) {
              return SizedBox(
                key: ValueKey<int>(items[index]),
                height: 100,
                child: ReorderableDelayedDragStartListener(
                  index: index,
                  enabled: false,
                  child: Text('item ${items[index]}'),
                ),
              );
            },
            onReorderItem: handleReorder,
          ),
        ),
      );

      // Start gesture on first item
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('item 0')));
      await tester.pump(kLongPressTimeout);

      // Drag enough to move down the first item
      await drag.moveBy(const Offset(0, 50));
      await tester.pump();
      await drag.up();
      await tester.pumpAndSettle();

      expect(onReorderCallCount, 0);
      expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
    });
  });

  testWidgets('SliverReorderableList properly disposes items', (WidgetTester tester) async {
    // Regression test for https://github.com/flutter/flutter/issues/105010
    const itemCount = 5;
    final items = List<int>.generate(itemCount, (int index) => index);
    var showList = false;

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            if (!showList) {
              return GestureDetector(
                onTap: () => setState(() {
                  showList = true;
                }),
                child: const Text('Show list'),
              );
            }
            return Column(
              children: <Widget>[
                Expanded(
                  child: CustomScrollView(
                    slivers: <Widget>[
                      SliverReorderableList(
                        itemCount: itemCount,
                        itemBuilder: (BuildContext context, int index) {
                          return ReorderableDragStartListener(
                            key: ValueKey<String>('item-$index'),
                            index: index,
                            child: TestListTile(title: Text('item ${items[index]}')),
                          );
                        },
                        onReorderItem: (_, _) {},
                      ),
                    ],
                  ),
                ),
                GestureDetector(
                  onTap: () => setState(() {
                    showList = false;
                  }),
                  child: const Text('Close list'),
                ),
              ],
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('Show list'));
    await tester.pumpAndSettle();

    final Finder item0 = find.text('item 0');
    expect(item0, findsOneWidget);

    // Start gesture on first item without drag up event.
    final TestGesture drag = await tester.startGesture(tester.getCenter(item0));
    await drag.moveBy(const Offset(0, 200));
    await tester.pump();

    await tester.tap(find.text('Close list'));
    await tester.pumpAndSettle();

    expect(item0, findsNothing);
  });

  testWidgets('SliverReorderableList auto scrolls speed is configurable', (
    WidgetTester tester,
  ) async {
    Future<void> pumpFor({
      required Duration duration,
      Duration interval = const Duration(milliseconds: 50),
    }) async {
      await tester.pump();

      int times = (duration.inMilliseconds / interval.inMilliseconds).ceil();
      while (times > 0) {
        await tester.pump(interval + const Duration(milliseconds: 1));
        await tester.idle();
        times--;
      }
    }

    Future<double> pumpListAndDrag({required double autoScrollerVelocityScalar}) async {
      final items = List<int>.generate(10, (int index) => index);
      final scrollController = ScrollController();
      addTearDown(scrollController.dispose);

      await tester.pumpWidget(
        TestWidgetsApp(
          home: CustomScrollView(
            controller: scrollController,
            slivers: <Widget>[
              SliverReorderableList(
                itemBuilder: (BuildContext context, int index) {
                  return Container(
                    key: ValueKey<int>(items[index]),
                    height: 100,
                    color: items[index].isOdd ? _kRedColor : _kGreenColor,
                    child: ReorderableDragStartListener(
                      index: index,
                      child: Row(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: <Widget>[
                          Text('item ${items[index]}'),
                          const Icon(_kDragHandleIconData),
                        ],
                      ),
                    ),
                  );
                },
                itemCount: items.length,
                onReorderItem: (_, _) {},
                autoScrollerVelocityScalar: autoScrollerVelocityScalar,
              ),
            ],
          ),
        ),
      );

      expect(scrollController.offset, 0);

      final Finder item = find.text('item 0');
      final TestGesture drag = await tester.startGesture(tester.getCenter(item));

      // Drag just enough to touch the edge but not surpass it, so the
      // auto scroller is not yet triggered
      await drag.moveBy(const Offset(0, 500));
      await pumpFor(duration: const Duration(milliseconds: 200));

      expect(scrollController.offset, 0);

      // Now drag a little bit more so the auto scroller triggers
      await drag.moveBy(const Offset(0, 50));
      await pumpFor(
        duration: const Duration(milliseconds: 600),
        interval: Duration(milliseconds: (1000 / autoScrollerVelocityScalar).round()),
      );

      return scrollController.offset;
    }

    const double fastVelocityScalar = 20;
    final double offsetForFastScroller = await pumpListAndDrag(
      autoScrollerVelocityScalar: fastVelocityScalar,
    );

    // Reset widget tree
    await tester.pumpWidget(const SizedBox());

    const double slowVelocityScalar = 5;
    final double offsetForSlowScroller = await pumpListAndDrag(
      autoScrollerVelocityScalar: slowVelocityScalar,
    );

    expect(offsetForFastScroller / offsetForSlowScroller, fastVelocityScalar / slowVelocityScalar);
  });

  testWidgets(
    'Null check error when dragging and dropping last element into last index with reverse:true',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/132077
      const itemCount = 5;
      final items = List<String>.generate(itemCount, (int index) => 'Item ${index + 1}');

      await tester.pumpWidget(
        TestWidgetsApp(
          home: ReorderableList(
            onReorderItem: (int oldIndex, int newIndex) {
              final String item = items.removeAt(oldIndex);
              items.insert(newIndex, item);
            },
            itemCount: items.length,
            reverse: true,
            itemBuilder: (BuildContext context, int index) {
              return ReorderableDragStartListener(
                key: Key('$index'),
                index: index,
                child: TestListTile(title: Text(items[index])),
              );
            },
          ),
        ),
      );

      // Start gesture on last item
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('Item 5')));
      await tester.pump(kLongPressTimeout);

      // Drag to move up the last item, and drop at the last index
      await drag.moveBy(const Offset(0, -50));
      await tester.pump();
      await drag.up();
      await tester.pumpAndSettle();

      expect(tester.takeException(), null);
    },
  );

  testWidgets('When creating a new item, be in the correct position', (WidgetTester tester) async {
    await tester.pumpWidget(
      TestWidgetsApp(
        home: LayoutBuilder(
          builder: (_, BoxConstraints view) {
            // The third one just appears on the screen
            final double itemSize = view.maxWidth / 2 - 20;
            return CustomScrollView(
              scrollDirection: Axis.horizontal,
              cacheExtent: 0, // The fourth one will not be created in the initial state.
              slivers: <Widget>[
                SliverReorderableList(
                  itemBuilder: (BuildContext context, int index) {
                    return ReorderableDragStartListener(
                      key: ValueKey<int>(index),
                      index: index,
                      child: Builder(
                        builder: (BuildContext context) {
                          return SizedBox(width: itemSize, child: Text('$index'));
                        },
                      ),
                    );
                  },
                  itemCount: 4,
                  onReorderItem: (_, _) {},
                ),
              ],
            );
          },
        ),
      ),
    );
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('0')));
    await tester.pump(kLongPressTimeout);
    await drag.moveBy(const Offset(20, 0));
    await tester.pump();
    expect(find.text('3').hitTestable(at: Alignment.topLeft), findsNothing);
    await drag.up();
    await tester.pumpAndSettle();
  });

  testWidgets('Tests the correctness of the drop animation in various scenarios', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/138994
    late Size screenSize;
    final itemSizes = <double>[20, 50, 30, 80, 100, 30];
    Future<void> pumpFor(bool reverse, Axis scrollDirection) async {
      await tester.pumpWidget(
        TestWidgetsApp(
          home: Builder(
            builder: (BuildContext context) {
              screenSize = MediaQuery.sizeOf(context);
              return CustomScrollView(
                reverse: reverse,
                scrollDirection: scrollDirection,
                slivers: <Widget>[
                  SliverReorderableList(
                    itemBuilder: (BuildContext context, int index) {
                      return ReorderableDragStartListener(
                        key: ValueKey<int>(index),
                        index: index,
                        child: Builder(
                          builder: (BuildContext context) {
                            return SizedBox(
                              height: scrollDirection == Axis.vertical
                                  ? itemSizes[index]
                                  : double.infinity,
                              width: scrollDirection == Axis.horizontal
                                  ? itemSizes[index]
                                  : double.infinity,
                              child: Text('$index'),
                            );
                          },
                        ),
                      );
                    },
                    itemCount: itemSizes.length,
                    onReorderItem: (_, _) {},
                  ),
                ],
              );
            },
          ),
        ),
      );
    }

    Future<void> testMove(
      int from,
      int to, {
      bool reverse = false,
      Axis scrollDirection = Axis.vertical,
    }) async {
      await pumpFor(reverse, scrollDirection);
      final double targetOffset = (List<double>.of(itemSizes)..removeAt(from)).sublist(0, to).sum;
      final targetPosition = reverse
          ? (scrollDirection == Axis.vertical
                ? Offset(0, screenSize.height - targetOffset - itemSizes[from])
                : Offset(screenSize.width - targetOffset - itemSizes[from], 0))
          : (scrollDirection == Axis.vertical ? Offset(0, targetOffset) : Offset(targetOffset, 0));
      final Offset moveOffset = targetPosition - tester.getTopLeft(find.text('$from'));
      await tester.timedDrag(find.text('$from'), moveOffset, const Duration(seconds: 1));
      // Before the drop animation starts
      final Offset animationBeginOffset = tester.getTopLeft(find.text('$from'));
      // Halfway through the animation
      await tester.pump(const Duration(milliseconds: 125));
      expect(
        tester.getTopLeft(find.text('$from')),
        Offset.lerp(animationBeginOffset, targetPosition, 0.5),
      );
      // Animation ends
      await tester.pump(const Duration(milliseconds: 125));
      expect(tester.getTopLeft(find.text('$from')), targetPosition);
      await tester.pumpAndSettle();
    }

    final testCases = <(int, int)>[(3, 1), (3, 3), (3, 5), (0, 5), (5, 0)];
    for (final element in testCases) {
      await testMove(element.$1, element.$2);
      await testMove(element.$1, element.$2, reverse: true);
      await testMove(element.$1, element.$2, scrollDirection: Axis.horizontal);
      await testMove(element.$1, element.$2, reverse: true, scrollDirection: Axis.horizontal);
    }
  });

  testWidgets('Tests that the item position is correct when prototypeItem or itemExtent are set', (
    WidgetTester tester,
  ) async {
    Future<void> pumpFor({Widget? prototypeItem, double? itemExtent}) async {
      await tester.pumpWidget(
        TestWidgetsApp(
          home: CustomScrollView(
            slivers: <Widget>[
              SliverReorderableList(
                itemBuilder: (BuildContext context, int index) {
                  return ReorderableDragStartListener(
                    key: ValueKey<int>(index),
                    index: index,
                    child: SizedBox(height: 100, child: Text('$index')),
                  );
                },
                itemCount: 5,
                itemExtent: itemExtent,
                prototypeItem: prototypeItem,
                onReorderItem: (_, _) {},
              ),
            ],
          ),
        ),
      );
    }

    Future<void> testFor({Widget? prototypeItem, double? itemExtent}) async {
      await pumpFor(prototypeItem: prototypeItem, itemExtent: itemExtent);
      final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('0')));
      await tester.pump(kLongPressTimeout);
      await drag.moveBy(const Offset(0, 20));
      await tester.pump();
      expect(tester.getTopLeft(find.text('1')), const Offset(0, 100));
      await drag.up();
      await tester.pumpAndSettle();
    }

    await testFor();
    await testFor(prototypeItem: const SizedBox(height: 100, width: 100, child: Text('prototype')));
    await testFor(itemExtent: 100);
  });

  testWidgets('The item being dragged will not be affected by layout constraints.', (
    WidgetTester tester,
  ) async {
    final itemLayoutConstraints = <int, BoxConstraints>{};
    await tester.pumpWidget(
      TestWidgetsApp(
        home: CustomScrollView(
          slivers: <Widget>[
            SliverReorderableList(
              itemBuilder: (BuildContext context, int index) {
                return LayoutBuilder(
                  key: ValueKey<int>(index),
                  builder: (BuildContext context, BoxConstraints constraints) {
                    itemLayoutConstraints[index] = constraints;
                    return SizedBox(
                      height: 100,
                      child: ReorderableDragStartListener(index: index, child: Text('$index')),
                    );
                  },
                );
              },
              itemCount: 5,
              onReorderItem: (_, _) {},
            ),
          ],
        ),
      ),
    );
    final preDragLayoutConstraints = Map<int, BoxConstraints>.of(itemLayoutConstraints);
    itemLayoutConstraints.clear();
    final TestGesture drag = await tester.startGesture(tester.getCenter(find.text('0')));
    await tester.pump(kLongPressTimeout);
    await drag.moveBy(const Offset(0, 20));
    await tester.pump();
    expect(itemLayoutConstraints, preDragLayoutConstraints);
    await drag.up();
    await tester.pumpAndSettle();
  });

  testWidgets('DragBoundary defines the boundary for ReorderableList.', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      TestWidgetsApp(
        home: Align(
          alignment: Alignment.topLeft,
          child: Container(
            margin: const EdgeInsets.only(top: 100),
            height: 300,
            child: DragBoundary(
              child: CustomScrollView(
                slivers: <Widget>[
                  SliverReorderableList(
                    itemBuilder: (BuildContext context, int index) {
                      return ReorderableDragStartListener(
                        key: ValueKey<int>(index),
                        index: index,
                        child: Text('$index'),
                      );
                    },
                    itemCount: 5,
                    onReorderItem: (_, _) {},
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
    TestGesture drag = await tester.startGesture(tester.getCenter(find.text('0')));
    await tester.pump(kLongPressTimeout);
    await drag.moveBy(const Offset(0, -400));
    await tester.pumpAndSettle();
    expect(tester.getTopLeft(find.text('0')), const Offset(0, 100));
    await drag.up();
    await tester.pumpAndSettle();

    drag = await tester.startGesture(tester.getCenter(find.text('0')));
    await tester.pump(kLongPressTimeout);
    await drag.moveBy(const Offset(0, 800));
    await tester.pumpAndSettle();
    expect(tester.getBottomLeft(find.text('0')), const Offset(0, 400));
    await drag.up();
    await tester.pumpAndSettle();
  });

  testWidgets('ReorderableList does not crash at zero area', (WidgetTester tester) async {
    await tester.pumpWidget(
      TestWidgetsApp(
        home: Center(
          child: SizedBox.shrink(
            child: ReorderableList(
              itemBuilder: (_, _) => const Text(key: Key('x'), 'X'),
              itemCount: 3,
              onReorderItem: (_, _) {},
            ),
          ),
        ),
      ),
    );
    expect(tester.getSize(find.byType(ReorderableList)), Size.zero);
  });

  testWidgets('ReorderableDragStartListener does not crash at zero area', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      const TestWidgetsApp(
        home: Center(
          child: SizedBox.shrink(child: ReorderableDragStartListener(index: 1, child: Text('X'))),
        ),
      ),
    );
    expect(tester.getSize(find.byType(ReorderableDragStartListener)), Size.zero);
  });

  testWidgets('ReorderableDelayedDragStartListener does not crash at zero area', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      const TestWidgetsApp(
        home: Center(
          child: SizedBox.shrink(
            child: ReorderableDelayedDragStartListener(index: 1, child: Text('X')),
          ),
        ),
      ),
    );
    expect(tester.getSize(find.byType(ReorderableDelayedDragStartListener)), Size.zero);
  });

  testWidgets(
    'SliverReorderableList gap does not flip when dragging a taller item over a shorter one',
    (WidgetTester tester) async {
      // Regression test for https://github.com/flutter/flutter/issues/194436.
      const itemHeights = <double>[68, 85, 126, 97, 54, 106, 110, 119];
      final items = List<int>.generate(itemHeights.length, (int index) => index);

      await tester.pumpWidget(
        TestWidgetsApp(
          home: StatefulBuilder(
            builder: (BuildContext context, StateSetter setState) {
              return CustomScrollView(
                slivers: <Widget>[
                  SliverReorderableList(
                    itemCount: items.length,
                    itemBuilder: (BuildContext context, int index) {
                      final int item = items[index];
                      return SizedBox(
                        key: ValueKey<int>(item),
                        height: itemHeights[item],
                        child: ReorderableDragStartListener(
                          index: index,
                          child: Text('item $item'),
                        ),
                      );
                    },
                    onReorderItem: (int fromIndex, int toIndex) {
                      setState(() {
                        items.insert(toIndex, items.removeAt(fromIndex));
                      });
                    },
                  ),
                ],
              );
            },
          ),
        ),
      );

      final Finder item4 = find.text('item 4');
      final Finder item5 = find.text('item 5');
      expect(tester.getTopLeft(item4).dy, 376.0);
      expect(tester.getTopLeft(item5).dy, 430.0);

      // Pick up item 5 (106px) and move it up into the top half of item 4 (54px).
      final TestGesture drag = await tester.startGesture(tester.getCenter(item5));
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, -48.5));
      await tester.pumpAndSettle();

      // Item 4 is pushed down by item 5's extent: 376 + 106.
      final double pushedDown = tester.getTopLeft(item4).dy;
      expect(pushedDown, 482.0);

      // Creep upward half a pixel at a time; item 4 must not flip back to 376.
      for (var move = 0; move < 8; move++) {
        await drag.moveBy(const Offset(0, -0.5));
        await tester.pumpAndSettle();
        expect(tester.getTopLeft(item4).dy, pushedDown);
      }

      await drag.up();
      await tester.pumpAndSettle();
    },
  );

  testWidgets('SliverReorderableList preserves child state when reordering by drag', (
    WidgetTester tester,
  ) async {
    // Regression test for https://github.com/flutter/flutter/issues/161137.
    final items = <int>[0, 1, 2, 3, 4];
    final initCounts = <int, int>{};
    final disposeCounts = <int, int>{};
    final deactivateCounts = <int, int>{};
    var useKeepAlive = true;

    Widget buildList({bool callSetStateOnReorder = false}) {
      return TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return CustomScrollView(
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: items.length,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = items[index];
                    return Padding(
                      key: ValueKey<int>(id),
                      padding: EdgeInsets.zero,
                      child: useKeepAlive
                          ? _StatefulReorderableItem(
                              id: id,
                              index: index,
                              onInit: () => initCounts[id] = (initCounts[id] ?? 0) + 1,
                              onDeactivate: () =>
                                  deactivateCounts[id] = (deactivateCounts[id] ?? 0) + 1,
                              onDispose: () => disposeCounts[id] = (disposeCounts[id] ?? 0) + 1,
                            )
                          : _PlainStatefulReorderableItem(id: id, index: index),
                    );
                  },
                  onReorderItem: (int oldIndex, int newIndex) {
                    void reorder() {
                      items.insert(newIndex, items.removeAt(oldIndex));
                    }

                    if (callSetStateOnReorder) {
                      setState(reorder);
                    } else {
                      reorder();
                    }
                  },
                ),
              ],
            );
          },
        ),
      );
    }

    // With AutomaticKeepAliveClientMixin and no setState in onReorderItem.
    await tester.pumpWidget(buildList());
    await tester.tap(find.text('item 0: false'));
    await tester.tap(find.text('item 1: false'));
    await tester.tap(find.text('item 2: false'));
    await tester.pump();
    expect(find.text('item 0: true'), findsOneWidget);
    expect(find.text('item 1: true'), findsOneWidget);
    expect(find.text('item 2: true'), findsOneWidget);

    // Drag item 1 below item 2.
    final TestGesture drag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-1'))),
    );
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();

    // Dragged item retains state while in the overlay.
    expect(find.text('item 1: true'), findsOneWidget);

    await drag.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[0, 2, 1, 3, 4]));
    expect(find.text('item 0: true'), findsOneWidget);
    expect(find.text('item 1: true'), findsOneWidget);
    expect(find.text('item 2: true'), findsOneWidget);
    for (final id in <int>[0, 1, 2, 3, 4]) {
      expect(initCounts[id], 1, reason: 'item $id should not be recreated');
      expect(disposeCounts[id] ?? 0, 0, reason: 'item $id should not be disposed');
    }
    // Untouched item 0 should not even be deactivated.
    expect(deactivateCounts[0] ?? 0, 0);

    // Dragging the displaced item (item 2, now at index 1) again still works.
    final TestGesture secondDrag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-2'))),
    );
    await tester.pump(kPressTimeout);
    await secondDrag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();
    await secondDrag.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[0, 1, 2, 3, 4]));
    expect(find.text('item 1: true'), findsOneWidget);
    expect(find.text('item 2: true'), findsOneWidget);

    // Without AutomaticKeepAliveClientMixin and with setState in onReorderItem.
    useKeepAlive = false;
    await tester.pumpWidget(const SizedBox.shrink());
    await tester.pumpWidget(buildList(callSetStateOnReorder: true));
    await tester.tap(find.text('item 1: false'));
    await tester.tap(find.text('item 2: false'));
    await tester.pump();

    final TestGesture plainDrag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-1'))),
    );
    await tester.pump(kPressTimeout);
    await plainDrag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();
    expect(find.text('item 1: true'), findsOneWidget);
    await plainDrag.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[0, 2, 1, 3, 4]));
    expect(find.text('item 1: true'), findsOneWidget);
    expect(find.text('item 2: true'), findsOneWidget);
  });

  testWidgets('SliverReorderableList preserves child state when parent reorders items', (
    WidgetTester tester,
  ) async {
    final items = <int>[0, 1, 2];
    final disposeCounts = <int, int>{};
    late StateSetter setState;

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setter) {
            setState = setter;
            return CustomScrollView(
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: items.length,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = items[index];
                    return _StatefulReorderableItem(
                      key: ValueKey<int>(id),
                      id: id,
                      index: index,
                      onDispose: () => disposeCounts[id] = (disposeCounts[id] ?? 0) + 1,
                    );
                  },
                  onReorderItem: (_, _) {},
                ),
              ],
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('item 0: false'));
    await tester.pump();
    expect(find.text('item 0: true'), findsOneWidget);

    setState(() {
      items
        ..clear()
        ..addAll(<int>[1, 2, 0]);
    });
    await tester.pump();

    expect(find.text('item 0: true'), findsOneWidget);
    expect(find.text('item 1: false'), findsOneWidget);
    expect(find.text('item 2: false'), findsOneWidget);
    expect(disposeCounts, isEmpty);

    // Replacing an item's key disposes the old state and creates fresh state.
    setState(() {
      items[2] = 99;
    });
    await tester.pump();

    expect(find.text('item 0: true'), findsNothing);
    expect(find.text('item 99: false'), findsOneWidget);
    expect(disposeCounts[0], 1);
  });

  testWidgets(
    'SliverReorderableList preserves dragged child state when dropped in place or canceled',
    (WidgetTester tester) async {
      final listKey = GlobalKey<SliverReorderableListState>();
      final items = <int>[0, 1, 2];
      late StateSetter setState;

      await tester.pumpWidget(
        TestWidgetsApp(
          home: StatefulBuilder(
            builder: (BuildContext context, StateSetter setter) {
              setState = setter;
              return CustomScrollView(
                slivers: <Widget>[
                  SliverReorderableList(
                    key: listKey,
                    itemCount: items.length,
                    itemBuilder: (BuildContext context, int index) {
                      final int id = items[index];
                      return _StatefulReorderableItem(key: ValueKey<int>(id), id: id, index: index);
                    },
                    onReorderItem: (_, _) {},
                  ),
                ],
              );
            },
          ),
        ),
      );

      await tester.tap(find.text('item 0: false'));
      await tester.pump();

      // Drop back in original position.
      TestGesture drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
      );
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 10));
      await tester.pump();
      expect(find.text('item 0: true'), findsOneWidget);
      await drag.up();
      await tester.pumpAndSettle();
      expect(find.text('item 0: true'), findsOneWidget);

      // Cancel mid-drag.
      drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
      );
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 60));
      await tester.pump();
      listKey.currentState!.cancelReorder();
      await tester.pumpAndSettle();
      await drag.up();
      await tester.pumpAndSettle();
      expect(find.text('item 0: true'), findsOneWidget);

      // Append an item mid-drag (triggers cancelReorder in didUpdateWidget).
      drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
      );
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 60));
      await tester.pump();
      setState(() => items.add(3));
      await tester.pumpAndSettle();
      await drag.up();
      await tester.pumpAndSettle();
      expect(find.text('item 0: true'), findsOneWidget);
      expect(tester.takeException(), isNull);

      // Prepend an item mid-drag (shifts the dragged item's index).
      drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
      );
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 60));
      await tester.pump();
      setState(() => items.insert(0, 99));
      await tester.pumpAndSettle();
      await drag.up();
      await tester.pumpAndSettle();
      expect(find.text('item 0: true'), findsOneWidget);
      expect(tester.takeException(), isNull);

      // Remove the dragged item itself mid-drag.
      drag = await tester.startGesture(
        tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
      );
      await tester.pump(kPressTimeout);
      await drag.moveBy(const Offset(0, 60));
      await tester.pump();
      setState(() => items.remove(0));
      await tester.pumpAndSettle();
      await drag.up();
      await tester.pumpAndSettle();
      expect(find.text('item 0: true'), findsNothing);
      expect(tester.takeException(), isNull);
    },
  );

  testWidgets('SliverReorderableList scopes child keys per list and supports GlobalKey children', (
    WidgetTester tester,
  ) async {
    final listA = <int>[0, 1];
    final listB = <int>[0, 1];
    final globalKeys = <int, GlobalKey>{0: GlobalKey(), 1: GlobalKey()};
    Key? observedProxyChildKey = const ValueKey<String>('sentinel');

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return CustomScrollView(
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: listA.length,
                  proxyDecorator: (Widget child, int index, Animation<double> animation) {
                    observedProxyChildKey = child.key;
                    return child;
                  },
                  itemBuilder: (BuildContext context, int index) {
                    final int id = listA[index];
                    return _StatefulReorderableItem(
                      key: ValueKey<int>(id),
                      id: id,
                      index: index,
                      prefix: 'A',
                    );
                  },
                  onReorderItem: (int oldIndex, int newIndex) {
                    setState(() => listA.insert(newIndex, listA.removeAt(oldIndex)));
                  },
                ),
                SliverReorderableList(
                  itemCount: listB.length,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = listB[index];
                    return _StatefulReorderableItem(
                      key: ValueKey<int>(id),
                      id: id,
                      index: index,
                      prefix: 'B',
                    );
                  },
                  onReorderItem: (int oldIndex, int newIndex) {
                    setState(() => listB.insert(newIndex, listB.removeAt(oldIndex)));
                  },
                ),
                SliverReorderableList(
                  itemCount: 2,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = listA[index];
                    return _StatefulReorderableItem(
                      key: globalKeys[id],
                      id: id,
                      index: index,
                      prefix: 'G',
                    );
                  },
                  onReorderItem: (_, _) {},
                ),
              ],
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('A 1: false'));
    await tester.tap(find.text('B 1: false'));
    await tester.tap(find.text('G 1: false'));
    await tester.pump();

    // Drag A 0 below A 1 (also swaps G's order via listA).
    final TestGesture drag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-A-0'))),
    );
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(observedProxyChildKey, isNull);
    expect(listA, orderedEquals(<int>[1, 0]));
    expect(find.text('A 1: true'), findsOneWidget);
    expect(find.text('B 1: true'), findsOneWidget);
    expect(find.text('G 1: true'), findsOneWidget);
    expect(tester.takeException(), isNull);
  });

  testWidgets('SliverReorderableList preserves keep-alive state after reorder and scrolling', (
    WidgetTester tester,
  ) async {
    final controller = ScrollController();
    addTearDown(controller.dispose);
    final items = List<int>.generate(20, (int index) => index);

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return CustomScrollView(
              controller: controller,
              scrollCacheExtent: const ScrollCacheExtent.pixels(0),
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: items.length,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = items[index];
                    return _StatefulReorderableItem(key: ValueKey<int>(id), id: id, index: index);
                  },
                  onReorderItem: (int oldIndex, int newIndex) {
                    setState(() => items.insert(newIndex, items.removeAt(oldIndex)));
                  },
                ),
              ],
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('item 1: false'));
    await tester.tap(find.text('item 2: false'));
    await tester.pump();

    // Drag item 1 below item 2.
    final TestGesture drag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-1'))),
    );
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();
    expect(items.take(3), orderedEquals(<int>[0, 2, 1]));

    // Scroll far down so both reordered items leave the viewport, then scroll back.
    controller.jumpTo(1200);
    await tester.pumpAndSettle();
    expect(find.text('item 1: true'), findsNothing);
    expect(find.text('item 2: true'), findsNothing);

    controller.jumpTo(0);
    await tester.pumpAndSettle();
    expect(find.text('item 1: true'), findsOneWidget);
    expect(find.text('item 2: true'), findsOneWidget);
  });

  testWidgets('ReorderableList preserves child state when reordered', (WidgetTester tester) async {
    final items = <int>[0, 1, 2];

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return ReorderableList(
              itemCount: items.length,
              itemBuilder: (BuildContext context, int index) {
                final int id = items[index];
                return _PlainStatefulReorderableItem(key: ValueKey<int>(id), id: id, index: index);
              },
              onReorderItem: (int oldIndex, int newIndex) {
                setState(() => items.insert(newIndex, items.removeAt(oldIndex)));
              },
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('item 0: false'));
    await tester.tap(find.text('item 1: false'));
    await tester.pump();

    final TestGesture drag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
    );
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 60));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(items, orderedEquals(<int>[1, 0, 2]));
    expect(find.text('item 0: true'), findsOneWidget);
    expect(find.text('item 1: true'), findsOneWidget);
  });

  testWidgets('SliverReorderableList preserves dragged item state when scrolled off-screen', (
    WidgetTester tester,
  ) async {
    final items = List<int>.generate(30, (int index) => index);

    await tester.pumpWidget(
      TestWidgetsApp(
        home: StatefulBuilder(
          builder: (BuildContext context, StateSetter setState) {
            return CustomScrollView(
              scrollCacheExtent: const ScrollCacheExtent.pixels(0),
              slivers: <Widget>[
                SliverReorderableList(
                  itemCount: items.length,
                  itemBuilder: (BuildContext context, int index) {
                    final int id = items[index];
                    return _StatefulReorderableItem(key: ValueKey<int>(id), id: id, index: index);
                  },
                  onReorderItem: (int oldIndex, int newIndex) {
                    setState(() => items.insert(newIndex, items.removeAt(oldIndex)));
                  },
                ),
              ],
            );
          },
        ),
      ),
    );

    await tester.tap(find.text('item 0: false'));
    await tester.pump();
    expect(find.text('item 0: true'), findsOneWidget);

    // Drag item 0 near the bottom edge to auto-scroll its original slot off-screen.
    final TestGesture drag = await tester.startGesture(
      tester.getCenter(find.byKey(const ValueKey<String>('drag-0'))),
    );
    await tester.pump(kPressTimeout);
    await drag.moveBy(const Offset(0, 700));
    await tester.pump(const Duration(seconds: 10));
    await tester.pumpAndSettle();
    expect(find.text('item 0: true'), findsOneWidget);

    // Drag back to the top so slot 0 is remounted, then drop in place.
    await drag.moveBy(const Offset(0, -1400));
    await tester.pump(const Duration(seconds: 10));
    await tester.pumpAndSettle();
    await drag.up();
    await tester.pumpAndSettle();

    expect(items.first, 0);
    expect(find.text('item 0: true'), findsOneWidget);
    expect(tester.takeException(), isNull);
  });
}

class TestList extends StatelessWidget {
  const TestList({
    super.key,
    this.textColor,
    this.iconColor,
    this.proxyDecorator,
    required this.items,
    this.reverse = false,
    this.onReorderStart,
    this.onReorderEnd,
    this.autoScrollerVelocityScalar,
  });

  final List<int> items;
  final Color? textColor;
  final Color? iconColor;
  final ReorderItemProxyDecorator? proxyDecorator;
  final bool reverse;
  final void Function(int)? onReorderStart, onReorderEnd;
  final double? autoScrollerVelocityScalar;

  @override
  Widget build(BuildContext context) {
    return TestWidgetsApp(
      home: DefaultTextStyle(
        style: TextStyle(color: textColor),
        child: IconTheme(
          data: IconThemeData(color: iconColor),
          child: StatefulBuilder(
            builder: (BuildContext outerContext, StateSetter setState) {
              final List<int> items = this.items;
              return CustomScrollView(
                reverse: reverse,
                slivers: <Widget>[
                  SliverReorderableList(
                    itemBuilder: (BuildContext context, int index) {
                      return Container(
                        key: ValueKey<int>(items[index]),
                        height: 100,
                        color: items[index].isOdd ? _kRedColor : _kGreenColor,
                        child: ReorderableDragStartListener(
                          index: index,
                          child: Row(
                            crossAxisAlignment: CrossAxisAlignment.start,
                            children: <Widget>[
                              Text('item ${items[index]}'),
                              const Icon(_kDragHandleIconData),
                            ],
                          ),
                        ),
                      );
                    },
                    itemCount: items.length,
                    onReorderItem: (int fromIndex, int toIndex) {
                      setState(() {
                        items.insert(toIndex, items.removeAt(fromIndex));
                      });
                    },
                    proxyDecorator: proxyDecorator,
                    onReorderStart: onReorderStart,
                    onReorderEnd: onReorderEnd,
                    autoScrollerVelocityScalar: autoScrollerVelocityScalar,
                  ),
                ],
              );
            },
          ),
        ),
      ),
    );
  }
}

class _StatefulReorderableItem extends StatefulWidget {
  const _StatefulReorderableItem({
    super.key,
    required this.id,
    required this.index,
    this.prefix = 'item',
    this.onInit,
    this.onDeactivate,
    this.onDispose,
  });

  final int id;
  final int index;
  final String prefix;
  final VoidCallback? onInit;
  final VoidCallback? onDeactivate;
  final VoidCallback? onDispose;

  @override
  State<_StatefulReorderableItem> createState() => _StatefulReorderableItemState();
}

class _StatefulReorderableItemState extends State<_StatefulReorderableItem>
    with AutomaticKeepAliveClientMixin {
  bool _selected = false;

  @override
  bool get wantKeepAlive => true;

  @override
  void initState() {
    super.initState();
    widget.onInit?.call();
  }

  @override
  void deactivate() {
    widget.onDeactivate?.call();
    super.deactivate();
  }

  @override
  void dispose() {
    widget.onDispose?.call();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    super.build(context);
    final dragKey = widget.prefix == 'item'
        ? 'drag-${widget.id}'
        : 'drag-${widget.prefix}-${widget.id}';
    return SizedBox(
      height: 100,
      child: Row(
        children: <Widget>[
          GestureDetector(
            onTap: () => setState(() => _selected = !_selected),
            child: Text('${widget.prefix} ${widget.id}: $_selected'),
          ),
          const Spacer(),
          ReorderableDragStartListener(
            index: widget.index,
            child: SizedBox(
              key: ValueKey<String>(dragKey),
              width: 50,
              height: 100,
              child: const ColoredBox(color: _kRedColor),
            ),
          ),
        ],
      ),
    );
  }
}

class _PlainStatefulReorderableItem extends StatefulWidget {
  const _PlainStatefulReorderableItem({super.key, required this.id, required this.index});

  final int id;
  final int index;

  @override
  State<_PlainStatefulReorderableItem> createState() => _PlainStatefulReorderableItemState();
}

class _PlainStatefulReorderableItemState extends State<_PlainStatefulReorderableItem> {
  bool _selected = false;

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      height: 100,
      child: Row(
        children: <Widget>[
          GestureDetector(
            onTap: () => setState(() => _selected = !_selected),
            child: Text('item ${widget.id}: $_selected'),
          ),
          const Spacer(),
          ReorderableDragStartListener(
            index: widget.index,
            child: SizedBox(
              key: ValueKey<String>('drag-${widget.id}'),
              width: 50,
              height: 100,
              child: const ColoredBox(color: _kGreenColor),
            ),
          ),
        ],
      ),
    );
  }
}
