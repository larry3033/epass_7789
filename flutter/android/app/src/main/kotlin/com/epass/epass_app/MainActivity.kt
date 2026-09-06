package com.epass.epass_app

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel

class MainActivity : FlutterActivity() {
    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        MethodChannel(flutterEngine.dartExecutor.binaryMessenger, "epass/network")
            .setMethodCallHandler { call, result ->
                when (call.method) {
                    "bindToWifi" -> result.success(bindProcessToWifi())
                    else -> result.notImplemented()
                }
            }
    }

    /**
     * 把本进程绑定到当前 WiFi 网络（TRANSPORT_WIFI）。
     * epass 热点无外网，Android 默认网络仍是蜂窝，必须绑定进程到 WiFi，
     * App 的 HTTP 请求才会走 WiFi 到达 192.168.4.1。
     */
    @Suppress("DEPRECATION")
    private fun bindProcessToWifi(): Boolean {
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
        for (network in cm.allNetworks) {
            val caps = cm.getNetworkCapabilities(network) ?: continue
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
                return cm.bindProcessToNetwork(network)
            }
        }
        return false
    }
}