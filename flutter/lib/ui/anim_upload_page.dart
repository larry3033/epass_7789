import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:image/image.dart' as img;
import 'package:image_picker/image_picker.dart';

import '../api/epass_client.dart';
import '../util/image_convert.dart';

/// 上传动画：选图（单张=单帧动画，多张=多帧）→ 缩放裁切 142x428 →
/// baseline JPEG → MJPEG 容器 → POST /api/anim。
class AnimUploadPage extends StatefulWidget {
  final EpassClient client;

  const AnimUploadPage({super.key, required this.client});

  @override
  State<AnimUploadPage> createState() => _AnimUploadPageState();
}

class _AnimUploadPageState extends State<AnimUploadPage> {
  final _nameCtrl = TextEditingController();
  final ImagePicker _picker = ImagePicker();

  bool _intro = false;
  bool _cover = true;
  int _quality = 80;
  int _fps = 24;

  List<img.Image> _images = [];
  bool _busy = false;
  bool _uploading = false;
  String? _error;
  String? _done;

  @override
  void dispose() {
    _nameCtrl.dispose();
    super.dispose();
  }

  Future<void> _pick() async {
    setState(() {
      _busy = true;
      _error = null;
      _done = null;
    });
    try {
      final files = await _picker.pickMultiImage(imageQuality: 95, limit: 60);
      if (files.isEmpty) return;
      final converted = <img.Image>[];
      for (final f in files) {
        final bytes = await f.readAsBytes();
        final im = decodeImage(bytes);
        if (im == null) continue;
        converted.add(fitScreen(im, cover: _cover));
      }
      if (converted.isEmpty) {
        setState(() => _error = '无法解码所选图片');
        return;
      }
      setState(() => _images = converted);
    } catch (e) {
      setState(() => _error = '选图失败：$e');
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Uint8List _buildMjpeg() {
    final jpegs = _images
        .map((im) => encodeJpeg(im, quality: _quality))
        .toList(growable: false);
    return buildMjpegContainer(jpegs, fps: _fps);
  }

  Future<void> _upload() async {
    final name = _nameCtrl.text.trim();
    if (!isValidAnimName(name)) {
      setState(() => _error = '目录名不合法：1-32 字符，不能含 / \\ 控制字符或 ..');
      return;
    }
    if (_images.isEmpty) {
      setState(() => _error = '请先选择图片');
      return;
    }
    setState(() {
      _uploading = true;
      _error = null;
      _done = null;
    });
    try {
      final mjpeg = _buildMjpeg();
      final res = await widget.client.uploadAnim(
        name,
        mjpeg: mjpeg,
        intro: _intro,
        timeout: const Duration(minutes: 3),
      );
      if (!mounted) return;
      setState(() {
        _done =
            '上传成功：${res['name']}（${res['intro'] == true ? 'intro' : 'loop'}）';
        _uploading = false;
      });
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _error = '上传失败：$e';
        _uploading = false;
      });
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('上传动画')),
      body: _uploading
          ? const Center(child: CircularProgressIndicator())
          : ListView(
              padding: const EdgeInsets.all(16),
              children: [
                TextField(
                  controller: _nameCtrl,
                  decoration: const InputDecoration(
                    labelText: '动画目录名',
                    hintText: '如 我的动画',
                    helperText: '中英文均可，1-32 字符，会创建 /sd/<目录名>/',
                    border: OutlineInputBorder(),
                  ),
                ),
                const SizedBox(height: 12),
                SegmentedButton<bool>(
                  segments: const [
                    ButtonSegment(
                      value: false,
                      label: Text('loop'),
                      icon: Icon(Icons.repeat),
                    ),
                    ButtonSegment(
                      value: true,
                      label: Text('intro'),
                      icon: Icon(Icons.play_arrow),
                    ),
                  ],
                  selected: {_intro},
                  onSelectionChanged: (s) => setState(() => _intro = s.first),
                ),
                const SizedBox(height: 8),
                SwitchListTile(
                  title: const Text('居中裁切（保持比例）'),
                  subtitle: const Text('关闭则拉伸填满 142x428 竖条屏'),
                  value: _cover,
                  onChanged: (v) => setState(() => _cover = v),
                  contentPadding: EdgeInsets.zero,
                ),
                Row(
                  children: [
                    const Text('JPEG 质量'),
                    Expanded(
                      child: Slider(
                        value: _quality.toDouble(),
                        min: 40,
                        max: 95,
                        divisions: 11,
                        label: '$_quality',
                        onChanged: (v) => setState(() => _quality = v.round()),
                      ),
                    ),
                    Text('$_quality'),
                  ],
                ),
                Row(
                  children: [
                    const Text('帧率'),
                    Expanded(
                      child: Slider(
                        value: _fps.toDouble(),
                        min: 1,
                        max: 60,
                        divisions: 59,
                        label: '$_fps fps',
                        onChanged: (v) => setState(() => _fps = v.round()),
                      ),
                    ),
                    Text('$_fps fps'),
                  ],
                ),
                const SizedBox(height: 8),
                if (_error != null)
                  Card(
                    color: const Color(0x33A00000),
                    child: Padding(
                      padding: const EdgeInsets.all(12),
                      child: Text(_error!),
                    ),
                  ),
                if (_done != null)
                  Card(
                    color: const Color(0x332AAE4E),
                    child: Padding(
                      padding: const EdgeInsets.all(12),
                      child: Text(_done!),
                    ),
                  ),
                const SizedBox(height: 8),
                FilledButton.icon(
                  icon: _busy
                      ? const SizedBox(
                          width: 16,
                          height: 16,
                          child: CircularProgressIndicator(strokeWidth: 2),
                        )
                      : const Icon(Icons.add_photo_alternate),
                  label: Text(_images.isEmpty ? '选择图片（可多选）' : '重新选择图片'),
                  onPressed: _busy ? null : _pick,
                ),
                if (_images.isNotEmpty) ...[
                  const SizedBox(height: 12),
                  Text(
                    '已选 ${_images.length} 张${_images.length == 1 ? '（单帧动画）' : '（${_images.length} 帧动画）'}',
                    style: Theme.of(context).textTheme.bodySmall,
                  ),
                  const SizedBox(height: 8),
                  SizedBox(
                    height: 200,
                    child: ListView.separated(
                      scrollDirection: Axis.horizontal,
                      itemCount: _images.length,
                      separatorBuilder: (_, _) => const SizedBox(width: 8),
                      itemBuilder: (ctx, i) => _frameTile(_images[i], i),
                    ),
                  ),
                  const SizedBox(height: 16),
                  FilledButton.icon(
                    icon: const Icon(Icons.cloud_upload),
                    label: Text(
                      '上传到设备（${(_buildMjpeg().length / 1024).toStringAsFixed(0)} KB）',
                    ),
                    onPressed: _upload,
                  ),
                ],
              ],
            ),
    );
  }

  Widget _frameTile(img.Image im, int i) {
    final png = img.encodePng(im);
    return Column(
      children: [
        Expanded(
          child: ClipRRect(
            borderRadius: BorderRadius.circular(8),
            child: Image.memory(png, fit: BoxFit.contain),
          ),
        ),
        const SizedBox(height: 4),
        Text('${i + 1}', style: Theme.of(context).textTheme.bodySmall),
      ],
    );
  }
}
