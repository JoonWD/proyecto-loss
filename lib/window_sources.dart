import 'package:flutter/services.dart';

class WindowSource {
  const WindowSource({
    required this.id,
    required this.title,
    required this.process,
    required this.monitor,
    required this.width,
    required this.height,
    required this.refreshRate,
  });

  final int id;
  final String title;
  final String process;
  final String monitor;
  final int width;
  final int height;
  final int? refreshRate;

  String get displayName {
    final number = RegExp(r'DISPLAY(\d+)$').firstMatch(monitor)?.group(1);
    if (number != null) {
      return 'Monitor $number';
    }

    return monitor.isEmpty ? 'Monitor no identificado' : monitor;
  }

  String get displayResolution =>
      width > 0 && height > 0 ? '$width × $height' : 'Resolución no disponible';

  String get displayRefreshRate =>
      refreshRate == null ? 'Frecuencia no disponible' : '$refreshRate Hz';

  factory WindowSource.fromMap(Map<Object?, Object?> map) {
    final id = map['id'];
    final title = map['title'];
    final process = map['process'];
    final monitor = map['monitor'];
    final width = map['width'];
    final height = map['height'];
    final refreshRate = map['refreshRate'];

    if (id is! int ||
        title is! String ||
        process is! String ||
        monitor is! String ||
        width is! int ||
        height is! int ||
        refreshRate is! int) {
      throw const FormatException('Respuesta inválida al enumerar ventanas.');
    }

    return WindowSource(
      id: id,
      title: title,
      process: process,
      monitor: monitor,
      width: width,
      height: height,
      refreshRate: refreshRate > 1 ? refreshRate : null,
    );
  }
}

class WindowSourceService {
  WindowSourceService({MethodChannel? channel})
    : _channel = channel ?? const MethodChannel('fpsvideo/window_sources');

  final MethodChannel _channel;

  Future<List<WindowSource>> listWindows() async {
    final response = await _channel.invokeListMethod<Map<Object?, Object?>>(
      'listWindows',
    );
    if (response == null) {
      throw PlatformException(
        code: 'empty_response',
        message: 'Windows no devolvió la lista de ventanas.',
      );
    }

    return response.map(WindowSource.fromMap).toList(growable: false);
  }

  Future<WindowCaptureMetrics> startCapture(int windowId) async {
    final response = await _channel.invokeMapMethod<Object?, Object?>(
      'startCapture',
      {'id': windowId},
    );
    if (response == null) {
      throw PlatformException(
        code: 'empty_response',
        message: 'Windows no devolvió el estado de la captura.',
      );
    }

    return WindowCaptureMetrics.fromMap(response);
  }

  Future<WindowCaptureMetrics> getCaptureStatus() async {
    final response = await _channel.invokeMapMethod<Object?, Object?>(
      'getCaptureStatus',
    );
    if (response == null) {
      throw PlatformException(
        code: 'empty_response',
        message: 'Windows no devolvió el estado de la captura.',
      );
    }

    return WindowCaptureMetrics.fromMap(response);
  }

  Future<void> stopCapture() async {
    await _channel.invokeMethod<void>('stopCapture');
  }
}

class WindowCaptureMetrics {
  const WindowCaptureMetrics({
    required this.running,
    required this.windowClosed,
    required this.framesCaptured,
    required this.framesPerSecond,
    required this.width,
    required this.height,
    this.gpuFramesQueued = 0,
    this.gpuComparisons = 0,
    this.gpuMotionEstimates = 0,
    this.gpuFramePairReady = false,
    this.gpuMotionFieldReady = false,
    this.gpuPipelineError,
  });

  final bool running;
  final bool windowClosed;
  final int framesCaptured;
  final double framesPerSecond;
  final int width;
  final int height;
  final int gpuFramesQueued;
  final int gpuComparisons;
  final int gpuMotionEstimates;
  final bool gpuFramePairReady;
  final bool gpuMotionFieldReady;
  final String? gpuPipelineError;

  String get displayResolution =>
      width > 0 && height > 0 ? '$width × $height' : 'Esperando fotogramas…';

  factory WindowCaptureMetrics.fromMap(Map<Object?, Object?> map) {
    final running = map['running'];
    final windowClosed = map['windowClosed'];
    final framesCaptured = map['framesCaptured'];
    final framesPerSecond = map['framesPerSecond'];
    final width = map['width'];
    final height = map['height'];
    final gpuFramesQueued = map['gpuFramesQueued'];
    final gpuComparisons = map['gpuComparisons'];
    final gpuMotionEstimates = map['gpuMotionEstimates'];
    final gpuFramePairReady = map['gpuFramePairReady'];
    final gpuMotionFieldReady = map['gpuMotionFieldReady'];
    final gpuPipelineError = map['gpuPipelineError'];

    if (running is! bool ||
        windowClosed is! bool ||
        framesCaptured is! int ||
        framesPerSecond is! num ||
        width is! int ||
        height is! int ||
        (gpuFramesQueued != null && gpuFramesQueued is! int) ||
        (gpuComparisons != null && gpuComparisons is! int) ||
        (gpuMotionEstimates != null && gpuMotionEstimates is! int) ||
        (gpuFramePairReady != null && gpuFramePairReady is! bool) ||
        (gpuMotionFieldReady != null && gpuMotionFieldReady is! bool) ||
        (gpuPipelineError != null && gpuPipelineError is! String)) {
      throw const FormatException(
        'Respuesta inválida al consultar la captura.',
      );
    }

    final parsedGpuPipelineError = gpuPipelineError is String
        ? gpuPipelineError
        : null;
    return WindowCaptureMetrics(
      running: running,
      windowClosed: windowClosed,
      framesCaptured: framesCaptured,
      framesPerSecond: framesPerSecond.toDouble(),
      width: width,
      height: height,
      gpuFramesQueued: gpuFramesQueued is int ? gpuFramesQueued : 0,
      gpuComparisons: gpuComparisons is int ? gpuComparisons : 0,
      gpuMotionEstimates: gpuMotionEstimates is int ? gpuMotionEstimates : 0,
      gpuFramePairReady: gpuFramePairReady is bool && gpuFramePairReady,
      gpuMotionFieldReady: gpuMotionFieldReady is bool && gpuMotionFieldReady,
      gpuPipelineError: parsedGpuPipelineError,
    );
  }
}
