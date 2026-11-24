import 'package:file_picker/file_picker.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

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
  const GenerationHomePage({super.key, this.pickVideo});

  final Future<VideoSource?> Function()? pickVideo;

  @override
  State<GenerationHomePage> createState() => _GenerationHomePageState();
}

class _GenerationHomePageState extends State<GenerationHomePage> {
  VideoSource? _selectedFile;

  Future<void> _selectVideo() async {
    try {
      final file = await (widget.pickVideo ?? _pickLocalVideo)();

      if (!mounted || file == null) {
        return;
      }

      setState(() {
        _selectedFile = file;
      });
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
    }
  }

  Future<VideoSource?> _pickLocalVideo() async {
    final file = await FilePicker.pickFile(type: FileType.video);
    if (file == null) {
      return null;
    }

    return VideoSource.fromPlatformFile(file);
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
                    onSelectSource: _selectVideo,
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
    required this.onSelectSource,
  });

  final bool compact;
  final VideoSource? selectedFile;
  final VoidCallback onSelectSource;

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
                onSelectSource: onSelectSource,
              ),
              const SizedBox(height: 16),
              const _MetricsRow(),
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
    required this.onSelectSource,
  });

  final bool compact;
  final VideoSource? selectedFile;
  final VoidCallback onSelectSource;

  @override
  Widget build(BuildContext context) {
    final selectedFile = this.selectedFile;
    final sizeBytes = selectedFile?.sizeBytes;

    return Container(
      width: double.infinity,
      padding: EdgeInsets.all(compact ? 20 : 26),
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
              Icon(Icons.input_rounded, color: _mutedText, size: 17),
              SizedBox(width: 9),
              Text(
                'FUENTE DE VIDEO',
                style: TextStyle(
                  color: _mutedText,
                  fontSize: 10,
                  fontWeight: FontWeight.w700,
                  letterSpacing: 0.9,
                ),
              ),
            ],
          ),
          const SizedBox(height: 20),
          Container(
            width: double.infinity,
            padding: EdgeInsets.symmetric(
              horizontal: 18,
              vertical: compact ? 24 : 30,
            ),
            decoration: BoxDecoration(
              color: _background,
              borderRadius: BorderRadius.circular(12),
              border: Border.all(color: _border),
            ),
            child: Column(
              children: [
                Container(
                  width: 46,
                  height: 46,
                  decoration: BoxDecoration(
                    color: Colors.white.withValues(alpha: 0.04),
                    borderRadius: BorderRadius.circular(14),
                  ),
                  child: const Icon(
                    Icons.video_library_outlined,
                    color: _mutedText,
                    size: 23,
                  ),
                ),
                const SizedBox(height: 14),
                Text(
                  selectedFile?.name ?? 'Aún no hay una fuente seleccionada',
                  maxLines: 2,
                  overflow: TextOverflow.ellipsis,
                  textAlign: TextAlign.center,
                  style: const TextStyle(
                    color: _primaryText,
                    fontSize: 14,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                const SizedBox(height: 6),
                Text(
                  selectedFile == null
                      ? 'Selecciona un video local para preparar la prueba de generación.'
                      : '${sizeBytes == null ? 'Tamaño no disponible' : _formatFileSize(sizeBytes)} · '
                            'El motor de generación aún no está conectado.',
                  textAlign: TextAlign.center,
                  style: const TextStyle(color: _mutedText, fontSize: 11),
                ),
                const SizedBox(height: 18),
                OutlinedButton.icon(
                  onPressed: onSelectSource,
                  icon: const Icon(Icons.add_rounded, size: 18),
                  label: Text(
                    selectedFile == null
                        ? 'Seleccionar video'
                        : 'Cambiar video',
                  ),
                  style: OutlinedButton.styleFrom(
                    foregroundColor: _primaryText,
                    side: const BorderSide(color: _border),
                    padding: const EdgeInsets.symmetric(
                      horizontal: 16,
                      vertical: 13,
                    ),
                    shape: RoundedRectangleBorder(
                      borderRadius: BorderRadius.circular(9),
                    ),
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

class _MetricsRow extends StatelessWidget {
  const _MetricsRow();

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
          children: const [
            _MetricCard(label: 'FPS DE ENTRADA', value: '—'),
            _MetricCard(label: 'FPS DE SALIDA', value: '—'),
            _MetricCard(label: 'FOTOGRAMAS CREADOS', value: '—'),
          ].map((card) => SizedBox(width: cardWidth, child: card)).toList(),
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
                  'El motor analiza imágenes consecutivas y calcula fotogramas intermedios. '
                  'El procesamiento aún no está conectado en esta versión.',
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
