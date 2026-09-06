import 'package:flutter/material.dart';
import 'package:image/image.dart' as img;
import 'package:image_picker/image_picker.dart';

import '../api/epass_client.dart';
import '../util/image_convert.dart';

/// 上传扩列图：选图 → 缩放裁切 142x428 → RGB565 小端（121552 字节）→ POST /api/friend.raw。
class FriendUploadPage extends StatefulWidget {
  final EpassClient client;

  const FriendUploadPage({super.key, required this.client});

  @override
  State<FriendUploadPage> createState() => _FriendUploadPageState();
}

class _FriendUploadPageState extends State<FriendUploadPage> {
  final ImagePicker _picker = ImagePicker();

  bool _cover = true;
  img.Image? _image;
  bool _uploading = false;
  String? _error;
  String? _done;

  Future<void> _pick() async {
    setState(() {
      _error = null;
      _done = null;
    });
    final f = await _picker.pickImage(
      source: ImageSource.gallery,
      imageQuality: 100,
    );
    if (f == null) return;
    final bytes = await f.readAsBytes();
    final im = decodeImage(bytes);
    if (im == null) {
      setState(() => _error = '无法解码图片');
      return;
    }
    setState(() => _image = fitScreen(im, cover: _cover));
  }

  Future<void> _upload() async {
    if (_image == null) return;
    setState(() {
      _uploading = true;
      _error = null;
      _done = null;
    });
    try {
      final raw = encodeRgb565Le(_image!);
      if (raw.length != kRawSize) throw Exception('尺寸转换失败');
      await widget.client.uploadFriendRaw(raw);
      if (!mounted) return;
      setState(() {
        _done = '扩列图上传成功，设备已更新';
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
      appBar: AppBar(title: const Text('上传扩列图')),
      body: _uploading
          ? const Center(child: CircularProgressIndicator())
          : ListView(
              padding: const EdgeInsets.all(16),
              children: [
                SwitchListTile(
                  title: const Text('居中裁切（保持比例）'),
                  subtitle: const Text('关闭则拉伸填满 142x428 竖条屏'),
                  value: _cover,
                  onChanged: (v) => setState(() => _cover = v),
                  contentPadding: EdgeInsets.zero,
                ),
                const SizedBox(height: 8),
                if (_image != null)
                  Center(
                    child: Column(
                      children: [
                        ClipRRect(
                          borderRadius: BorderRadius.circular(12),
                          child: Image.memory(
                            img.encodePng(_image!),
                            height: 428,
                            fit: BoxFit.contain,
                          ),
                        ),
                        const SizedBox(height: 8),
                        Text(
                          '预览 $kScreenW x $kScreenH（RGB565 ${(kRawSize / 1024).toStringAsFixed(0)} KB）',
                          style: Theme.of(context).textTheme.bodySmall,
                        ),
                      ],
                    ),
                  ),
                const SizedBox(height: 16),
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
                FilledButton.icon(
                  icon: const Icon(Icons.photo),
                  label: Text(_image == null ? '选择图片' : '重新选择'),
                  onPressed: _pick,
                ),
                if (_image != null) ...[
                  const SizedBox(height: 8),
                  FilledButton.icon(
                    icon: const Icon(Icons.cloud_upload),
                    label: const Text('上传扩列图'),
                    onPressed: _upload,
                  ),
                ],
              ],
            ),
    );
  }
}
