import 'dart:typed_data';

import 'package:file_picker/file_picker.dart';
import 'package:flutter/material.dart';
import 'package:image/image.dart' as img;

import '../util/image_convert.dart';

/// hosttool 的 raw 还原：RGB565 小端裸数据预览并导出 PNG/JPG/BMP。
class RawRestorePage extends StatefulWidget {
  const RawRestorePage({super.key});

  @override
  State<RawRestorePage> createState() => _RawRestorePageState();
}

class _RawRestorePageState extends State<RawRestorePage> {
  final _width = TextEditingController(text: '$kScreenW');
  final _height = TextEditingController(text: '$kScreenH');
  Uint8List? _data;
  img.Image? _image;
  String? _error;

  @override
  void dispose() {
    _width.dispose();
    _height.dispose();
    super.dispose();
  }

  Future<void> _open() async {
    final result = await FilePicker.platform.pickFiles(withData: true);
    if (result == null || result.files.single.bytes == null) return;
    final data = result.files.single.bytes!;
    try {
      final image = decodeRgb565Le(
        data,
        width: int.parse(_width.text),
        height: int.parse(_height.text),
      );
      setState(() {
        _data = data;
        _image = image;
        _error = null;
      });
    } catch (e) {
      setState(() => _error = '还原失败：$e（文件 ${data.length} 字节）');
    }
  }

  Future<void> _export() async {
    final image = _image;
    if (image == null) return;
    final type = await showDialog<String>(
      context: context,
      builder: (ctx) => SimpleDialog(
        title: const Text('导出格式'),
        children: [
          for (final v in ['png', 'jpg', 'bmp'])
            SimpleDialogOption(
              onPressed: () => Navigator.pop(ctx, v),
              child: Text(v.toUpperCase()),
            ),
        ],
      ),
    );
    if (type == null) return;
    final bytes = type == 'png'
        ? img.encodePng(image)
        : type == 'jpg'
        ? img.encodeJpg(image, quality: 95)
        : img.encodeBmp(image);
    final path = await FilePicker.platform.saveFile(
      dialogTitle: '导出图片',
      fileName: 'friend.$type',
      bytes: Uint8List.fromList(bytes),
    );
    if (path != null && mounted) {
      ScaffoldMessenger.of(
        context,
      ).showSnackBar(SnackBar(content: Text('已导出：$path')));
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('raw 还原')),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          Row(
            children: [
              Expanded(
                child: TextField(
                  controller: _width,
                  keyboardType: TextInputType.number,
                  decoration: const InputDecoration(labelText: '宽'),
                ),
              ),
              const SizedBox(width: 12),
              Expanded(
                child: TextField(
                  controller: _height,
                  keyboardType: TextInputType.number,
                  decoration: const InputDecoration(labelText: '高'),
                ),
              ),
            ],
          ),
          const SizedBox(height: 12),
          FilledButton.icon(
            onPressed: _open,
            icon: const Icon(Icons.folder_open),
            label: const Text('选择 RGB565 raw 文件'),
          ),
          if (_error != null)
            Padding(
              padding: const EdgeInsets.only(top: 12),
              child: Text(_error!),
            ),
          if (_image != null) ...[
            const SizedBox(height: 16),
            Center(
              child: Image.memory(
                Uint8List.fromList(img.encodePng(_image!)),
                height: 428,
              ),
            ),
            const SizedBox(height: 8),
            Text(
              '$_width x $_height，${_data!.length} 字节',
              textAlign: TextAlign.center,
            ),
            const SizedBox(height: 12),
            FilledButton.icon(
              onPressed: _export,
              icon: const Icon(Icons.save_alt),
              label: const Text('导出 PNG / JPG / BMP'),
            ),
          ],
        ],
      ),
    );
  }
}
