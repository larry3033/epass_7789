import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:http/http.dart' as http;

/// 设备状态（GET /api/status）
class EpassStatus {
  final String deviceName;
  final String bio;
  final bool hasFriendRaw;
  final bool sdMounted;
  final int? sdTotalKb;
  final int? sdFreeKb;
  final List<String> animations;

  EpassStatus({
    required this.deviceName,
    required this.bio,
    required this.hasFriendRaw,
    required this.sdMounted,
    this.sdTotalKb,
    this.sdFreeKb,
    required this.animations,
  });

  factory EpassStatus.fromJson(Map<String, dynamic> j) {
    final anims = <String>[];
    if (j['animations'] is List) {
      for (final a in (j['animations'] as List)) {
        if (a is String) anims.add(a);
      }
    }
    return EpassStatus(
      deviceName: (j['device_name'] as String?) ?? '',
      bio: (j['bio'] as String?) ?? '',
      hasFriendRaw: (j['has_friend_raw'] as bool?) ?? false,
      sdMounted: (j['sd_mounted'] as bool?) ?? false,
      sdTotalKb: (j['sd_total_kb'] as num?)?.toInt(),
      sdFreeKb: (j['sd_free_kb'] as num?)?.toInt(),
      animations: anims,
    );
  }
}

class EpassException implements Exception {
  final String message;
  final int? statusCode;
  final String? body;

  EpassException(this.message, {this.statusCode, this.body});

  @override
  String toString() =>
      statusCode == null ? message : '$message (HTTP $statusCode)';
}

/// 设备 AP 固定地址（所有 epass 设备热点均为该 IP，见记忆 epass-phone-sync）。
const String kDeviceBaseUrl = 'http://192.168.4.1';

/// epass 设备 HTTP 客户端，实现手机同步协议 5 个 API。
/// baseUrl 形如 http://192.168.<sub>.1（设备 AP 的网关地址）。
class EpassClient {
  final String baseUrl;
  final http.Client _client;
  final Duration timeout;

  EpassClient(
    this.baseUrl, {
    http.Client? client,
    this.timeout = const Duration(seconds: 20),
  }) : _client = client ?? http.Client();

  Uri _uri(String path) => Uri.parse('$baseUrl$path');

  Map<String, dynamic> _parseBody(http.Response r) {
    if (r.statusCode < 200 || r.statusCode >= 300) {
      throw EpassException('设备返回错误', statusCode: r.statusCode, body: r.body);
    }
    try {
      return jsonDecode(utf8.decode(r.bodyBytes)) as Map<String, dynamic>;
    } catch (_) {
      throw EpassException('响应解析失败', statusCode: r.statusCode, body: r.body);
    }
  }

  /// GET /api/status
  Future<EpassStatus> status() async {
    final r = await _client
        .get(_uri('/api/status'), headers: {'Accept': 'application/json'})
        .timeout(timeout);
    return EpassStatus.fromJson(_parseBody(r));
  }

  /// POST `/api/anim/<urlencoded目录名>?intro=0|1`
  /// [name] 为未编码的目录名（UTF-8，可中文），[mjpeg] 为 MJPEG 容器原始字节。
  /// 成功时设备自动重新扫描动画列表。返回设备响应 JSON。
  /// [timeout] 覆盖默认超时（大动画上传用）。
  Future<Map<String, dynamic>> uploadAnim(
    String name, {
    required Uint8List mjpeg,
    bool intro = false,
    Duration? timeout,
  }) async {
    final path =
        '/api/anim/${Uri.encodeComponent(name)}?intro=${intro ? 1 : 0}';
    final r = await _client
        .post(
          _uri(path),
          headers: {'Content-Type': 'application/octet-stream'},
          body: mjpeg,
        )
        .timeout(timeout ?? this.timeout);
    return _parseBody(r);
  }

  /// POST /api/friend.raw，body 必须恰好 121552 字节（142x428 RGB565 小端）。
  Future<Map<String, dynamic>> uploadFriendRaw(Uint8List raw) async {
    final r = await _client
        .post(
          _uri('/api/friend.raw'),
          headers: {'Content-Type': 'application/octet-stream'},
          body: raw,
        )
        .timeout(timeout);
    return _parseBody(r);
  }

  /// POST /api/meta，body {"name":..,"bio":..}。name/bio 至少传一项。
  /// 返回 {"ok":true,"need_reboot":bool,"name":..,"bio":..}。
  Future<Map<String, dynamic>> updateMeta({String? name, String? bio}) async {
    final body = <String, String>{};
    if (name != null && name.isNotEmpty) body['name'] = name;
    if (bio != null) body['bio'] = bio;
    final r = await _client
        .post(
          _uri('/api/meta'),
          headers: {'Content-Type': 'application/json'},
          body: jsonEncode(body),
        )
        .timeout(timeout);
    return _parseBody(r);
  }

  /// POST /api/reboot，设备响应后立即重启，fire-and-forget。
  Future<void> reboot() async {
    try {
      await _client
          .post(_uri('/api/reboot'), headers: {'Accept': 'application/json'})
          .timeout(const Duration(seconds: 8));
    } on Exception {
      // 设备重启会中断连接，忽略超时/连接错误
    }
  }

  /// 探测 baseUrl 是否可达（连接检测，超时较短）。
  Future<bool> ping({Duration? timeout}) async {
    try {
      await status().timeout(timeout ?? const Duration(seconds: 5));
      return true;
    } catch (_) {
      return false;
    }
  }

  /// 带重试的连接探测：绑定 WiFi 网后不能立即生效时用一个循环重试。
  Future<bool> pingWithRetry({
    int attempts = 8,
    Duration gap = const Duration(milliseconds: 600),
  }) async {
    for (var i = 0; i < attempts; i++) {
      if (await ping()) return true;
      await Future<void>.delayed(gap);
    }
    return false;
  }

  void dispose() {
    _client.close();
  }
}
