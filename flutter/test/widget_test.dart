// EPASS 手机同步 App 冒烟测试。

import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:image/image.dart' as img;

import 'package:epass_app/util/image_convert.dart';

void main() {
  test('单帧 AVI/MJPEG 容器格式：RIFF + AVI + movi/00dc', () {
    final jpeg = Uint8List.fromList([0xFF, 0xD8, 0xFF, 0xDA, 0x00, 0x01]);
    final container = singleFrameMjpeg(jpeg);
    expect(String.fromCharCodes(container.sublist(0, 4)), 'RIFF');
    expect(String.fromCharCodes(container.sublist(8, 12)), 'AVI ');
    expect(String.fromCharCodes(container.sublist(12, 16)), 'LIST');
    expect(String.fromCharCodes(container.sublist(20, 24)), 'hdrl');
    var movi = -1;
    for (var i = 12; i + 4 <= container.length; i++) {
      if (String.fromCharCodes(container.sublist(i, i + 4)) == 'movi') {
        movi = i;
        break;
      }
    }
    expect(movi, greaterThan(0));
    expect(String.fromCharCodes(container.sublist(movi + 4, movi + 8)), '00dc');
  });

  test('RGB565 小端字节序与字节数', () {
    // 142x428 全黑画布上设四个采样像素
    final im = img.Image(width: kScreenW, height: kScreenH);
    im.setPixelRgb(0, 0, 255, 0, 0);
    im.setPixelRgb(1, 0, 0, 0, 255);
    im.setPixelRgb(0, 1, 0, 255, 0);
    im.setPixelRgb(1, 1, 255, 255, 255);
    final raw = encodeRgb565Le(im);
    expect(raw.length, kRawSize);
    // (0,0) 纯红：r5=31 -> 0xF800，小端低字节在前
    expect(raw[0], 0x00);
    expect(raw[1], 0xF8);
    // (1,0) 纯蓝：b5=31 -> 0x001F，低字节 0x1F
    expect(raw[2], 0x1F);
    expect(raw[3], 0x00);
    // 行尾与下一行首：(0,1) 纯绿 g6=63 -> 0x07E0，低字节 0xE0 在前
    expect(raw[142 * 2], 0xE0);
    expect(raw[142 * 2 + 1], 0x07);
  });

  test('动画目录名校验', () {
    expect(isValidAnimName('动画1'), isTrue);
    expect(isValidAnimName('abc_01'), isTrue);
    expect(isValidAnimName(''), isFalse);
    expect(isValidAnimName('a' * 33), isFalse);
    expect(isValidAnimName('a/b'), isFalse);
    expect(isValidAnimName('a\\b'), isFalse);
    expect(isValidAnimName('..'), isFalse);
    expect(isValidAnimName('a..b'), isFalse);
  });
}
