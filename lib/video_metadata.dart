import 'package:ffmpeg_kit_flutter_new_min/ffprobe_kit.dart';
import 'package:ffmpeg_kit_flutter_new_min/media_information.dart';
import 'package:ffmpeg_kit_flutter_new_min/return_code.dart';
import 'package:flutter/services.dart';
import 'package:media_metadata/media_metadata.dart' as media_metadata;

typedef VideoDetailsReader = Future<VideoDetails?> Function(String path);

class VideoDetails {
  const VideoDetails({
    this.duration,
    this.width,
    this.height,
    this.frameRate,
    this.warning,
  });

  final Duration? duration;
  final int? width;
  final int? height;
  final double? frameRate;
  final String? warning;

  bool get isComplete =>
      duration != null &&
      width != null &&
      height != null &&
      frameRate != null;

  VideoDetails withWarning(String warning) => VideoDetails(
    duration: duration,
    width: width,
    height: height,
    frameRate: frameRate,
    warning: warning,
  );

  factory VideoDetails.fromFfprobe(MediaInformation information) {
    final videoStreams = information
        .getStreams()
        .where((stream) => stream.getType() == 'video');
    final videoStream = videoStreams.isEmpty ? null : videoStreams.first;

    return VideoDetails(
      duration:
          _parseDuration(information.getDuration()) ??
          _parseDuration(videoStream?.getProperty('duration')?.toString()),
      width: videoStream?.getWidth(),
      height: videoStream?.getHeight(),
      frameRate:
          _parseFrameRate(videoStream?.getAverageFrameRate()) ??
          _parseFrameRate(videoStream?.getRealFrameRate()),
    );
  }
}

class VideoMetadataService {
  VideoMetadataService({
    VideoDetailsReader? systemReader,
    VideoDetailsReader? ffprobeReader,
  }) : _systemReader = systemReader ?? _readSystemMetadata,
       _ffprobeReader = ffprobeReader ?? _readFfprobeMetadata;

  final VideoDetailsReader _systemReader;
  final VideoDetailsReader _ffprobeReader;

  Future<VideoDetails?> read(String path) async {
    final systemDetails = await _systemReader(path);
    if (systemDetails?.isComplete ?? false) {
      return systemDetails;
    }

    VideoDetails? ffprobeDetails;
    try {
      ffprobeDetails = await _ffprobeReader(path);
    } on PlatformException {
      return _incompleteDetails(systemDetails);
    } on MissingPluginException {
      return _incompleteDetails(systemDetails);
    }

    if (ffprobeDetails == null) {
      return _incompleteDetails(systemDetails);
    }

    final combinedDetails = VideoDetails(
      duration: systemDetails?.duration ?? ffprobeDetails.duration,
      width: systemDetails?.width ?? ffprobeDetails.width,
      height: systemDetails?.height ?? ffprobeDetails.height,
      frameRate: systemDetails?.frameRate ?? ffprobeDetails.frameRate,
    );

    return combinedDetails.isComplete
        ? combinedDetails
        : combinedDetails.withWarning(
            'No se pudieron completar todos los datos técnicos del video.',
          );
  }

  VideoDetails? _incompleteDetails(VideoDetails? systemDetails) {
    if (systemDetails == null) {
      return null;
    }

    return systemDetails.isComplete
        ? systemDetails
        : systemDetails.withWarning(
            'FFprobe no pudo completar la lectura de los datos técnicos.',
          );
  }
}

Future<VideoDetails?> _readSystemMetadata(String path) async {
  final metadata = await media_metadata.MediaMetadata.read(path);
  if (metadata == null) {
    return null;
  }

  return VideoDetails(
    duration: metadata.duration,
    width: metadata.videoWidth,
    height: metadata.videoHeight,
    frameRate: metadata.frameRate,
  );
}

Future<VideoDetails?> _readFfprobeMetadata(String path) async {
  final session = await FFprobeKit.getMediaInformation(path);
  if (!ReturnCode.isSuccess(await session.getReturnCode())) {
    return null;
  }

  final information = session.getMediaInformation();
  return information == null ? null : VideoDetails.fromFfprobe(information);
}

Duration? _parseDuration(String? value) {
  final seconds = double.tryParse(value ?? '');
  if (seconds == null || !seconds.isFinite || seconds < 0) {
    return null;
  }

  return Duration(
    microseconds: (seconds * Duration.microsecondsPerSecond).round(),
  );
}

double? _parseFrameRate(String? value) {
  if (value == null) {
    return null;
  }

  final parts = value.split('/');
  final frameRate = parts.length == 2
      ? _parseFraction(parts[0], parts[1])
      : double.tryParse(value);

  if (frameRate == null || !frameRate.isFinite || frameRate <= 0) {
    return null;
  }

  return frameRate;
}

double? _parseFraction(String numerator, String denominator) {
  final top = double.tryParse(numerator);
  final bottom = double.tryParse(denominator);
  if (top == null || bottom == null || bottom == 0) {
    return null;
  }

  return top / bottom;
}
