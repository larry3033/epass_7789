import 'dart:typed_data';

import 'package:image/image.dart' as img;

/// 屏幕尺寸（NV3007 142x428 竖条屏）。
const int kScreenW = 142;
const int kScreenH = 428;

/// friend.raw 固定字节数 = 142*428*2。
const int kRawSize = 121552;

/// 从文件字节解码图像（解码失败返回 null）。
img.Image? decodeImage(Uint8List bytes) => img.decodeImage(bytes);

/// 居中裁剪（cover）+ 缩放到 142x428。屏幕是竖条，会裁掉大量左右内容。
/// [mode] == true 时用 cover（保持比例居中裁剪），false 时直接拉伸。
img.Image fitScreen(img.Image src, {bool cover = true}) {
  if (cover) {
    final sAspect = src.width / src.height;
    final tAspect = kScreenW / kScreenH;
    int cropW = src.width;
    int cropH = src.height;
    if (sAspect > tAspect) {
      cropW = (src.height * tAspect).round();
      if (cropW > src.width) cropW = src.width;
    } else {
      cropH = (src.width / tAspect).round();
      if (cropH > src.height) cropH = src.height;
    }
    final x = ((src.width - cropW) / 2).round();
    final y = ((src.height - cropH) / 2).round();
    final cropped = img.copyCrop(src, x: x, y: y, width: cropW, height: cropH);
    return img.copyResize(
      cropped,
      width: kScreenW,
      height: kScreenH,
      interpolation: img.Interpolation.cubic,
    );
  }
  return img.copyResize(
    src,
    width: kScreenW,
    height: kScreenH,
    interpolation: img.Interpolation.cubic,
  );
}

/// 编码为 baseline JPEG（esp_new_jpeg 不支持 progressive）。
Uint8List encodeJpeg(img.Image image, {int quality = 80}) =>
    img.encodeJpg(image, quality: quality);

/// 打包固件使用的 RIFF/AVI MJPEG 容器。
/// 固件从 avih.dwMicroSecPerFrame 读取帧率，并扫描 movi 中的 00dc 帧。
Uint8List buildMjpegContainer(List<Uint8List> jpegFrames, {int fps = 24}) {
  if (jpegFrames.isEmpty || jpegFrames.length > 65535) {
    throw ArgumentError('动画帧数必须在 1..65535 之间');
  }
  if (fps < 1 || fps > 60) throw ArgumentError('帧率必须在 1..60 之间');

  final chunks = <Uint8List>[];
  final offsets = <int>[];
  var moviPayloadSize = 4;
  for (final frame in jpegFrames) {
    if (frame.length > 64 * 1024) {
      throw ArgumentError('单帧 JPEG 超过固件限制 64KB');
    }
    offsets.add(moviPayloadSize);
    final b = BytesBuilder(copy: false)
      ..add(_fourcc('00dc'))
      ..add(_u32(frame.length))
      ..add(frame);
    if (frame.length.isOdd) b.addByte(0);
    final chunk = b.takeBytes();
    chunks.add(chunk);
    moviPayloadSize += chunk.length;
  }

  final usPerFrame = (1000000 / fps).round();
  final avih = ByteData(56)
    ..setUint32(0, usPerFrame, Endian.little)
    ..setUint32(12, 0x10, Endian.little)
    ..setUint32(16, jpegFrames.length, Endian.little)
    ..setUint32(24, 1, Endian.little)
    ..setUint32(28, 64 * 1024, Endian.little)
    ..setUint32(32, kScreenW, Endian.little)
    ..setUint32(36, kScreenH, Endian.little);
  final strh = ByteData(56)
    ..setUint32(0, _fourccValue('vids'), Endian.little)
    ..setUint32(4, _fourccValue('MJPG'), Endian.little)
    ..setUint32(20, 1, Endian.little)
    ..setUint32(24, fps, Endian.little)
    ..setUint32(32, jpegFrames.length, Endian.little)
    ..setUint32(48, kScreenW, Endian.little)
    ..setUint32(52, kScreenH, Endian.little);
  final strf = ByteData(40)
    ..setUint32(0, 40, Endian.little)
    ..setInt32(4, kScreenW, Endian.little)
    ..setInt32(8, kScreenH, Endian.little)
    ..setUint16(12, 1, Endian.little)
    ..setUint16(14, 24, Endian.little)
    ..setUint32(16, _fourccValue('MJPG'), Endian.little);

  final hdrl = _list('hdrl', [
    _chunk('avih', avih.buffer.asUint8List()),
    _list('strl', [
      _chunk('strh', strh.buffer.asUint8List()),
      _chunk('strf', strf.buffer.asUint8List()),
    ]),
  ]);
  final movi = BytesBuilder(copy: false)
    ..add(_fourcc('LIST'))
    ..add(_u32(moviPayloadSize))
    ..add(_fourcc('movi'));
  for (final chunk in chunks) {
    movi.add(chunk);
  }

  final index = BytesBuilder(copy: false);
  for (var i = 0; i < chunks.length; i++) {
    index
      ..add(_fourcc('00dc'))
      ..add(_u32(0x10))
      ..add(_u32(offsets[i]))
      ..add(_u32(jpegFrames[i].length));
  }
  final body = BytesBuilder(copy: false)
    ..add(_fourcc('AVI '))
    ..add(hdrl)
    ..add(movi.takeBytes())
    ..add(_chunk('idx1', index.takeBytes()));
  final riffBody = body.takeBytes();
  final riff = BytesBuilder(copy: false)
    ..add(_fourcc('RIFF'))
    ..add(_u32(riffBody.length))
    ..add(riffBody);
  return riff.takeBytes();
}

/// 单帧动画 = 1 帧的 MJPEG 容器。
Uint8List singleFrameMjpeg(Uint8List jpeg) => buildMjpegContainer([jpeg]);

/// 142x428 图像 → RGB565 小端原始字节（低字节在前），固定 121552 字节。
/// 与 scripts/img2raw565.py 字节序一致。
Uint8List encodeRgb565Le(img.Image image) {
  final data = ByteData(kRawSize);
  int off = 0;
  for (int y = 0; y < kScreenH; y++) {
    for (int x = 0; x < kScreenW; x++) {
      final p = image.getPixel(x, y);
      final r5 = (p.r.toInt() >> 3) & 0x1F;
      final g6 = (p.g.toInt() >> 2) & 0x3F;
      final b5 = (p.b.toInt() >> 3) & 0x1F;
      final val = (r5 << 11) | (g6 << 5) | b5;
      data.setUint8(off++, val & 0xFF);
      data.setUint8(off++, (val >> 8) & 0xFF);
    }
  }
  return data.buffer.asUint8List();
}

/// RGB565 小端原始字节还原为图像。数据长度必须与宽高严格匹配。
img.Image decodeRgb565Le(
  Uint8List data, {
  int width = kScreenW,
  int height = kScreenH,
}) {
  if (width < 1 || height < 1 || data.length != width * height * 2) {
    throw ArgumentError('raw 数据长度与宽高不匹配');
  }
  final out = img.Image(width: width, height: height);
  var off = 0;
  for (var y = 0; y < height; y++) {
    for (var x = 0; x < width; x++) {
      final value = data[off] | (data[off + 1] << 8);
      off += 2;
      final r5 = (value >> 11) & 0x1f;
      final g6 = (value >> 5) & 0x3f;
      final b5 = value & 0x1f;
      out.setPixelRgb(
        x,
        y,
        (r5 << 3) | (r5 >> 2),
        (g6 << 2) | (g6 >> 4),
        (b5 << 3) | (b5 >> 2),
      );
    }
  }
  return out;
}

/// 校验动画目录名（与设备端 valid_anim_name 一致）：非空、≤32 字符、
/// 无 `/` `\` 控制字符、不含 `..`。
bool isValidAnimName(String name) {
  if (name.isEmpty || name.length > 32) return false;
  if (name.contains('..')) return false;
  for (final c in name.runes) {
    if (c == 0x2F || c == 0x5C || c < 0x20) return false;
  }
  return true;
}

Uint8List _fourcc(String value) => Uint8List.fromList(value.codeUnits);

int _fourccValue(String value) {
  final b = value.codeUnits;
  return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
}

Uint8List _u32(int value) =>
    (ByteData(4)..setUint32(0, value, Endian.little)).buffer.asUint8List();

Uint8List _chunk(String id, Uint8List data) {
  final b = BytesBuilder(copy: false)
    ..add(_fourcc(id))
    ..add(_u32(data.length))
    ..add(data);
  if (data.length.isOdd) b.addByte(0);
  return b.takeBytes();
}

Uint8List _list(String type, List<Uint8List> items) {
  final b = BytesBuilder(copy: false)
    ..add(_fourcc('LIST'))
    ..add(_u32(0))
    ..add(_fourcc(type));
  for (final item in items) {
    b.add(item);
  }
  final data = b.takeBytes();
  final size = data.length - 8;
  data[4] = size & 0xff;
  data[5] = (size >> 8) & 0xff;
  data[6] = (size >> 16) & 0xff;
  data[7] = (size >> 24) & 0xff;
  return data;
}
