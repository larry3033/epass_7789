import 'package:flutter/services.dart';
import 'package:wifi_iot/wifi_iot.dart';
import 'package:wifi_scan/wifi_scan.dart' as wscan;

/// 扫描/连接 epass 热点。
/// 设备热点名固定前缀 "epass-"、开放无密码，AP 地址固定 http://192.168.4.1。
class WifiService {
  static const MethodChannel _netChannel = MethodChannel('epass/network');

  /// 扫描 `epass-` 前缀热点（按信号强度排序）。
  /// 权限/定位由 wifi_scan 内部处理，失败时抛出带原因的描述。
  Future<List<wscan.WiFiAccessPoint>> scanEpass() async {
    if (!await WiFiForIoTPlugin.isEnabled()) {
      await WiFiForIoTPlugin.setEnabled(true);
    }
    final can = await wscan.WiFiScan.instance.canStartScan(
      askPermissions: true,
    );
    switch (can) {
      case wscan.CanStartScan.yes:
      case wscan.CanStartScan.noLocationPermissionRequired:
        break;
      case wscan.CanStartScan.noLocationPermissionDenied:
      case wscan.CanStartScan.noLocationPermissionUpgradeAccuracy:
        throw Exception('需要定位权限，请在系统设置中为「EPASS 手机同步」开启定位后重试');
      case wscan.CanStartScan.noLocationServiceDisabled:
        throw Exception('请开启手机定位服务（GPS/WLAN 扫描）后再扫描');
      case wscan.CanStartScan.notSupported:
        throw Exception('当前设备不支持 WiFi 扫描');
      case wscan.CanStartScan.failed:
        throw Exception('扫描启动失败');
    }
    final started = await wscan.WiFiScan.instance.startScan();
    if (!started) throw Exception('WiFi 扫描失败');

    final nets = await wscan.WiFiScan.instance.getScannedResults();
    final epass = nets.where((n) => n.ssid.startsWith('epass-')).toList()
      ..sort((a, b) => b.level.compareTo(a.level));
    return epass;
  }

  /// 连接指定热点（开放网络无密码）。
  /// 连接后强制走 WiFi（热点无外网，避免 Android 自动切回蜂窝数据）。
  Future<bool> connect(String ssid) async {
    await WiFiForIoTPlugin.forceWifiUsage(true);
    return await WiFiForIoTPlugin.connect(
      ssid,
      security: NetworkSecurity.NONE,
      joinOnce: false,
      withInternet: false,
      timeoutInSeconds: 30,
    );
  }

  /// 把本 App 进程绑定到当前 WiFi 网（原生 bindProcessToNetwork）。
  /// 否则 Android 默认网络仍是蜂窝，HTTP 到 192.168.4.1 会走蜂窝而不可达。
  /// 失败时回退到 wifi_iot 的 forceWifiUsage（NOT-NEARBY 弹窗路径）。
  Future<bool> bindToWifi() async {
    try {
      final ok = await _netChannel.invokeMethod<bool>('bindToWifi');
      if (ok == true) return true;
    } catch (_) {
      // 原生通道不可用时回退
    }
    return WiFiForIoTPlugin.forceWifiUsage(true);
  }

  /// 当前连接的 SSID（未连接返回 null）。
  Future<String?> currentSsid() => WiFiForIoTPlugin.getSSID();

  /// 恢复默认网络路由（解除 WiFi 绑定并断开）。
  Future<bool> disconnect() async {
    await WiFiForIoTPlugin.forceWifiUsage(false);
    return await WiFiForIoTPlugin.disconnect();
  }
}
