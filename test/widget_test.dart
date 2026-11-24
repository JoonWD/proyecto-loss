import 'dart:typed_data';

import 'package:cross_file/cross_file.dart';
import 'package:file_picker/file_picker.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:fpsvideo/main.dart';

void main() {
  test(
    'loads file size asynchronously when picker metadata omits it',
    () async {
      final file = _FakePlatformFile(
        name: 'demo.mp4',
        uri: Uri.file('C:\\demo.mp4'),
        asynchronousSize: 1572864,
      );

      final source = await VideoSource.fromPlatformFile(file);

      expect(source.sizeBytes, 1572864);
      expect(file.asynchronousSizeReads, 1);
    },
  );

  testWidgets('shows the frame generation prototype', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(const FPSVideoApp());

    expect(find.text('Generación de fotogramas'), findsOneWidget);
    expect(find.text('Aún no hay una fuente seleccionada'), findsOneWidget);
    expect(find.text('Seleccionar video'), findsOneWidget);
    expect(find.text('EN DESARROLLO'), findsOneWidget);
    expect(find.text('0'), findsNothing);
  });

  testWidgets('shows the selected video without claiming processing started', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      MaterialApp(
        home: GenerationHomePage(
          pickVideo: () async => VideoSource(
            name: 'demo.mp4',
            uri: Uri.file('C:\\demo.mp4'),
            sizeBytes: 1572864,
          ),
        ),
      ),
    );

    await tester.tap(find.text('Seleccionar video'));
    await tester.pumpAndSettle();

    expect(find.text('demo.mp4'), findsOneWidget);
    expect(find.text('Cambiar video'), findsOneWidget);
    expect(find.textContaining('1.5 MB'), findsOneWidget);
    expect(
      find.textContaining('El motor de generación aún no está conectado.'),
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

final class _FakePlatformFile extends PlatformFile {
  _FakePlatformFile({
    required this.name,
    required this.uri,
    required this.asynchronousSize,
  });

  @override
  final String name;

  @override
  final Uri uri;

  final int asynchronousSize;
  var asynchronousSizeReads = 0;

  @override
  XFile get xFile => throw UnimplementedError();

  @override
  int? lengthSync() => null;

  @override
  Future<int?> length() async {
    asynchronousSizeReads++;
    return asynchronousSize;
  }

  @override
  Future<Uint8List> readAsBytes() => throw UnimplementedError();

  @override
  Stream<Uint8List> readAsByteStream() => throw UnimplementedError();
}
