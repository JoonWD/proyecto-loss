import 'package:ffmpeg_kit_flutter_new_min/media_information.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:fpsvideo/video_metadata.dart';

void main() {
  test('uses system metadata without probing when it is complete', () async {
    var ffprobeCalls = 0;
    final service = VideoMetadataService(
      systemReader: (_) async => const VideoDetails(
        duration: Duration(seconds: 90),
        width: 1920,
        height: 1080,
        frameRate: 30,
      ),
      ffprobeReader: (_) async {
        ffprobeCalls++;
        return null;
      },
    );

    final details = await service.read('video.mp4');

    expect(details?.frameRate, 30);
    expect(ffprobeCalls, 0);
  });

  test('parses FFprobe stream metadata and rational frame rates', () {
    final details = VideoDetails.fromFfprobe(
      MediaInformation({
        'format': {'duration': '125.25'},
        'streams': [
          {'codec_type': 'audio'},
          {
            'codec_type': 'video',
            'width': 1920,
            'height': 1080,
            'avg_frame_rate': '30000/1001',
            'r_frame_rate': '30/1',
          },
        ],
      }),
    );

    expect(
      details.duration,
      const Duration(minutes: 2, seconds: 5, milliseconds: 250),
    );
    expect(details.width, 1920);
    expect(details.height, 1080);
    expect(details.frameRate, closeTo(29.97, 0.01));
  });

  test(
    'fills missing system fields from FFprobe and keeps existing values',
    () async {
      final service = VideoMetadataService(
        systemReader: (_) async =>
            const VideoDetails(duration: Duration(seconds: 90)),
        ffprobeReader: (_) async => const VideoDetails(
          duration: Duration(seconds: 120),
          width: 1280,
          height: 720,
          frameRate: 23.976,
        ),
      );

      final details = await service.read('video.mkv');

      expect(details?.duration, const Duration(seconds: 90));
      expect(details?.width, 1280);
      expect(details?.height, 720);
      expect(details?.frameRate, 23.976);
      expect(details?.warning, isNull);
    },
  );

  test(
    'retains partial system metadata and warns if FFprobe cannot fill it',
    () async {
      final service = VideoMetadataService(
        systemReader: (_) async =>
            const VideoDetails(duration: Duration(seconds: 90)),
        ffprobeReader: (_) async => null,
      );

      final details = await service.read('video.mkv');

      expect(details?.duration, const Duration(seconds: 90));
      expect(details?.warning, isNotNull);
    },
  );
}
