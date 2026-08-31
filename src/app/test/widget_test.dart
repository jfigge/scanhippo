// The app boots to a scan screen and cannot reach the board from a test
// harness, so this only asserts that the tree builds and lands somewhere
// sensible. The behaviour worth testing lives in the firmware, where
// src/test/host exercises it end to end.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:scanhippo/main.dart';

void main() {
  testWidgets('boots to the connect screen', (WidgetTester tester) async {
    await tester.pumpWidget(const ScanhippoApp());
    expect(find.text('scanhippo'), findsWidgets);
    expect(find.byType(Scaffold), findsOneWidget);
  });
}
