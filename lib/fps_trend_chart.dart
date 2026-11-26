import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

const fpsTrendWindow = Duration(seconds: 30);

class FpsTrendPoint {
  const FpsTrendPoint({required this.timestamp, required this.framesPerSecond});

  final DateTime timestamp;
  final double framesPerSecond;
}

class FpsTrendChart extends StatelessWidget {
  const FpsTrendChart({super.key, required this.points});

  final List<FpsTrendPoint> points;

  @override
  Widget build(BuildContext context) {
    final theme = Theme.of(context);
    final accent = theme.colorScheme.primary;

    return Container(
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: theme.colorScheme.surface,
        border: Border.all(color: const Color(0xFF262B37)),
        borderRadius: BorderRadius.circular(13),
      ),
      child: Semantics(
        label: points.isEmpty
            ? 'Tendencia de FPS sin datos de captura'
            : 'Gráfica de FPS capturados durante los últimos 30 segundos',
        child: Column(
          mainAxisAlignment: MainAxisAlignment.spaceBetween,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Row(
              children: [
                Expanded(
                  child: Text(
                    'TENDENCIA DE FPS',
                    style: theme.textTheme.labelSmall?.copyWith(
                      color: const Color(0xFF969EAD),
                      fontSize: 9,
                      fontWeight: FontWeight.w700,
                      letterSpacing: 0.55,
                    ),
                  ),
                ),
                const Text(
                  '30 s',
                  style: TextStyle(color: Color(0xFF969EAD), fontSize: 9),
                ),
              ],
            ),
            SizedBox(
              height: 54,
              width: double.infinity,
              child: points.isEmpty
                  ? Center(
                      child: Text(
                        'Inicia captura para ver la tendencia',
                        textAlign: TextAlign.center,
                        style: theme.textTheme.bodySmall?.copyWith(
                          color: const Color(0xFF969EAD),
                          fontSize: 10,
                        ),
                      ),
                    )
                  : CustomPaint(
                      painter: _FpsTrendPainter(
                        points: points,
                        color: accent,
                        gridColor: theme.colorScheme.outlineVariant,
                      ),
                    ),
            ),
          ],
        ),
      ),
    );
  }
}

class _FpsTrendPainter extends CustomPainter {
  const _FpsTrendPainter({
    required this.points,
    required this.color,
    required this.gridColor,
  });

  final List<FpsTrendPoint> points;
  final Color color;
  final Color gridColor;

  @override
  void paint(Canvas canvas, Size size) {
    if (size.isEmpty) {
      return;
    }

    final gridPaint = Paint()
      ..color = gridColor.withValues(alpha: 0.35)
      ..strokeWidth = 1;
    for (var index = 1; index < 4; index++) {
      final y = size.height * index / 4;
      canvas.drawLine(Offset(0, y), Offset(size.width, y), gridPaint);
    }

    final peak = points.fold<double>(
      0,
      (maximum, point) => math.max(maximum, point.framesPerSecond),
    );
    final scale = peak > 0 ? peak * 1.1 : 1;
    final firstTime = points.first.timestamp;
    final lastTime = points.last.timestamp;
    final timeSpan = lastTime.difference(firstTime).inMicroseconds;
    final line = Path();

    for (var index = 0; index < points.length; index++) {
      final point = points[index];
      final x = points.length == 1
          ? size.width
          : timeSpan > 0
          ? size.width *
                point.timestamp.difference(firstTime).inMicroseconds /
                timeSpan
          : size.width * index / (points.length - 1);
      final y =
          size.height * (1 - point.framesPerSecond.clamp(0, scale) / scale);
      final position = Offset(x, y);
      if (index == 0) {
        line.moveTo(position.dx, position.dy);
      } else {
        line.lineTo(position.dx, position.dy);
      }
    }

    final strokePaint = Paint()
      ..color = color
      ..strokeWidth = 2
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..style = PaintingStyle.stroke
      ..isAntiAlias = true;

    if (points.length == 1) {
      final point = points.single;
      final y =
          size.height * (1 - point.framesPerSecond.clamp(0, scale) / scale);
      canvas.drawCircle(Offset(size.width, y), 3, Paint()..color = color);
      return;
    }

    final first = line.getBounds().topLeft;
    final last = line.getBounds().topRight;
    final area = Path.from(line)
      ..lineTo(last.dx, size.height)
      ..lineTo(first.dx, size.height)
      ..close();
    canvas.drawPath(area, Paint()..color = color.withValues(alpha: 0.1));
    canvas.drawPath(line, strokePaint);
  }

  @override
  bool shouldRepaint(covariant _FpsTrendPainter oldDelegate) =>
      oldDelegate.points != points ||
      oldDelegate.color != color ||
      oldDelegate.gridColor != gridColor;
}
