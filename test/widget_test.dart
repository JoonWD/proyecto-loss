import 'dart:async';
import 'dart:typed_data';

import 'package:cross_file/cross_file.dart';
import 'package:file_picker/file_picker.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:fpsvideo/fps_trend_chart.dart';
import 'package:material_ui/material_ui.dart';
import 'package:fpsvideo/main.dart';
import 'package:fpsvideo/video_metadata.dart';
import 'package:fpsvideo/window_sources.dart';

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
    expect(find.text('Sin archivo seleccionado'), findsOneWidget);
    expect(find.text('Añadir'), findsOneWidget);
    expect(find.text('EN DESARROLLO'), findsOneWidget);
    expect(
      find.textContaining('sintetiza un fotograma intermedio en GPU'),
      findsOneWidget,
    );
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
          readVideoMetadata: (_) async => null,
        ),
      ),
    );

    await tester.tap(find.text('Añadir'));
    await tester.pumpAndSettle();

    expect(find.text('demo.mp4'), findsOneWidget);
    expect(find.text('Cambiar'), findsOneWidget);
    expect(find.textContaining('1.5 MB'), findsOneWidget);
    expect(
      find.textContaining('Los metadatos no alimentan la captura de ventanas.'),
      findsOneWidget,
    );
  });

  testWidgets('clears the selected video and ignores pending metadata', (
    WidgetTester tester,
  ) async {
    final metadata = Completer<VideoDetails?>();
    await tester.pumpWidget(
      MaterialApp(
        home: GenerationHomePage(
          pickVideo: () async => VideoSource(
            name: 'demo.mp4',
            uri: Uri.file('C:\\demo.mp4'),
            sizeBytes: 1572864,
          ),
          readVideoMetadata: (_) => metadata.future,
        ),
      ),
    );

    await tester.tap(find.text('Añadir'));
    await tester.pump();
    expect(find.text('Cambiar'), findsOneWidget);
    expect(find.text('Limpiar'), findsOneWidget);

    await tester.tap(find.text('Limpiar'));
    await tester.pump();

    expect(find.text('Sin archivo seleccionado'), findsOneWidget);
    expect(find.text('Añadir'), findsOneWidget);
    expect(find.text('Limpiar'), findsNothing);

    metadata.complete(
      const VideoDetails(
        duration: Duration(minutes: 2),
        width: 1920,
        height: 1080,
        frameRate: 60,
      ),
    );
    await tester.pumpAndSettle();

    expect(find.text('Sin archivo seleccionado'), findsOneWidget);
    expect(find.textContaining('1920 × 1080'), findsNothing);
  });

  testWidgets('shows duration, resolution, and source frame rate', (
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
          readVideoMetadata: (_) async => const VideoDetails(
            duration: Duration(minutes: 2, seconds: 5),
            width: 1920,
            height: 1080,
            frameRate: 59.94,
          ),
        ),
      ),
    );

    await tester.tap(find.text('Añadir'));
    await tester.pumpAndSettle();

    expect(find.textContaining('1920 × 1080'), findsOneWidget);
    expect(find.textContaining('02:05'), findsOneWidget);
    expect(find.textContaining('59.94 FPS'), findsNWidgets(2));
  });

  testWidgets('explains when video metadata cannot be read', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      MaterialApp(
        home: GenerationHomePage(
          pickVideo: () async => VideoSource(
            name: 'unsupported.mp4',
            uri: Uri.file('C:\\unsupported.mp4'),
          ),
          readVideoMetadata: (_) async => null,
        ),
      ),
    );

    await tester.tap(find.text('Añadir'));
    await tester.pumpAndSettle();

    expect(
      find.text('No se pudieron leer los datos técnicos de este video.'),
      findsOneWidget,
    );
    expect(find.text('FPS no disponible'), findsNothing);
  });

  testWidgets('shows selected window monitor limits', (
    WidgetTester tester,
  ) async {
    await tester.pumpWidget(
      MaterialApp(
        home: GenerationHomePage(
          listWindowSources: () async => const [
            WindowSource(
              id: 42,
              title: 'Reproductor de prueba',
              process: 'player.exe',
              monitor: r'\\.\DISPLAY2',
              width: 2560,
              height: 1440,
              refreshRate: 165,
            ),
          ],
        ),
      ),
    );

    await tester.ensureVisible(find.text('Seleccionar ventana'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Seleccionar ventana'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 400));

    expect(find.text('Reproductor de prueba'), findsOneWidget);
    await tester.tap(find.text('Reproductor de prueba'));
    await tester.pumpAndSettle();

    expect(find.textContaining('Monitor 2'), findsOneWidget);
    expect(find.textContaining('2560 × 1440'), findsOneWidget);
    expect(find.textContaining('165 Hz'), findsOneWidget);
    expect(find.textContaining('player.exe'), findsNothing);
    expect(
      find.textContaining('Los fotogramas capturados se mantienen en GPU'),
      findsOneWidget,
    );
  });

  testWidgets('starts window capture and displays received frame metrics', (
    WidgetTester tester,
  ) async {
    var statusRequests = 0;
    var generationPreviewRunning = false;
    FrameGenerationPreset? requestedPreset;
    await tester.pumpWidget(
      MaterialApp(
        home: GenerationHomePage(
          listWindowSources: () async => const [
            WindowSource(
              id: 42,
              title: 'Reproductor de prueba',
              process: 'player.exe',
              monitor: r'\\.\DISPLAY2',
              width: 2560,
              height: 1440,
              refreshRate: 165,
            ),
          ],
          startWindowCapture: (_) async => const WindowCaptureMetrics(
            running: true,
            windowClosed: false,
            framesCaptured: 0,
            framesPerSecond: 0,
            width: 2560,
            height: 1440,
          ),
          readWindowCaptureStatus: () async {
            statusRequests++;
            return WindowCaptureMetrics(
              running: true,
              windowClosed: false,
              framesCaptured: 72,
              framesPerSecond: 144,
              width: 2560,
              height: 1440,
              gpuFramesQueued: 72,
              gpuComparisons: 70,
              gpuMotionEstimates: 69,
              gpuFramePairReady: true,
              gpuMotionFieldReady: true,
              gpuCopyMs: 0.12,
              gpuDifferenceMs: 0.21,
              gpuMotionMs: 1.34,
              gpuTimingSamples: 64,
              captureCpuMs: 1.56,
              captureCpuSamples: 64,
              generationPreviewRunning: generationPreviewRunning,
              generatedFrames: generationPreviewRunning ? 36 : 0,
              presentedFrames: generationPreviewRunning ? 72 : 0,
              generationDroppedSnapshots: generationPreviewRunning ? 3 : 0,
              generationRefreshRateHz: generationPreviewRunning ? 200 : 0,
              generationFramesPerSecond: generationPreviewRunning ? 48 : 0,
              generationPacingSamples: generationPreviewRunning ? 64 : 0,
              generationPacingJitterMs: generationPreviewRunning ? 0.18 : 0,
              generationPacingP50JitterMs: generationPreviewRunning ? 1.2 : 0,
              generationPacingP95JitterMs: generationPreviewRunning ? 3.2 : 0,
              generationPacingMaxJitterMs: generationPreviewRunning ? 4.1 : 0,
              generationPacingMultiRefreshPercent: generationPreviewRunning
                  ? 12.5
                  : 0,
              generationCpuMs: generationPreviewRunning ? 2.4 : 0,
            );
          },
          startGenerationPreview: (preset) async {
            requestedPreset = preset;
            generationPreviewRunning = true;
            return const WindowCaptureMetrics(
              running: true,
              windowClosed: false,
              framesCaptured: 72,
              framesPerSecond: 144,
              width: 2560,
              height: 1440,
              gpuFramesQueued: 72,
              gpuComparisons: 70,
              gpuMotionEstimates: 69,
              gpuFramePairReady: true,
              gpuMotionFieldReady: true,
              gpuCopyMs: 0.12,
              gpuDifferenceMs: 0.21,
              gpuMotionMs: 1.34,
              gpuTimingSamples: 64,
              captureCpuMs: 1.56,
              captureCpuSamples: 64,
              generationPreviewRunning: true,
              generatedFrames: 36,
              presentedFrames: 72,
              generationDroppedSnapshots: 3,
              generationRefreshRateHz: 200,
              generationFramesPerSecond: 48,
              generationPacingSamples: 64,
              generationPacingJitterMs: 0.18,
              generationPacingP50JitterMs: 1.2,
              generationPacingP95JitterMs: 3.2,
              generationPacingMaxJitterMs: 4.1,
              generationPacingMultiRefreshPercent: 12.5,
              generationCpuMs: 2.4,
            );
          },
          stopGenerationPreview: () async {
            generationPreviewRunning = false;
            return const WindowCaptureMetrics(
              running: true,
              windowClosed: false,
              framesCaptured: 72,
              framesPerSecond: 144,
              width: 2560,
              height: 1440,
            );
          },
          stopWindowCapture: () async {},
        ),
      ),
    );

    await tester.ensureVisible(find.text('Seleccionar ventana'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('Seleccionar ventana'));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 400));
    await tester.tap(find.text('Reproductor de prueba'));
    await tester.pumpAndSettle();

    await tester.tap(find.text('Iniciar captura'));
    await tester.pumpAndSettle();

    expect(find.text('Detener captura'), findsOneWidget);
    await tester.pump(const Duration(milliseconds: 500));
    await tester.pump();

    expect(statusRequests, greaterThanOrEqualTo(1));
    expect(find.text('Captura activa · 2560 × 1440'), findsOneWidget);
    expect(
      find.text('Copias GPU enviadas: 72 · par consecutivo listo'),
      findsOneWidget,
    );
    expect(find.text('Comparaciones temporales GPU: 70'), findsOneWidget);
    expect(
      find.text('Estimaciones de movimiento GPU: 69 · campo listo'),
      findsOneWidget,
    );
    expect(
      find.text(
        'GPU (última muestra): copia 0.12 ms · diferencia 0.21 ms · '
        'movimiento 1.34 ms',
      ),
      findsOneWidget,
    );
    expect(
      find.text('CPU (último callback por fotograma): 1.56 ms'),
      findsOneWidget,
    );
    expect(find.textContaining('fotogramas recibidos'), findsNothing);
    expect(find.text('144 FPS'), findsOneWidget);
    expect(find.text('Detener captura'), findsOneWidget);
    expect(find.text('TENDENCIA DE FPS'), findsOneWidget);
    expect(find.text('FPS CAPTURADOS'), findsOneWidget);
    expect(find.text('FOTOGRAMAS CAPTURADOS'), findsNothing);
    final trend = tester.widget<FpsTrendChart>(find.byType(FpsTrendChart));
    expect(trend.points.length, greaterThan(1));

    await tester.ensureVisible(
      find.byType(DropdownButtonFormField<FrameGenerationPreset>),
    );
    await tester.tap(
      find.byType(DropdownButtonFormField<FrameGenerationPreset>),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('Ultra').last);
    await tester.pumpAndSettle();

    await tester.ensureVisible(find.text('Probar generación'));
    await tester.tap(find.text('Probar generación'));
    await tester.pumpAndSettle();

    expect(requestedPreset, FrameGenerationPreset.ultra);
    expect(find.text('Detener generación'), findsOneWidget);
    expect(
      find.text('Intermedios generados: 36 · llamadas Present exitosas: 72'),
      findsOneWidget,
    );
    expect(find.text('Salida: 200 Hz · pares descartados: 3'), findsOneWidget);
    expect(
      find.text(
        'Cadencia DXGI (5 s): p50 1.20 ms · p95 3.20 ms · máx. 4.10 ms',
      ),
      findsOneWidget,
    );
    expect(
      find.text(
        'Desfase medio: 0.18 ms · intervalos >1 refresco: 12.5% '
        '(64 muestras)',
      ),
      findsOneWidget,
    );
    expect(
      find.textContaining(
        'llamadas Present exitosas, no fotogramas únicos confirmados en pantalla',
      ),
      findsOneWidget,
    );
    expect(
      find.textContaining(
        'Perfil Ultra: refinamiento de movimiento de 16×16 a 8×8 y 4×4',
      ),
      findsOneWidget,
    );
    expect(find.text('48 FPS'), findsOneWidget);
    expect(find.text('FPS DE SALIDA'), findsOneWidget);
    expect(find.text('PRESENTACIONES / S'), findsNothing);

    await tester.ensureVisible(find.text('Detener generación'));
    await tester.tap(find.text('Detener generación'));
    await tester.pumpAndSettle();
    expect(find.text('Probar generación'), findsOneWidget);
  });

  test('parses GPU staging metrics from native capture status', () {
    final metrics = WindowCaptureMetrics.fromMap({
      'running': true,
      'windowClosed': false,
      'framesCaptured': 1,
      'framesPerSecond': 60,
      'width': 1920,
      'height': 1080,
      'gpuFramesQueued': 3,
      'gpuComparisons': 2,
      'gpuMotionEstimates': 1,
      'gpuFramePairReady': true,
      'gpuMotionFieldReady': true,
      'gpuCopyMs': 0.12,
      'gpuDifferenceMs': 0.21,
      'gpuMotionMs': 1.34,
      'gpuTimingSamples': 64,
      'gpuTimingError': null,
      'captureCpuMs': 1.56,
      'captureCpuSamples': 64,
      'generationPreviewRunning': true,
      'generatedFrames': 12,
      'presentedFrames': 24,
      'generationDroppedSnapshots': 5,
      'generationRefreshRateHz': 200,
      'generationFramesPerSecond': 48,
      'generationPacingSamples': 64,
      'generationPacingJitterMs': 0.18,
      'generationPacingP50JitterMs': 1.2,
      'generationPacingP95JitterMs': 3.2,
      'generationPacingMaxJitterMs': 4.1,
      'generationPacingMultiRefreshPercent': 12.5,
      'generationCpuMs': 2.4,
      'generationError': null,
      'gpuPipelineError': null,
    });

    expect(metrics.gpuFramesQueued, 3);
    expect(metrics.gpuComparisons, 2);
    expect(metrics.gpuMotionEstimates, 1);
    expect(metrics.gpuFramePairReady, isTrue);
    expect(metrics.gpuMotionFieldReady, isTrue);
    expect(metrics.gpuCopyMs, 0.12);
    expect(metrics.gpuDifferenceMs, 0.21);
    expect(metrics.gpuMotionMs, 1.34);
    expect(metrics.gpuTimingSamples, 64);
    expect(metrics.gpuTimingError, isNull);
    expect(metrics.captureCpuMs, 1.56);
    expect(metrics.captureCpuSamples, 64);
    expect(metrics.generationPreviewRunning, isTrue);
    expect(metrics.generatedFrames, 12);
    expect(metrics.presentedFrames, 24);
    expect(metrics.generationDroppedSnapshots, 5);
    expect(metrics.generationRefreshRateHz, 200);
    expect(metrics.generationFramesPerSecond, 48);
    expect(metrics.generationPacingSamples, 64);
    expect(metrics.generationPacingJitterMs, 0.18);
    expect(metrics.generationPacingP50JitterMs, 1.2);
    expect(metrics.generationPacingP95JitterMs, 3.2);
    expect(metrics.generationPacingMaxJitterMs, 4.1);
    expect(metrics.generationPacingMultiRefreshPercent, 12.5);
    expect(metrics.generationCpuMs, 2.4);
    expect(metrics.generationError, isNull);
    expect(metrics.gpuPipelineError, isNull);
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
