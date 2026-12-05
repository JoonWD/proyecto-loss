import 'dart:async';

import 'package:file_picker/file_picker.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'fps_trend_chart.dart';
import 'video_metadata.dart';
import 'window_sources.dart';

const _background = Color(0xFF0D0F14);
const _sidebar = Color(0xFF10131A);
const _surface = Color(0xFF151922);
const _border = Color(0xFF262B37);
const _primaryText = Color(0xFFF2F3F7);
const _mutedText = Color(0xFF969EAD);
const _accent = Color(0xFF9B8AFB);

String _formatFileSize(int bytes) {
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  var size = bytes.toDouble();
  var unitIndex = 0;

  while (size >= 1024 && unitIndex < units.length - 1) {
    size /= 1024;
    unitIndex++;
  }

  return '${size.toStringAsFixed(unitIndex == 0 ? 0 : 1)} ${units[unitIndex]}';
}

String _formatFrameRate(double frameRate) {
  final rounded = frameRate.roundToDouble();
  return frameRate == rounded
      ? rounded.toInt().toString()
      : frameRate.toStringAsFixed(2);
}

String _formatDuration(Duration? duration) {
  if (duration == null) {
    return 'Duración no disponible';
  }

  final hours = duration.inHours;
  final minutes = duration.inMinutes.remainder(60).toString().padLeft(2, '0');
  final seconds = duration.inSeconds.remainder(60).toString().padLeft(2, '0');
  final time = '$minutes:$seconds';

  return hours > 0 ? '${hours.toString().padLeft(2, '0')}:$time' : time;
}

void main() {
  runApp(const FPSVideoApp());
}

class VideoSource {
  const VideoSource({required this.name, required this.uri, this.sizeBytes});

  final String name;
  final Uri uri;
  final int? sizeBytes;

  static Future<VideoSource> fromPlatformFile(PlatformFile file) async {
    return VideoSource(
      name: file.name,
      uri: file.uri,
      sizeBytes: file.lengthSync() ?? await file.length(),
    );
  }
}

final _videoMetadataService = VideoMetadataService();

Future<VideoDetails?> _readVideoDetails(VideoSource source) async {
  if (source.uri.scheme != 'file') {
    throw UnsupportedError('La fuente seleccionada no es un archivo local.');
  }

  return _videoMetadataService.read(source.uri.toFilePath());
}

class FPSVideoApp extends StatelessWidget {
  const FPSVideoApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'FPSvideo',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        brightness: Brightness.dark,
        scaffoldBackgroundColor: _background,
        colorScheme: ColorScheme.fromSeed(
          seedColor: _accent,
          brightness: Brightness.dark,
          surface: _surface,
        ),
        snackBarTheme: const SnackBarThemeData(
          behavior: SnackBarBehavior.floating,
        ),
        useMaterial3: true,
      ),
      home: const GenerationHomePage(),
    );
  }
}

class GenerationHomePage extends StatefulWidget {
  const GenerationHomePage({
    super.key,
    this.pickVideo,
    this.readVideoMetadata,
    this.listWindowSources,
    this.startWindowCapture,
    this.readWindowCaptureStatus,
    this.stopWindowCapture,
    this.startGenerationPreview,
    this.stopGenerationPreview,
  });

  final Future<VideoSource?> Function()? pickVideo;
  final Future<VideoDetails?> Function(VideoSource source)? readVideoMetadata;
  final Future<List<WindowSource>> Function()? listWindowSources;
  final Future<WindowCaptureMetrics> Function(int windowId)? startWindowCapture;
  final Future<WindowCaptureMetrics> Function()? readWindowCaptureStatus;
  final Future<void> Function()? stopWindowCapture;
  final Future<WindowCaptureMetrics> Function(
    FrameGenerationPreset preset,
  )?
  startGenerationPreview;
  final Future<WindowCaptureMetrics> Function()? stopGenerationPreview;

  @override
  State<GenerationHomePage> createState() => _GenerationHomePageState();
}

class _GenerationHomePageState extends State<GenerationHomePage> {
  VideoSource? _selectedFile;
  VideoDetails? _videoDetails;
  String? _metadataError;
  var _isReadingMetadata = false;
  var _metadataRequestId = 0;
  WindowSource? _selectedWindow;
  String? _windowSourceError;
  var _isLoadingWindowSources = false;
  WindowCaptureMetrics? _captureMetrics;
  List<FpsTrendPoint> _captureTrendPoints = const [];
  String? _captureError;
  var _isStartingCapture = false;
  var _isTogglingGenerationPreview = false;
  var _generationPreset = FrameGenerationPreset.balanced;
  var _isRefreshingCaptureStatus = false;
  var _captureSessionGeneration = 0;
  Timer? _captureStatusTimer;
  final _windowSourceService = WindowSourceService();

  @override
  void dispose() {
    _captureSessionGeneration++;
    _captureStatusTimer?.cancel();
    if (_captureMetrics?.running == true) {
      unawaited(_stopCaptureOnDispose());
    }
    super.dispose();
  }

  Future<void> _stopCaptureOnDispose() async {
    try {
      await (widget.stopWindowCapture ?? _windowSourceService.stopCapture)();
    } on PlatformException catch (error) {
      debugPrint('No se pudo detener la captura al cerrar: ${error.message}');
    } on MissingPluginException catch (error) {
      debugPrint('El servicio de captura no está disponible al cerrar: $error');
    }
  }

  Future<void> _selectVideo() async {
    VideoSource? file;
    try {
      file = await (widget.pickVideo ?? _pickLocalVideo)();
    } on PlatformException catch (error) {
      if (!mounted) {
        return;
      }

      ScaffoldMessenger.of(context)
        ..hideCurrentSnackBar()
        ..showSnackBar(
          SnackBar(
            content: Text(
              'No se pudo abrir el selector de videos '
              '(${error.code}): ${error.message ?? 'error del sistema'}',
            ),
          ),
        );
      return;
    }

    if (!mounted || file == null) {
      return;
    }

    final requestId = ++_metadataRequestId;
    setState(() {
      _selectedFile = file;
      _videoDetails = null;
      _metadataError = null;
      _isReadingMetadata = true;
    });

    try {
      final details = await (widget.readVideoMetadata ?? _readVideoDetails)(
        file,
      );
      if (!mounted || requestId != _metadataRequestId) {
        return;
      }

      setState(() {
        _videoDetails = details;
        if (details == null) {
          _metadataError =
              'No se pudieron leer los datos técnicos de este video.';
        } else {
          _metadataError = null;
        }
      });
    } on PlatformException catch (error) {
      _reportMetadataError(
        requestId,
        'No se pudieron leer los datos del video (${error.code}).',
      );
    } on MissingPluginException {
      _reportMetadataError(
        requestId,
        'El lector de metadatos no está disponible en esta plataforma.',
      );
    } on ArgumentError {
      _reportMetadataError(
        requestId,
        'La ruta del video seleccionado no es válida.',
      );
    } on UnsupportedError {
      _reportMetadataError(
        requestId,
        'Solo se pueden leer metadatos de archivos de video locales.',
      );
    } finally {
      if (mounted && requestId == _metadataRequestId) {
        setState(() {
          _isReadingMetadata = false;
        });
      }
    }
  }

  void _reportMetadataError(int requestId, String message) {
    if (!mounted || requestId != _metadataRequestId) {
      return;
    }

    setState(() {
      _videoDetails = null;
      _metadataError = message;
    });
  }

  void _clearSelectedVideo() {
    _metadataRequestId++;
    setState(() {
      _selectedFile = null;
      _videoDetails = null;
      _metadataError = null;
      _isReadingMetadata = false;
    });
  }

  Future<VideoSource?> _pickLocalVideo() async {
    final file = await FilePicker.pickFile(type: FileType.video);
    if (file == null) {
      return null;
    }

    return VideoSource.fromPlatformFile(file);
  }

  Future<void> _selectWindow() async {
    setState(() {
      _isLoadingWindowSources = true;
      _windowSourceError = null;
    });

    try {
      final sources = await (widget.listWindowSources ?? _listWindowSources)();
      if (!mounted) {
        return;
      }

      if (sources.isEmpty) {
        setState(() {
          _windowSourceError =
              'No se encontraron ventanas abiertas que se puedan seleccionar.';
        });
        return;
      }

      final selected = await showDialog<WindowSource>(
        context: context,
        builder: (dialogContext) => AlertDialog(
          title: const Text('Selecciona una ventana'),
          content: SizedBox(
            width: 520,
            height: 420,
            child: ListView.separated(
              itemCount: sources.length,
              separatorBuilder: (_, _) => const Divider(height: 1),
              itemBuilder: (context, index) {
                final source = sources[index];
                final details = [
                  source.displayName,
                  source.displayResolution,
                  source.displayRefreshRate,
                ].join(' · ');

                return ListTile(
                  title: Text(
                    source.title,
                    maxLines: 2,
                    overflow: TextOverflow.ellipsis,
                  ),
                  subtitle: Text(details),
                  onTap: () => Navigator.of(dialogContext).pop(source),
                );
              },
            ),
          ),
          actions: [
            TextButton(
              onPressed: () => Navigator.of(dialogContext).pop(),
              child: const Text('Cancelar'),
            ),
          ],
        ),
      );

      if (mounted && selected != null) {
        setState(() {
          _selectedWindow = selected;
          _windowSourceError = null;
          _captureMetrics = null;
          _captureTrendPoints = const [];
          _captureError = null;
        });
      }
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() {
          _windowSourceError =
              'No se pudieron consultar las ventanas de Windows '
              '(${error.code}).';
        });
      }
    } on MissingPluginException {
      if (mounted) {
        setState(() {
          _windowSourceError =
              'La selección de ventanas solo está disponible en Windows.';
        });
      }
    } finally {
      if (mounted) {
        setState(() {
          _isLoadingWindowSources = false;
        });
      }
    }
  }

  Future<List<WindowSource>> _listWindowSources() {
    return _windowSourceService.listWindows();
  }

  Future<void> _toggleWindowCapture() async {
    if (_captureMetrics?.running == true) {
      await _stopWindowCapture();
      return;
    }

    final selectedWindow = _selectedWindow;
    if (selectedWindow == null) {
      return;
    }

    final generation = ++_captureSessionGeneration;
    setState(() {
      _isStartingCapture = true;
      _captureError = null;
      _captureMetrics = null;
      _captureTrendPoints = const [];
    });

    try {
      final metrics =
          await (widget.startWindowCapture ??
              _windowSourceService.startCapture)(selectedWindow.id);
      if (!mounted || generation != _captureSessionGeneration) {
        if (metrics.running) {
          unawaited(_stopCaptureOnDispose());
        }
        return;
      }

      setState(() {
        _captureMetrics = metrics;
        if (metrics.running) {
          _captureTrendPoints = [
            FpsTrendPoint(
              timestamp: DateTime.now(),
              framesPerSecond: metrics.framesPerSecond,
            ),
          ];
        }
      });
      if (metrics.running) {
        _captureStatusTimer?.cancel();
        _captureStatusTimer = Timer.periodic(
          const Duration(milliseconds: 250),
          (_) => _refreshWindowCaptureStatus(),
        );
      }
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() {
          _captureError =
              'No se pudo iniciar la captura (${error.code}): '
              '${error.message ?? 'error del sistema'}';
        });
      }
    } on MissingPluginException {
      if (mounted) {
        setState(() {
          _captureError =
              'La captura de ventanas solo está disponible en Windows.';
        });
      }
    } on FormatException catch (error) {
      if (mounted) {
        setState(() {
          _captureError = error.message;
        });
      }
    } finally {
      if (mounted) {
        setState(() {
          _isStartingCapture = false;
        });
      }
    }
  }

  Future<void> _toggleGenerationPreview() async {
    final metrics = _captureMetrics;
    if (metrics?.running != true || _isTogglingGenerationPreview) {
      return;
    }

    setState(() {
      _isTogglingGenerationPreview = true;
      _captureError = null;
    });

    try {
      final updatedMetrics = metrics!.generationPreviewRunning
          ? await (widget.stopGenerationPreview ??
                _windowSourceService.stopGenerationPreview)()
          : await (widget.startGenerationPreview ??
                _windowSourceService.startGenerationPreview)(
                _generationPreset,
              );
      if (mounted) {
        setState(() {
          _captureMetrics = updatedMetrics;
          _captureError = updatedMetrics.generationError;
        });
      }
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() {
          _captureError =
              'No se pudo iniciar la generación (${error.code}): '
              '${error.message ?? 'error del sistema'}';
        });
      }
    } on MissingPluginException {
      if (mounted) {
        setState(() {
          _captureError =
              'La generación experimental solo está disponible en Windows.';
        });
      }
    } on FormatException catch (error) {
      if (mounted) {
        setState(() {
          _captureError = error.message;
        });
      }
    } finally {
      if (mounted) {
        setState(() {
          _isTogglingGenerationPreview = false;
        });
      }
    }
  }

  Future<void> _refreshWindowCaptureStatus() async {
    if (_isRefreshingCaptureStatus) {
      return;
    }

    _isRefreshingCaptureStatus = true;
    final generation = _captureSessionGeneration;
    try {
      final metrics =
          await (widget.readWindowCaptureStatus ??
              _windowSourceService.getCaptureStatus)();
      if (!mounted || generation != _captureSessionGeneration) {
        return;
      }

      setState(() {
        _captureMetrics = metrics;
        _captureError = metrics.generationError;
        _recordCaptureTrendPoint(metrics.framesPerSecond);
        if (metrics.windowClosed) {
          _captureError = 'La ventana seleccionada se cerró.';
        }
      });
      if (!metrics.running) {
        _captureStatusTimer?.cancel();
        _captureStatusTimer = null;
        await (widget.stopWindowCapture ?? _windowSourceService.stopCapture)();
      }
    } on PlatformException catch (error) {
      _captureStatusTimer?.cancel();
      _captureStatusTimer = null;
      if (mounted) {
        setState(() {
          _captureError =
              'Se perdió la conexión con la captura (${error.code}).';
        });
      }
    } on MissingPluginException {
      _captureStatusTimer?.cancel();
      _captureStatusTimer = null;
      if (mounted) {
        setState(() {
          _captureError = 'El servicio de captura dejó de estar disponible.';
        });
      }
    } on FormatException catch (error) {
      _captureStatusTimer?.cancel();
      _captureStatusTimer = null;
      if (mounted) {
        setState(() {
          _captureError = error.message;
        });
      }
    } finally {
      _isRefreshingCaptureStatus = false;
    }
  }

  void _recordCaptureTrendPoint(double framesPerSecond) {
    final now = DateTime.now();
    final cutoff = now.subtract(fpsTrendWindow);
    _captureTrendPoints = [
      for (final point in _captureTrendPoints)
        if (point.timestamp.isAfter(cutoff)) point,
      FpsTrendPoint(timestamp: now, framesPerSecond: framesPerSecond),
    ];
  }

  Future<void> _stopWindowCapture() async {
    _captureSessionGeneration++;
    _captureStatusTimer?.cancel();
    _captureStatusTimer = null;

    try {
      await (widget.stopWindowCapture ?? _windowSourceService.stopCapture)();
      if (mounted) {
        setState(() {
          _captureMetrics = null;
          _captureError = null;
        });
      }
    } on PlatformException catch (error) {
      if (mounted) {
        setState(() {
          _captureError =
              'No se pudo detener la captura (${error.code}): '
              '${error.message ?? 'error del sistema'}';
        });
      }
    } finally {
      if (mounted) {
        setState(() {
          _isStartingCapture = false;
        });
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: SafeArea(
        child: LayoutBuilder(
          builder: (context, constraints) {
            final compact = constraints.maxWidth < 760;

            return Row(
              children: [
                _Sidebar(compact: compact),
                Expanded(
                  child: _Dashboard(
                    compact: compact,
                    selectedFile: _selectedFile,
                    videoDetails: _videoDetails,
                    metadataError: _metadataError,
                    isReadingMetadata: _isReadingMetadata,
                    onSelectSource: _selectVideo,
                    onClearSource: _clearSelectedVideo,
                    selectedWindow: _selectedWindow,
                    windowSourceError: _windowSourceError,
                    isLoadingWindowSources: _isLoadingWindowSources,
                    onSelectWindow: _selectWindow,
                    captureMetrics: _captureMetrics,
                    captureTrendPoints: _captureTrendPoints,
                    captureError: _captureError,
                    isStartingCapture: _isStartingCapture,
                    onToggleCapture: _toggleWindowCapture,
                    isTogglingGenerationPreview: _isTogglingGenerationPreview,
                    onToggleGenerationPreview: _toggleGenerationPreview,
                    generationPreset: _generationPreset,
                    onGenerationPresetChanged: (preset) {
                      setState(() {
                        _generationPreset = preset;
                      });
                    },
                  ),
                ),
              ],
            );
          },
        ),
      ),
    );
  }
}

class _Sidebar extends StatelessWidget {
  const _Sidebar({required this.compact});

  final bool compact;

  @override
  Widget build(BuildContext context) {
    return Container(
      width: compact ? 68 : 224,
      decoration: const BoxDecoration(
        color: _sidebar,
        border: Border(right: BorderSide(color: _border)),
      ),
      padding: EdgeInsets.symmetric(
        horizontal: compact ? 10 : 16,
        vertical: 22,
      ),
      child: Column(
        crossAxisAlignment: compact
            ? CrossAxisAlignment.center
            : CrossAxisAlignment.start,
        children: [
          Row(
            mainAxisAlignment: compact
                ? MainAxisAlignment.center
                : MainAxisAlignment.start,
            children: [
              Container(
                width: 36,
                height: 36,
                decoration: BoxDecoration(
                  color: _accent.withValues(alpha: 0.14),
                  borderRadius: BorderRadius.circular(11),
                ),
                child: const Icon(
                  Icons.blur_on_rounded,
                  color: _accent,
                  size: 22,
                ),
              ),
              if (!compact) ...[
                const SizedBox(width: 11),
                const Text(
                  'FPSvideo',
                  style: TextStyle(
                    color: _primaryText,
                    fontSize: 17,
                    fontWeight: FontWeight.w700,
                    letterSpacing: -0.4,
                  ),
                ),
              ],
            ],
          ),
          const SizedBox(height: 42),
          if (!compact)
            const Padding(
              padding: EdgeInsets.only(left: 12, bottom: 10),
              child: Text(
                'ESPACIO DE TRABAJO',
                style: TextStyle(
                  color: _mutedText,
                  fontSize: 9,
                  fontWeight: FontWeight.w700,
                  letterSpacing: 1.1,
                ),
              ),
            ),
          _NavigationItem(compact: compact),
          const Spacer(),
          if (!compact)
            Container(
              padding: const EdgeInsets.all(12),
              decoration: BoxDecoration(
                color: _surface,
                borderRadius: BorderRadius.circular(12),
                border: Border.all(color: _border),
              ),
              child: const Row(
                children: [
                  Icon(Icons.science_outlined, size: 17, color: _accent),
                  SizedBox(width: 9),
                  Expanded(
                    child: Text(
                      'Prototipo inicial',
                      style: TextStyle(color: _mutedText, fontSize: 11),
                    ),
                  ),
                ],
              ),
            ),
        ],
      ),
    );
  }
}

class _NavigationItem extends StatelessWidget {
  const _NavigationItem({required this.compact});

  final bool compact;

  @override
  Widget build(BuildContext context) {
    return Tooltip(
      message: 'Generación de fotogramas',
      child: Container(
        height: 42,
        decoration: BoxDecoration(
          color: _accent.withValues(alpha: 0.12),
          borderRadius: BorderRadius.circular(10),
        ),
        padding: EdgeInsets.symmetric(horizontal: compact ? 0 : 12),
        child: Row(
          mainAxisAlignment: compact
              ? MainAxisAlignment.center
              : MainAxisAlignment.start,
          children: [
            const Icon(Icons.auto_awesome, color: _accent, size: 19),
            if (!compact) ...[
              const SizedBox(width: 11),
              const Expanded(
                child: Text(
                  'Generación',
                  style: TextStyle(
                    color: _primaryText,
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                  ),
                ),
              ),
            ],
          ],
        ),
      ),
    );
  }
}

class _Dashboard extends StatelessWidget {
  const _Dashboard({
    required this.compact,
    required this.selectedFile,
    required this.videoDetails,
    required this.metadataError,
    required this.isReadingMetadata,
    required this.onSelectSource,
    required this.onClearSource,
    required this.selectedWindow,
    required this.windowSourceError,
    required this.isLoadingWindowSources,
    required this.onSelectWindow,
    required this.captureMetrics,
    required this.captureTrendPoints,
    required this.captureError,
    required this.isStartingCapture,
    required this.onToggleCapture,
    required this.isTogglingGenerationPreview,
    required this.onToggleGenerationPreview,
    required this.generationPreset,
    required this.onGenerationPresetChanged,
  });

  final bool compact;
  final VideoSource? selectedFile;
  final VideoDetails? videoDetails;
  final String? metadataError;
  final bool isReadingMetadata;
  final VoidCallback onSelectSource;
  final VoidCallback onClearSource;
  final WindowSource? selectedWindow;
  final String? windowSourceError;
  final bool isLoadingWindowSources;
  final VoidCallback onSelectWindow;
  final WindowCaptureMetrics? captureMetrics;
  final List<FpsTrendPoint> captureTrendPoints;
  final String? captureError;
  final bool isStartingCapture;
  final VoidCallback onToggleCapture;
  final bool isTogglingGenerationPreview;
  final VoidCallback onToggleGenerationPreview;
  final FrameGenerationPreset generationPreset;
  final ValueChanged<FrameGenerationPreset> onGenerationPresetChanged;

  @override
  Widget build(BuildContext context) {
    final horizontalPadding = compact ? 20.0 : 42.0;

    return SingleChildScrollView(
      padding: EdgeInsets.fromLTRB(
        horizontalPadding,
        34,
        horizontalPadding,
        28,
      ),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 980),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              _PageHeader(compact: compact),
              const SizedBox(height: 30),
              _SourceCard(
                compact: compact,
                selectedFile: selectedFile,
                videoDetails: videoDetails,
                metadataError: metadataError,
                isReadingMetadata: isReadingMetadata,
                onSelectSource: onSelectSource,
                onClearSource: onClearSource,
              ),
              const SizedBox(height: 16),
              _WindowSourceCard(
                selectedWindow: selectedWindow,
                errorMessage: windowSourceError,
                isLoading: isLoadingWindowSources,
                onSelectWindow: onSelectWindow,
                captureMetrics: captureMetrics,
                captureError: captureError,
                isStartingCapture: isStartingCapture,
                onToggleCapture: onToggleCapture,
                isTogglingGenerationPreview: isTogglingGenerationPreview,
                onToggleGenerationPreview: onToggleGenerationPreview,
                generationPreset: generationPreset,
                onGenerationPresetChanged: onGenerationPresetChanged,
              ),
              const SizedBox(height: 16),
              _MetricsRow(
                frameRate: videoDetails?.frameRate,
                captureMetrics: captureMetrics,
                captureTrendPoints: captureTrendPoints,
              ),
              const SizedBox(height: 16),
              const _InfoCard(),
            ],
          ),
        ),
      ),
    );
  }
}

class _PageHeader extends StatelessWidget {
  const _PageHeader({required this.compact});

  final bool compact;

  @override
  Widget build(BuildContext context) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        if (compact)
          const Text(
            'Generación de fotogramas',
            style: TextStyle(
              color: _primaryText,
              fontSize: 20,
              fontWeight: FontWeight.w700,
              letterSpacing: -0.5,
            ),
          )
        else
          Row(
            children: [
              const Expanded(
                child: Text(
                  'Generación de fotogramas',
                  style: TextStyle(
                    color: _primaryText,
                    fontSize: 24,
                    fontWeight: FontWeight.w700,
                    letterSpacing: -0.7,
                  ),
                ),
              ),
              _DevelopmentBadge(),
            ],
          ),
        if (compact) ...[const SizedBox(height: 10), const _DevelopmentBadge()],
        const SizedBox(height: 8),
        Text(
          compact ? 'Crea fotogramas intermedios para suavizar el movimiento.' : 'Crea fotogramas intermedios para conseguir un movimiento más fluido.',
          style: const TextStyle(color: _mutedText, fontSize: 13),
        ),
      ],
    );
  }
}

class _DevelopmentBadge extends StatelessWidget {
  const _DevelopmentBadge();

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
      decoration: BoxDecoration(
        color: _accent.withValues(alpha: 0.12),
        borderRadius: BorderRadius.circular(20),
      ),
      child: const Text(
        'EN DESARROLLO',
        style: TextStyle(
          color: _accent,
          fontSize: 9,
          fontWeight: FontWeight.w700,
          letterSpacing: 0.5,
        ),
      ),
    );
  }
}

class _SourceCard extends StatelessWidget {
  const _SourceCard({
    required this.compact,
    required this.selectedFile,
    required this.videoDetails,
    required this.metadataError,
    required this.isReadingMetadata,
    required this.onSelectSource,
    required this.onClearSource,
  });

  final bool compact;
  final VideoSource? selectedFile;
  final VideoDetails? videoDetails;
  final String? metadataError;
  final bool isReadingMetadata;
  final VoidCallback onSelectSource;
  final VoidCallback onClearSource;

  @override
  Widget build(BuildContext context) {
    final selectedFile = this.selectedFile;
    final sizeBytes = selectedFile?.sizeBytes;

    return Container(
      width: double.infinity,
      padding: EdgeInsets.all(compact ? 14 : 16),
      decoration: BoxDecoration(
        color: _surface,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(14),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Container(
            width: 36,
            height: 36,
            decoration: BoxDecoration(
              color: _accent.withValues(alpha: 0.1),
              borderRadius: BorderRadius.circular(10),
            ),
            child: const Icon(
              Icons.video_library_outlined,
              color: _accent,
              size: 19,
            ),
          ),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Row(
                  children: [
                    const Expanded(
                      child: Text(
                        'ARCHIVO LOCAL · OPCIONAL',
                        style: TextStyle(
                          color: _mutedText,
                          fontSize: 9,
                          fontWeight: FontWeight.w700,
                          letterSpacing: 0.65,
                        ),
                      ),
                    ),
                    Column(
                      crossAxisAlignment: CrossAxisAlignment.end,
                      children: [
                        Tooltip(
                          message: selectedFile == null
                              ? 'Seleccionar video local'
                              : 'Cambiar video',
                          child: TextButton.icon(
                            onPressed: onSelectSource,
                            icon: Icon(
                              selectedFile == null
                                  ? Icons.add_rounded
                                  : Icons.swap_horiz_rounded,
                              size: 16,
                            ),
                            label: Text(
                              selectedFile == null ? 'Añadir' : 'Cambiar',
                            ),
                            style: TextButton.styleFrom(
                              foregroundColor: _mutedText,
                              visualDensity: VisualDensity.compact,
                              padding: const EdgeInsets.symmetric(
                                horizontal: 8,
                              ),
                              tapTargetSize: MaterialTapTargetSize.shrinkWrap,
                            ),
                          ),
                        ),
                        if (selectedFile != null)
                          Tooltip(
                            message: 'Quitar video seleccionado',
                            child: TextButton.icon(
                              onPressed: onClearSource,
                              icon: const Icon(Icons.close_rounded, size: 15),
                              label: const Text('Limpiar'),
                              style: TextButton.styleFrom(
                                foregroundColor: _mutedText,
                                visualDensity: VisualDensity.compact,
                                padding: const EdgeInsets.symmetric(
                                  horizontal: 8,
                                ),
                                tapTargetSize: MaterialTapTargetSize.shrinkWrap,
                              ),
                            ),
                          ),
                      ],
                    ),
                  ],
                ),
                Text(
                  selectedFile?.name ?? 'Sin archivo seleccionado',
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(
                    color: _primaryText,
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                const SizedBox(height: 3),
                if (selectedFile == null)
                  const Text(
                    'Consulta metadatos; no inicia la captura ni la reproducción.',
                    maxLines: 2,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(color: _mutedText, fontSize: 10),
                  )
                else
                  Text(
                    '${sizeBytes == null ? 'Tamaño no disponible' : _formatFileSize(sizeBytes)} · '
                    'Los metadatos no alimentan la captura de ventanas.',
                    maxLines: 2,
                    overflow: TextOverflow.ellipsis,
                    style: const TextStyle(color: _mutedText, fontSize: 10),
                  ),
                if (isReadingMetadata) ...[
                  const SizedBox(height: 7),
                  const Row(
                    children: [
                      SizedBox(
                        width: 12,
                        height: 12,
                        child: CircularProgressIndicator(strokeWidth: 2),
                      ),
                      SizedBox(width: 8),
                      Text(
                        'Leyendo metadatos…',
                        style: TextStyle(color: _mutedText, fontSize: 10),
                      ),
                    ],
                  ),
                ] else if (metadataError != null) ...[
                  const SizedBox(height: 6),
                  Text(
                    metadataError!,
                    style: const TextStyle(
                      color: Color(0xFFFF9A9A),
                      fontSize: 10,
                    ),
                  ),
                ] else if (videoDetails != null) ...[
                  const SizedBox(height: 5),
                  Text(
                    [
                      videoDetails!.width != null &&
                              videoDetails!.height != null
                          ? '${videoDetails!.width} × ${videoDetails!.height}'
                          : 'Resolución no disponible',
                      _formatDuration(videoDetails!.duration),
                      videoDetails!.frameRate != null
                          ? '${_formatFrameRate(videoDetails!.frameRate!)} FPS'
                          : 'FPS no disponible',
                    ].join(' · '),
                    style: const TextStyle(color: _mutedText, fontSize: 10),
                  ),
                  if (videoDetails!.warning != null) ...[
                    const SizedBox(height: 5),
                    Text(
                      videoDetails!.warning!,
                      style: const TextStyle(
                        color: Color(0xFFFFC979),
                        fontSize: 10,
                      ),
                    ),
                  ],
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _WindowSourceCard extends StatelessWidget {
  const _WindowSourceCard({
    required this.selectedWindow,
    required this.errorMessage,
    required this.isLoading,
    required this.onSelectWindow,
    required this.captureMetrics,
    required this.captureError,
    required this.isStartingCapture,
    required this.onToggleCapture,
    required this.isTogglingGenerationPreview,
    required this.onToggleGenerationPreview,
    required this.generationPreset,
    required this.onGenerationPresetChanged,
  });

  final WindowSource? selectedWindow;
  final String? errorMessage;
  final bool isLoading;
  final VoidCallback onSelectWindow;
  final WindowCaptureMetrics? captureMetrics;
  final String? captureError;
  final bool isStartingCapture;
  final VoidCallback onToggleCapture;
  final bool isTogglingGenerationPreview;
  final VoidCallback onToggleGenerationPreview;
  final FrameGenerationPreset generationPreset;
  final ValueChanged<FrameGenerationPreset> onGenerationPresetChanged;

  @override
  Widget build(BuildContext context) {
    final selectedWindow = this.selectedWindow;

    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(20),
      decoration: BoxDecoration(
        color: _surface,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(16),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          const Row(
            children: [
              Icon(Icons.desktop_windows_outlined, color: _mutedText, size: 17),
              SizedBox(width: 9),
              Expanded(
                child: Text(
                  'FUENTE DE VENTANA (PRUEBA)',
                  style: TextStyle(
                    color: _mutedText,
                    fontSize: 10,
                    fontWeight: FontWeight.w700,
                    letterSpacing: 0.9,
                  ),
                ),
              ),
            ],
          ),
          const SizedBox(height: 14),
          Text(
            selectedWindow?.title ?? 'Aún no hay una ventana seleccionada',
            maxLines: 2,
            overflow: TextOverflow.ellipsis,
            style: const TextStyle(
              color: _primaryText,
              fontSize: 13,
              fontWeight: FontWeight.w600,
            ),
          ),
          const SizedBox(height: 6),
          Text(
            selectedWindow == null
                ? 'Se consultará el monitor donde está la ventana para conocer su resolución y frecuencia actuales.'
                : [
                    selectedWindow.displayName,
                    selectedWindow.displayResolution,
                    selectedWindow.displayRefreshRate,
                  ].join(' · '),
            style: const TextStyle(color: _mutedText, fontSize: 11),
          ),
          if (errorMessage != null) ...[
            const SizedBox(height: 10),
            Text(
              errorMessage!,
              style: const TextStyle(color: Color(0xFFFF9A9A), fontSize: 11),
            ),
          ],
          if (captureMetrics != null) ...[
            const SizedBox(height: 12),
            Text(
              captureMetrics!.running
                  ? 'Captura activa · ${captureMetrics!.displayResolution}'
                  : captureMetrics!.windowClosed
                  ? 'Captura finalizada'
                  : 'Captura detenida',
              style: const TextStyle(color: _accent, fontSize: 11),
            ),
          ],
          if (captureMetrics?.running == true) ...[
            const SizedBox(height: 12),
            Text(
              'Copias GPU enviadas: '
              '${captureMetrics!.gpuFramesQueued}'
              '${captureMetrics!.gpuFramePairReady ? ' · par consecutivo listo' : ''}',
              style: const TextStyle(color: _mutedText, fontSize: 10),
            ),
            const SizedBox(height: 6),
            Text(
              'Comparaciones temporales GPU: '
              '${captureMetrics!.gpuComparisons}',
              style: const TextStyle(color: _mutedText, fontSize: 10),
            ),
            const SizedBox(height: 6),
            Text(
              'Estimaciones de movimiento GPU: '
              '${captureMetrics!.gpuMotionEstimates}'
              '${captureMetrics!.gpuMotionFieldReady ? ' · campo listo' : ''}',
              style: const TextStyle(color: _mutedText, fontSize: 10),
            ),
            const SizedBox(height: 6),
            if (captureMetrics!.gpuTimingSamples > 0)
              Text(
                'GPU (última muestra): copia '
                '${captureMetrics!.gpuCopyMs.toStringAsFixed(2)} ms · '
                'diferencia '
                '${captureMetrics!.gpuDifferenceMs.toStringAsFixed(2)} ms · '
                'movimiento '
                '${captureMetrics!.gpuMotionMs.toStringAsFixed(2)} ms',
                style: const TextStyle(color: _mutedText, fontSize: 10),
              )
            else if (captureMetrics!.gpuTimingError == null)
              const Text(
                'Midiendo los tiempos reales de GPU…',
                style: TextStyle(color: _mutedText, fontSize: 10),
              ),
            if (captureMetrics!.captureCpuSamples > 0) ...[
              const SizedBox(height: 6),
              Text(
                'CPU (último callback por fotograma): '
                '${captureMetrics!.captureCpuMs.toStringAsFixed(2)} ms',
                style: const TextStyle(color: _mutedText, fontSize: 10),
              ),
            ],
            if (captureMetrics!.generationPreviewRunning) ...[
              const SizedBox(height: 6),
              Text(
                'Intermedios generados: '
                '${captureMetrics!.generatedFrames} · llamadas Present exitosas: '
                '${captureMetrics!.presentedFrames}',
                style: const TextStyle(color: _mutedText, fontSize: 10),
              ),
              const SizedBox(height: 4),
              Text(
                'Salida: ${captureMetrics!.generationRefreshRateHz} Hz · '
                'pares descartados: '
                '${captureMetrics!.generationDroppedSnapshots}',
                style: const TextStyle(color: _mutedText, fontSize: 10),
              ),
              const SizedBox(height: 4),
              if (captureMetrics!.generationPacingSamples > 0) ...[
                Text(
                  'Cadencia DXGI (5 s): p50 '
                  '${captureMetrics!.generationPacingP50JitterMs.toStringAsFixed(2)} ms · '
                  'p95 '
                  '${captureMetrics!.generationPacingP95JitterMs.toStringAsFixed(2)} ms · '
                  'máx. '
                  '${captureMetrics!.generationPacingMaxJitterMs.toStringAsFixed(2)} ms',
                  style: const TextStyle(color: _mutedText, fontSize: 10),
                ),
                const SizedBox(height: 4),
                Text(
                  'Desfase medio: '
                  '${captureMetrics!.generationPacingJitterMs.toStringAsFixed(2)} ms · '
                  'intervalos >1 refresco: '
                  '${captureMetrics!.generationPacingMultiRefreshPercent.toStringAsFixed(1)}% '
                  '(${captureMetrics!.generationPacingSamples} muestras)',
                  style: const TextStyle(color: _mutedText, fontSize: 10),
                ),
              ] else
                Text(
                  captureMetrics!.presentedFrames >= 24
                      ? 'DXGI no proporcionó muestras de cadencia.'
                      : 'Midiendo la cadencia de presentación DXGI…',
                  style: const TextStyle(color: _mutedText, fontSize: 10),
                ),
              const SizedBox(height: 6),
              Text(
                'CPU de preparación de salida (última muestra): '
                '${captureMetrics!.generationCpuMs.toStringAsFixed(2)} ms',
                style: const TextStyle(color: _mutedText, fontSize: 10),
              ),
            ],
          ],
          if (captureMetrics?.gpuTimingError case final gpuTimingError?)
            if (gpuTimingError.isNotEmpty) ...[
              const SizedBox(height: 8),
              Text(
                gpuTimingError,
                style: const TextStyle(color: Color(0xFFFFC979), fontSize: 10),
              ),
            ],
          if (captureMetrics?.gpuPipelineError case final gpuPipelineError?)
            if (gpuPipelineError.isNotEmpty) ...[
              const SizedBox(height: 8),
              Text(
                gpuPipelineError,
                style: const TextStyle(color: Color(0xFFFFC979), fontSize: 10),
              ),
            ],
          if (captureMetrics?.generationError case final generationError?)
            if (generationError.isNotEmpty) ...[
              const SizedBox(height: 8),
              Text(
                generationError,
                style: const TextStyle(color: Color(0xFFFFC979), fontSize: 10),
              ),
            ],
          if (captureError != null) ...[
            const SizedBox(height: 10),
            Text(
              captureError!,
              style: const TextStyle(color: Color(0xFFFF9A9A), fontSize: 11),
            ),
          ],
          if (captureMetrics?.running == true &&
              !captureMetrics!.generationPreviewRunning) ...[
            const SizedBox(height: 12),
            DropdownButtonFormField<FrameGenerationPreset>(
              initialValue: generationPreset,
              decoration: const InputDecoration(
                labelText: 'Perfil de generación',
                isDense: true,
                border: OutlineInputBorder(),
              ),
              items: FrameGenerationPreset.values
                  .map(
                    (preset) => DropdownMenuItem(
                      value: preset,
                      child: Text(preset.label),
                    ),
                  )
                  .toList(growable: false),
              onChanged: isTogglingGenerationPreview
                  ? null
                  : (preset) {
                      if (preset != null) {
                        onGenerationPresetChanged(preset);
                      }
                    },
            ),
            const SizedBox(height: 6),
            const Text(
              'La cadencia se adapta al refresco del monitor y al tiempo real '
              'entre fotogramas capturados.',
              style: TextStyle(color: _mutedText, fontSize: 10, height: 1.4),
            ),
          ],
          const SizedBox(height: 14),
          Wrap(
            spacing: 10,
            runSpacing: 10,
            children: [
              OutlinedButton.icon(
                onPressed: isLoading || captureMetrics?.running == true
                    ? null
                    : onSelectWindow,
                icon: isLoading
                    ? const SizedBox(
                        width: 16,
                        height: 16,
                        child: CircularProgressIndicator(strokeWidth: 2),
                      )
                    : const Icon(Icons.desktop_windows_rounded, size: 17),
                label: Text(
                  isLoading
                      ? 'Buscando ventanas…'
                      : selectedWindow == null
                      ? 'Seleccionar ventana'
                      : 'Cambiar ventana',
                ),
                style: OutlinedButton.styleFrom(
                  foregroundColor: _primaryText,
                  side: const BorderSide(color: _border),
                  padding: const EdgeInsets.symmetric(
                    horizontal: 14,
                    vertical: 12,
                  ),
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(9),
                  ),
                ),
              ),
              FilledButton.icon(
                onPressed: selectedWindow == null || isStartingCapture
                    ? null
                    : onToggleCapture,
                icon: isStartingCapture
                    ? const SizedBox(
                        width: 16,
                        height: 16,
                        child: CircularProgressIndicator(strokeWidth: 2),
                      )
                    : Icon(
                        captureMetrics?.running == true
                            ? Icons.stop_rounded
                            : Icons.play_arrow_rounded,
                        size: 18,
                      ),
                label: Text(
                  isStartingCapture
                      ? 'Iniciando…'
                      : captureMetrics?.running == true
                      ? 'Detener captura'
                      : 'Iniciar captura',
                ),
              ),
              if (captureMetrics?.running == true)
                OutlinedButton.icon(
                  onPressed: isTogglingGenerationPreview
                      ? null
                      : onToggleGenerationPreview,
                  icon: isTogglingGenerationPreview
                      ? const SizedBox(
                          width: 16,
                          height: 16,
                          child: CircularProgressIndicator(strokeWidth: 2),
                        )
                      : Icon(
                          captureMetrics!.generationPreviewRunning
                              ? Icons.stop_rounded
                              : Icons.auto_awesome_rounded,
                          size: 17,
                        ),
                  label: Text(
                    isTogglingGenerationPreview
                        ? 'Preparando…'
                        : captureMetrics!.generationPreviewRunning
                        ? 'Detener generación'
                        : 'Probar generación',
                  ),
                ),
            ],
          ),
          const SizedBox(height: 10),
          Text(
            captureMetrics?.generationPreviewRunning == true
                ? 'Perfil ${generationPreset.label}: ${generationPreset.motionDescription}. Los FPS de salida cuentan llamadas Present exitosas, no fotogramas únicos confirmados en pantalla.'
                : 'Los datos del monitor corresponden al momento de selección. Los fotogramas capturados se mantienen en GPU; la generación experimental aún no se ha iniciado.',
            style: TextStyle(color: _mutedText, fontSize: 10, height: 1.4),
          ),
        ],
      ),
    );
  }
}

class _MetricsRow extends StatelessWidget {
  const _MetricsRow({
    required this.frameRate,
    required this.captureMetrics,
    required this.captureTrendPoints,
  });

  final double? frameRate;
  final WindowCaptureMetrics? captureMetrics;
  final List<FpsTrendPoint> captureTrendPoints;

  @override
  Widget build(BuildContext context) {
    return LayoutBuilder(
      builder: (context, constraints) {
        final columns = constraints.maxWidth < 520 ? 1 : 3;
        final cardWidth = columns == 1
            ? constraints.maxWidth
            : (constraints.maxWidth - 24) / columns;

        return Wrap(
          spacing: 12,
          runSpacing: 12,
          children: [
            _MetricCard(
              label: captureMetrics?.running == true
                  ? 'FPS CAPTURADOS'
                  : 'FPS DE ENTRADA',
              value: captureMetrics?.running == true
                  ? '${_formatFrameRate(captureMetrics!.framesPerSecond)} FPS'
                  : frameRate == null
                  ? '—'
                  : '${_formatFrameRate(frameRate!)} FPS',
            ),
            _MetricCard(
              label: 'FPS DE SALIDA',
              value: captureMetrics?.generationPreviewRunning == true
                  ? '${_formatFrameRate(captureMetrics!.generationFramesPerSecond)} FPS'
                  : '—',
            ),
            FpsTrendChart(points: captureTrendPoints),
          ].map((card) => SizedBox(width: cardWidth, height: 112, child: card)).toList(),
        );
      },
    );
  }
}

class _MetricCard extends StatelessWidget {
  const _MetricCard({required this.label, required this.value});

  final String label;
  final String value;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: _surface,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(13),
      ),
      child: Column(
        mainAxisAlignment: MainAxisAlignment.spaceBetween,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            label,
            style: const TextStyle(
              color: _mutedText,
              fontSize: 9,
              fontWeight: FontWeight.w700,
              letterSpacing: 0.55,
            ),
          ),
          const SizedBox(height: 11),
          Text(
            value,
            style: const TextStyle(
              color: _primaryText,
              fontSize: 20,
              fontWeight: FontWeight.w600,
            ),
          ),
        ],
      ),
    );
  }
}

class _InfoCard extends StatelessWidget {
  const _InfoCard();

  @override
  Widget build(BuildContext context) {
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(17),
      decoration: BoxDecoration(
        color: _accent.withValues(alpha: 0.055),
        border: Border.all(color: _accent.withValues(alpha: 0.16)),
        borderRadius: BorderRadius.circular(13),
      ),
      child: const Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Icon(Icons.lightbulb_outline_rounded, color: _accent, size: 18),
          SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  '¿Qué es la generación de fotogramas?',
                  style: TextStyle(
                    color: _primaryText,
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                SizedBox(height: 5),
                Text(
                  'La prueba experimental estima movimiento por bloques y '
                  'sintetiza un fotograma intermedio en GPU. Puede generar '
                  'artefactos; no es una integración de FSR ni DLSS.',
                  style: TextStyle(
                    color: _mutedText,
                    fontSize: 11,
                    height: 1.5,
                  ),
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}
