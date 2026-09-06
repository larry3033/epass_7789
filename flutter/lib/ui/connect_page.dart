import 'package:flutter/material.dart';
import 'package:wifi_scan/wifi_scan.dart' as wscan;

import '../api/epass_client.dart';
import '../wifi/wifi_service.dart';

/// 扫描 `epass-` 热点并连接。成功后 `Navigator.pop` 返回设备 base URL（http://192.168.x.1）。
class ConnectPage extends StatefulWidget {
  const ConnectPage({super.key});

  @override
  State<ConnectPage> createState() => _ConnectPageState();
}

class _ConnectPageState extends State<ConnectPage> {
  final WifiService _wifi = WifiService();

  List<wscan.WiFiAccessPoint>? _networks;
  String? _error;
  String? _connectingSsid;

  @override
  void initState() {
    super.initState();
    _load();
  }

  Future<void> _load() async {
    setState(() {
      _networks = null;
      _error = null;
    });
    try {
      final nets = await _wifi.scanEpass();
      if (!mounted) return;
      setState(() => _networks = nets);
    } catch (e) {
      if (!mounted) return;
      setState(() => _error = '$e');
    }
  }

  Future<void> _connect(String ssid) async {
    setState(() {
      _connectingSsid = ssid;
      _error = null;
    });
    try {
      final ok = await _wifi.connect(ssid);
      if (!ok) throw Exception('连接失败（可能需在系统设置手动连接）');

      String? cur;
      for (int i = 0; i < 24; i++) {
        await Future<void>.delayed(const Duration(milliseconds: 500));
        cur = await _wifi.currentSsid();
        if (cur == ssid) break;
      }
      if (cur != ssid) throw Exception('未连接上热点 $ssid');

      await _wifi.bindToWifi();
      final client = EpassClient(kDeviceBaseUrl);
      if (!await client.pingWithRetry(
        attempts: 8,
        gap: const Duration(milliseconds: 600),
      )) {
        throw Exception('设备无响应（$kDeviceBaseUrl），请确认设备已进入手机同步页');
      }
      client.dispose();
      if (!mounted) return;
      Navigator.pop(context, kDeviceBaseUrl);
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _error = '$e';
        _connectingSsid = null;
      });
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('连接设备')),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          const Text('扫描到以下 epass 热点，点击连接。热点开放无密码。'),
          const SizedBox(height: 12),
          if (_error != null)
            Card(
              color: const Color(0x33A00000),
              child: Padding(
                padding: const EdgeInsets.all(12),
                child: Row(
                  children: [
                    const Icon(Icons.error_outline, color: Color(0xFFFFB4AB)),
                    const SizedBox(width: 8),
                    Expanded(child: Text(_error!)),
                  ],
                ),
              ),
            ),
          const SizedBox(height: 8),
          if (_networks == null)
            const Padding(
              padding: EdgeInsets.all(24),
              child: Center(child: CircularProgressIndicator()),
            )
          else if (_networks!.isEmpty)
            Card(
              child: ListTile(
                leading: const Icon(Icons.wifi_off),
                title: const Text('未找到 epass 热点'),
                subtitle: const Text('请确认设备开机并已进入「手机同步」页面'),
                trailing: IconButton(
                  icon: const Icon(Icons.refresh),
                  onPressed: _load,
                ),
              ),
            )
          else
            Card(
              clipBehavior: Clip.antiAlias,
              child: Column(
                children: [for (final n in _networks!) _networkTile(n)],
              ),
            ),
          const SizedBox(height: 16),
          Text(
            '连接后手机会断开外网（热点无互联网），退出手机同步时请记得切回原 WiFi。',
            style: Theme.of(context).textTheme.bodySmall,
          ),
        ],
      ),
    );
  }

  Widget _networkTile(wscan.WiFiAccessPoint n) {
    final ssid = n.ssid;
    final connecting = _connectingSsid == ssid;
    final level = n.level;
    final bars = level >= -55
        ? 4
        : level >= -70
        ? 3
        : level >= -80
        ? 2
        : 1;
    return ListTile(
      leading: Icon(connecting ? Icons.sync : Icons.wifi, size: 32),
      title: Text(ssid),
      subtitle: Text('${n.frequency ~/ 1000}MHz  信号强度 $level dBm'),
      trailing: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          ...List.generate(
            4,
            (i) =>
                Icon(i < bars ? Icons.circle : Icons.circle_outlined, size: 8),
          ),
          const SizedBox(width: 8),
          if (connecting)
            const SizedBox(
              width: 16,
              height: 16,
              child: CircularProgressIndicator(strokeWidth: 2),
            ),
        ],
      ),
      onTap: connecting ? null : () => _connect(ssid),
    );
  }
}
