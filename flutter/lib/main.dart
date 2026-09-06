import 'package:flutter/material.dart';

import 'ui/home_page.dart';

void main() {
  runApp(const EpassApp());
}

/// 设备同款暗红主题（#A00000）。
class EpassApp extends StatelessWidget {
  const EpassApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'EPASS 手机同步',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        brightness: Brightness.dark,
        colorScheme: ColorScheme.fromSeed(
          seedColor: const Color(0xFFA00000),
          brightness: Brightness.dark,
        ),
        useMaterial3: true,
      ),
      home: const HomePage(),
    );
  }
}
