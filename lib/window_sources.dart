import 'package:flutter/services.dart';

enum FrameGenerationPreset {
  performance,
  balanced,
  ultra;

  int get motionBlockSize => switch (this) {
    performance => 16,
    balanced => 8,
    ultra => 4,
  };
  String get label => switch (this) {
    performance => 'Rendimiento',
    balanced => 'Equilibrado',
    ultra => 'Ultra',
  };
  String get motionDescription => switch (this) {
    performance => 'movimiento en bloques de 16×16',
    balanced => 'movimiento en bloques de 8×8',
    ultra => 'refinamiento de movimiento de 16×16 a 8×8 y 4×4',
  };
}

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

  Future<WindowCaptureMetrics> startGenerationPreview(
    FrameGenerationPreset preset,
  ) async {
    final response = await _channel.invokeMapMethod<Object?, Object?>(
      'startGenerationPreview',
      {'preset': preset.name},
    );
    if (response == null) {
      throw PlatformException(
        code: 'empty_response',
        message: 'Windows no devolvió el estado de la generación.',
      );
    }

    return WindowCaptureMetrics.fromMap(response);
  }

  Future<WindowCaptureMetrics> stopGenerationPreview() async {
    final response = await _channel.invokeMapMethod<Object?, Object?>(
      'stopGenerationPreview',
    );
    if (response == null) {
      throw PlatformException(
        code: 'empty_response',
        message: 'Windows no devolvió el estado de la generación.',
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
    this.gpuCopyMs = 0,
    this.gpuDifferenceMs = 0,
    this.gpuMotionMs = 0,
    this.gpuTimingSamples = 0,
    this.gpuTimingError,
    this.captureCpuMs = 0,
    this.captureCpuSamples = 0,
    this.generationPreviewRunning = false,
    this.generatedFrames = 0,
    this.presentedFrames = 0,
    this.generationDroppedSnapshots = 0,
    this.generationRefreshRateHz = 0,
    this.generationFramesPerSecond = 0,
    this.generationPacingSamples = 0,
    this.generationPacingJitterMs = 0,
    this.generationPacingP50JitterMs = 0,
    this.generationPacingP95JitterMs = 0,
    this.generationPacingMaxJitterMs = 0,
    this.generationPacingMultiRefreshPercent = 0,
    this.generationCpuMs = 0,
    this.generationError,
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
  final double gpuCopyMs;
  final double gpuDifferenceMs;
  final double gpuMotionMs;
  final int gpuTimingSamples;
  final String? gpuTimingError;
  final double captureCpuMs;
  final int captureCpuSamples;
  final bool generationPreviewRunning;
  final int generatedFrames;
  final int presentedFrames;
  final int generationDroppedSnapshots;
  final int generationRefreshRateHz;
  final double generationFramesPerSecond;
  final int generationPacingSamples;
  final double generationPacingJitterMs;
  final double generationPacingP50JitterMs;
  final double generationPacingP95JitterMs;
  final double generationPacingMaxJitterMs;
  final double generationPacingMultiRefreshPercent;
  final double generationCpuMs;
  final String? generationError;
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
    final gpuCopyMs = map['gpuCopyMs'];
    final gpuDifferenceMs = map['gpuDifferenceMs'];
    final gpuMotionMs = map['gpuMotionMs'];
    final gpuTimingSamples = map['gpuTimingSamples'];
    final gpuTimingError = map['gpuTimingError'];
    final captureCpuMs = map['captureCpuMs'];
    final captureCpuSamples = map['captureCpuSamples'];
    final generationPreviewRunning = map['generationPreviewRunning'];
    final generatedFrames = map['generatedFrames'];
    final presentedFrames = map['presentedFrames'];
    final generationDroppedSnapshots = map['generationDroppedSnapshots'];
    final generationRefreshRateHz = map['generationRefreshRateHz'];
    final generationFramesPerSecond = map['generationFramesPerSecond'];
    final generationPacingSamples = map['generationPacingSamples'];
    final generationPacingJitterMs = map['generationPacingJitterMs'];
    final generationPacingP50JitterMs = map['generationPacingP50JitterMs'];
    final generationPacingP95JitterMs = map['generationPacingP95JitterMs'];
    final generationPacingMaxJitterMs = map['generationPacingMaxJitterMs'];
    final generationPacingMultiRefreshPercent =
        map['generationPacingMultiRefreshPercent'];
    final generationCpuMs = map['generationCpuMs'];
    final generationError = map['generationError'];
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
        (gpuCopyMs != null && gpuCopyMs is! num) ||
        (gpuDifferenceMs != null && gpuDifferenceMs is! num) ||
        (gpuMotionMs != null && gpuMotionMs is! num) ||
        (gpuTimingSamples != null && gpuTimingSamples is! int) ||
        (gpuTimingError != null && gpuTimingError is! String) ||
        (captureCpuMs != null && captureCpuMs is! num) ||
        (captureCpuSamples != null && captureCpuSamples is! int) ||
        (generationPreviewRunning != null &&
            generationPreviewRunning is! bool) ||
        (generatedFrames != null && generatedFrames is! int) ||
        (presentedFrames != null && presentedFrames is! int) ||
        (generationDroppedSnapshots != null &&
            generationDroppedSnapshots is! int) ||
        (generationRefreshRateHz != null &&
            generationRefreshRateHz is! int) ||
        (generationFramesPerSecond != null &&
            generationFramesPerSecond is! num) ||
        (generationPacingSamples != null && generationPacingSamples is! int) ||
        (generationPacingJitterMs != null &&
            generationPacingJitterMs is! num) ||
        (generationPacingP50JitterMs != null &&
            generationPacingP50JitterMs is! num) ||
        (generationPacingP95JitterMs != null &&
            generationPacingP95JitterMs is! num) ||
        (generationPacingMaxJitterMs != null &&
            generationPacingMaxJitterMs is! num) ||
        (generationPacingMultiRefreshPercent != null &&
            generationPacingMultiRefreshPercent is! num) ||
        (generationCpuMs != null && generationCpuMs is! num) ||
        (generationError != null && generationError is! String) ||
        (gpuPipelineError != null && gpuPipelineError is! String)) {
      throw const FormatException(
        'Respuesta inválida al consultar la captura.',
      );
    }

    final parsedGpuPipelineError = gpuPipelineError is String
        ? gpuPipelineError
        : null;
    final parsedGpuTimingError = gpuTimingError is String
        ? gpuTimingError
        : null;
    final parsedGenerationError = generationError is String
        ? generationError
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
      gpuCopyMs: gpuCopyMs is num ? gpuCopyMs.toDouble() : 0,
      gpuDifferenceMs: gpuDifferenceMs is num ? gpuDifferenceMs.toDouble() : 0,
      gpuMotionMs: gpuMotionMs is num ? gpuMotionMs.toDouble() : 0,
      gpuTimingSamples: gpuTimingSamples is int ? gpuTimingSamples : 0,
      gpuTimingError: parsedGpuTimingError,
      captureCpuMs: captureCpuMs is num ? captureCpuMs.toDouble() : 0,
      captureCpuSamples: captureCpuSamples is int ? captureCpuSamples : 0,
      generationPreviewRunning:
          generationPreviewRunning is bool && generationPreviewRunning,
      generatedFrames: generatedFrames is int ? generatedFrames : 0,
      presentedFrames: presentedFrames is int ? presentedFrames : 0,
      generationDroppedSnapshots: generationDroppedSnapshots is int
          ? generationDroppedSnapshots
          : 0,
      generationRefreshRateHz: generationRefreshRateHz is int
          ? generationRefreshRateHz
          : 0,
      generationFramesPerSecond: generationFramesPerSecond is num
          ? generationFramesPerSecond.toDouble()
          : 0,
      generationPacingSamples: generationPacingSamples is int
          ? generationPacingSamples
          : 0,
      generationPacingJitterMs: generationPacingJitterMs is num
          ? generationPacingJitterMs.toDouble()
          : 0,
      generationPacingP50JitterMs: generationPacingP50JitterMs is num
          ? generationPacingP50JitterMs.toDouble()
          : 0,
      generationPacingP95JitterMs: generationPacingP95JitterMs is num
          ? generationPacingP95JitterMs.toDouble()
          : 0,
      generationPacingMaxJitterMs: generationPacingMaxJitterMs is num
          ? generationPacingMaxJitterMs.toDouble()
          : 0,
      generationPacingMultiRefreshPercent:
          generationPacingMultiRefreshPercent is num
          ? generationPacingMultiRefreshPercent.toDouble()
          : 0,
      generationCpuMs: generationCpuMs is num ? generationCpuMs.toDouble() : 0,
      generationError: parsedGenerationError,
      gpuPipelineError: parsedGpuPipelineError,
    );
  }
}
