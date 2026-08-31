import 'package:flutter/material.dart';

import 'theme.dart';
import 'ui/connect_page.dart';

void main() => runApp(const ScanhippoApp());

class ScanhippoApp extends StatelessWidget {
  const ScanhippoApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'scanhippo',
      debugShowCheckedModeBanner: false,
      theme: ScanPalette.light.toTheme(Brightness.light),
      darkTheme: ScanPalette.dark.toTheme(Brightness.dark),
      home: const ConnectPage(),
    );
  }
}
