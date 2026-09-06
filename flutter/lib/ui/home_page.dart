import 'package:flutter/material.dart';

import '../api/epass_client.dart';
import '../wifi/wifi_service.dart';
import 'anim_upload_page.dart';
import 'connect_page.dart';
import 'device_settings_page.dart';
import 'friend_upload_page.dart';
import 'raw_restore_page.dart';

/// 首页：连接设备 + 状态总览 + 功能入口。
class HomePage extends StatefulWidget {
  const HomePage({super.key});

  @override
  State<HomePage> createState() => _HomePageState();
}

class _HomePageState extends State<HomePage> {
  final WifiService _wifi = WifiService();

  EpassClient? _client;
  String? _baseUrl;
  EpassStatus? _status;
  String? _error;
  bool _busy = false;

  @override
  void initState() {
    super.initState();
    _autoDetect();
  }

  @override
  void dispose() {
    _client?.dispose();
    super.dispose();
  }

  /// 若已连接 `epass-` 热点则自动拉取设备状态（设备 AP 地址固定 192.168.4.1）。
  Future<void> _autoDetect() async {
    try {
      final ssid = await _wifi.currentSsid();
      if (ssid != null && ssid.startsWith('epass-')) {
        await _attach(kDeviceBaseUrl);
      }
    } catch (_) {
      // 静默：未连接热点时不做任何事
    }
  }

  Future<void> _attach(String base) async {
    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      await _wifi.bindToWifi();
      final c = EpassClient(base);
      if (!await c.pingWithRetry()) {
        throw Exception('设备无响应（$base）');
      }
      final st = await c.status();
      _client?.dispose();
      if (!mounted) return;
      setState(() {
        _client = c;
        _baseUrl = base;
        _status = st;
        _busy = false;
      });
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _error = '连接设备失败：$e';
        _busy = false;
      });
    }
  }

  Future<void> _refresh() async {
    if (_client == null) return;
    await _attach(_baseUrl!);
  }

  Future<void> _disconnect() async {
    await _wifi.disconnect();
    _client?.dispose();
    if (!mounted) return;
    setState(() {
      _client = null;
      _baseUrl = null;
      _status = null;
      _error = null;
    });
  }

  Future<void> _openConnectPage() async {
    final base = await Navigator.push<String>(
      context,
      MaterialPageRoute(builder: (_) => const ConnectPage()),
    );
    if (base != null) await _attach(base);
  }

  Future<void> _manualIp() async {
    final ctrl = TextEditingController();
    final ip = await showDialog<String>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: const Text('手动输入设备地址'),
        content: TextField(
          controller: ctrl,
          keyboardType: TextInputType.number,
          decoration: const InputDecoration(
            hintText: '192.168.4.1',
            helperText: '设备 AP 固定 192.168.4.1，一般无需修改',
          ),
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(ctx),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(ctx, ctrl.text.trim()),
            child: const Text('连接'),
          ),
        ],
      ),
    );
    if (ip != null && ip.isNotEmpty) {
      final host = ip.startsWith('http') ? ip : 'http://$ip';
      await _attach(host);
    }
  }

  Future<void> _push(Widget page) async {
    if (_client == null) return;
    await Navigator.push(context, MaterialPageRoute(builder: (_) => page));
    _refresh();
  }

  @override
  Widget build(BuildContext context) {
    final connected = _client != null && _status != null;
    return Scaffold(
      appBar: AppBar(
        title: const Text('EPASS 手机同步'),
        actions: [
          IconButton(
            icon: const Icon(Icons.wifi_tethering),
            tooltip: '扫描连接',
            onPressed: _openConnectPage,
          ),
          IconButton(
            icon: const Icon(Icons.keyboard_alt_outlined),
            tooltip: '手动输入地址',
            onPressed: _manualIp,
          ),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          if (_busy)
            const Center(
              child: Padding(
                padding: EdgeInsets.all(24),
                child: CircularProgressIndicator(),
              ),
            ),
          if (_error != null)
            Card(
              color: const Color(0x33A00000),
              child: Padding(
                padding: const EdgeInsets.all(12),
                child: Text(_error!),
              ),
            ),
          if (connected) ...[
            _statusCard(),
            const SizedBox(height: 12),
            _animCard(),
            const SizedBox(height: 16),
            Row(
              children: [
                Expanded(
                  child: FilledButton.icon(
                    icon: const Icon(Icons.movie),
                    label: const Text('上传动画'),
                    onPressed: () => _push(AnimUploadPage(client: _client!)),
                  ),
                ),
                const SizedBox(width: 8),
                Expanded(
                  child: FilledButton.icon(
                    icon: const Icon(Icons.image),
                    label: const Text('上传扩列图'),
                    onPressed: () => _push(FriendUploadPage(client: _client!)),
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            OutlinedButton.icon(
              icon: const Icon(Icons.restore),
              label: const Text('raw 还原与导出'),
              onPressed: () => Navigator.push(
                context,
                MaterialPageRoute(builder: (_) => const RawRestorePage()),
              ),
            ),
            const SizedBox(height: 8),
            Row(
              children: [
                Expanded(
                  child: OutlinedButton.icon(
                    icon: const Icon(Icons.settings),
                    label: const Text('设备设置'),
                    onPressed: () => _push(
                      DeviceSettingsPage(client: _client!, status: _status!),
                    ),
                  ),
                ),
                const SizedBox(width: 8),
                Expanded(
                  child: OutlinedButton.icon(
                    icon: const Icon(Icons.refresh),
                    label: const Text('刷新'),
                    onPressed: _refresh,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 8),
            TextButton.icon(
              icon: const Icon(Icons.link_off),
              label: const Text('断开连接并回到原 WiFi'),
              onPressed: _disconnect,
            ),
          ] else if (!_busy)
            Card(
              child: Padding(
                padding: const EdgeInsets.all(20),
                child: Column(
                  children: [
                    const Icon(Icons.wifi_tethering, size: 56),
                    const SizedBox(height: 12),
                    Text(
                      '未连接设备',
                      style: Theme.of(context).textTheme.titleMedium,
                    ),
                    const SizedBox(height: 4),
                    const Text(
                      '设备开机后进入「手机同步」页，手机连接 epass 热点即可管理内容。',
                      textAlign: TextAlign.center,
                    ),
                    const SizedBox(height: 16),
                    FilledButton.icon(
                      icon: const Icon(Icons.search),
                      label: const Text('扫描 epass 热点'),
                      onPressed: _openConnectPage,
                    ),
                    const SizedBox(height: 8),
                    TextButton(
                      onPressed: _manualIp,
                      child: const Text('或手动输入地址'),
                    ),
                  ],
                ),
              ),
            ),
        ],
      ),
    );
  }

  Widget _statusCard() {
    final s = _status!;
    final pct = (s.sdTotalKb != null && s.sdTotalKb! > 0)
        ? (s.sdFreeKb! * 100 / s.sdTotalKb!).clamp(0, 100).toInt()
        : null;
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Row(
              children: [
                const Icon(Icons.badge),
                const SizedBox(width: 8),
                Text(
                  s.deviceName.isEmpty ? '（未命名）' : s.deviceName,
                  style: Theme.of(context).textTheme.titleLarge,
                ),
                const Spacer(),
                const Icon(Icons.wifi, size: 16),
                const SizedBox(width: 4),
                Text(
                  _baseUrl!.replaceFirst('http://', ''),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
              ],
            ),
            if (s.bio.isNotEmpty) ...[
              const SizedBox(height: 8),
              Text('简介：${s.bio}'),
            ],
            const SizedBox(height: 12),
            Row(
              children: [
                _chip(
                  s.sdMounted ? 'SD 已挂载' : 'SD 未挂载',
                  color: s.sdMounted ? null : Colors.orange,
                ),
                const SizedBox(width: 8),
                _chip(s.hasFriendRaw ? '已有扩列图' : '无扩列图'),
              ],
            ),
            if (pct != null) ...[
              const SizedBox(height: 12),
              Text(
                'SD 空间：${_fmtKb(s.sdFreeKb!)} 可用 / ${_fmtKb(s.sdTotalKb!)}（$pct%）',
                style: Theme.of(context).textTheme.bodySmall,
              ),
              const SizedBox(height: 4),
              LinearProgressIndicator(
                value: pct / 100,
                backgroundColor: Colors.white12,
              ),
            ],
          ],
        ),
      ),
    );
  }

  Widget _animCard() {
    final anims = _status!.animations;
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(
              '动画列表（${anims.length}）',
              style: Theme.of(context).textTheme.titleMedium,
            ),
            const SizedBox(height: 8),
            if (anims.isEmpty)
              const Text('暂无动画')
            else
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: [for (final a in anims) _chip(a)],
              ),
          ],
        ),
      ),
    );
  }

  Widget _chip(String text, {Color? color}) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
      decoration: BoxDecoration(
        color: (color ?? const Color(0xFFA00000)).withValues(alpha: 0.25),
        borderRadius: BorderRadius.circular(20),
        border: Border.all(color: color ?? const Color(0xFFA00000)),
      ),
      child: Text(text, style: const TextStyle(fontSize: 12)),
    );
  }

  String _fmtKb(int kb) {
    if (kb >= 1024 * 1024) return '${(kb / 1024 / 1024).toStringAsFixed(1)} GB';
    if (kb >= 1024) return '${(kb / 1024).toStringAsFixed(1)} MB';
    return '$kb KB';
  }
}
