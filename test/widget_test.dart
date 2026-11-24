import 'dart:ui' show Size;

import 'package:flutter_test/flutter_test.dart';
import 'package:fpsvideo/main.dart';

void main() {
  testWidgets('shows the frame generation prototype', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(const FPSVideoApp());

    expect(find.text('Generación de fotogramas'), findsOneWidget);
    expect(find.text('Aún no hay una fuente seleccionada'), findsOneWidget);
    expect(find.text('EN DESARROLLO'), findsOneWidget);
    expect(find.text('0'), findsNothing);
  });

  testWidgets('explains that source selection is not implemented', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(const FPSVideoApp());

    await tester.tap(find.text('Seleccionar fuente'));
    await tester.pump();

    expect(
      find.text(
        'La selección de fuente estará disponible en una próxima etapa.',
      ),
      findsOneWidget,
    );
  });

  testWidgets('fits a narrow desktop window without layout errors', (
    WidgetTester tester,
  ) async {
    tester.view.physicalSize = const Size(400, 720);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);

    await tester.pumpWidget(const FPSVideoApp());

    expect(tester.takeException(), isNull);
    expect(find.text('FPS DE ENTRADA'), findsOneWidget);
  });
}
