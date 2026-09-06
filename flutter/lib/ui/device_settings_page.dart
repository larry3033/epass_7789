import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../api/epass_client.dart';

/// 设备设置：修改设备名 / 简介 → POST /api/meta。改设备名需重启生效。
class DeviceSettingsPage extends StatefulWidget {
  final EpassClient client;
  final EpassStatus status;

  const DeviceSettingsPage({
    super.key,
    required this.client,
    required this.status,
  });

  @override
  State<DeviceSettingsPage> createState() => _DeviceSettingsPageState();
}

class _DeviceSettingsPageState extends State<DeviceSettingsPage> {
  late final TextEditingController _nameCtrl;
  late final TextEditingController _bioCtrl;

  bool _busy = false;
  String? _error;
  String? _info;

  @override
  void initState() {
    super.initState();
    _nameCtrl = TextEditingController(text: widget.status.deviceName);
    _bioCtrl = TextEditingController(text: widget.status.bio);
  }

  @override
  void dispose() {
    _nameCtrl.dispose();
    _bioCtrl.dispose();
    super.dispose();
  }

  Future<void> _save() async {
    final name = _nameCtrl.text.trim();
    final bio = _bioCtrl.text.trim();
    if (name.isEmpty && bio.isEmpty) {
      setState(() => _error = '至少填写一项');
      return;
    }
    if (name.isNotEmpty && !RegExp(r'^[A-Za-z0-9._-]{1,24}$').hasMatch(name)) {
      setState(() => _error = '设备名只能包含字母/数字/._-（不支持中文），最多 24 字符');
      return;
    }
    setState(() {
      _busy = true;
      _error = null;
      _info = null;
    });
    try {
      final res = await widget.client.updateMeta(
        name: name.isEmpty ? null : name,
        bio: bio.isEmpty ? null : bio,
      );
      if (!mounted) return;
      final needReboot = res['need_reboot'] == true;
      if (needReboot) {
        final doReboot = await _confirmReboot(res['name'] as String? ?? name);
        if (!mounted) return;
        if (doReboot) {
          setState(() {
            _busy = true;
            _info = '已请求重启，设备即将重启，请等待几秒后重新连接';
          });
          await widget.client.reboot();
        } else {
          setState(() {
            _busy = false;
            _info = '已保存。设备名将在下次重启后生效，届时请连接新的 epass 热点';
          });
        }
      } else {
        setState(() {
          _busy = false;
          _info = '已保存';
        });
      }
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _busy = false;
        _error = '保存失败：$e';
      });
    }
  }

  Future<bool> _confirmReboot(String newName) async {
    final r = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: const Text('设备名已修改'),
        content: Text(
          '新设备名「$newName」需重启设备才生效。重启后热点会变为 epass-$newName，手机需重新连接。是否立即重启？',
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(ctx, false),
            child: const Text('稍后手动重启'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(ctx, true),
            child: const Text('立即重启'),
          ),
        ],
      ),
    );
    return r ?? false;
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('设备设置')),
      body: _busy
          ? const Center(child: CircularProgressIndicator())
          : ListView(
              padding: const EdgeInsets.all(16),
              children: [
                TextField(
                  controller: _nameCtrl,
                  maxLength: 24,
                  inputFormatters: [
                    FilteringTextInputFormatter.allow(
                      RegExp(r'[A-Za-z0-9._-]'),
                    ),
                  ],
                  decoration: const InputDecoration(
                    labelText: '设备名',
                    helperText:
                        '仅字母/数字/._-（不支持中文，中文会被设备转成下划线），最多 24 字符；修改后需重启生效',
                    border: OutlineInputBorder(),
                  ),
                ),
                const SizedBox(height: 16),
                TextField(
                  controller: _bioCtrl,
                  maxLength: 127,
                  decoration: const InputDecoration(
                    labelText: '简介',
                    hintText: '让碰一碰/扩列时对方看到的一句话',
                    border: OutlineInputBorder(),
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
                if (_info != null)
                  Card(
                    color: const Color(0x332AAE4E),
                    child: Padding(
                      padding: const EdgeInsets.all(12),
                      child: Text(_info!),
                    ),
                  ),
                FilledButton.icon(
                  icon: const Icon(Icons.save),
                  label: const Text('保存设置'),
                  onPressed: _save,
                ),
                const SizedBox(height: 24),
                const Divider(),
                ListTile(
                  leading: const Icon(Icons.power_settings_new),
                  title: const Text('重启设备'),
                  subtitle: const Text('设备立即重启'),
                  onTap: () async {
                    final ok = await showDialog<bool>(
                      context: context,
                      builder: (ctx) => AlertDialog(
                        title: const Text('确认重启？'),
                        content: const Text('设备将立即重启，连接会断开。'),
                        actions: [
                          TextButton(
                            onPressed: () => Navigator.pop(ctx, false),
                            child: const Text('取消'),
                          ),
                          FilledButton(
                            onPressed: () => Navigator.pop(ctx, true),
                            child: const Text('重启'),
                          ),
                        ],
                      ),
                    );
                    if (ok == true) {
                      await widget.client.reboot();
                      if (mounted) {
                        setState(() => _info = '已发送重启指令');
                      }
                    }
                  },
                ),
              ],
            ),
    );
  }
}
