// Numbers for people: units always shown, no fake precision (UI plan, section 6).

String formatBytes(num? bytes) {
  if (bytes == null) return 'unavailable';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  var v = bytes.toDouble();
  var i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  final digits = i == 0 || v >= 100 ? 0 : 1;
  return '${v.toStringAsFixed(digits)} ${units[i]}';
}

String formatRate(num? bytesPerSecond) =>
    bytesPerSecond == null ? 'unavailable' : '${formatBytes(bytesPerSecond)}/s';

String formatPercent(num? percent, {int digits = 0}) =>
    percent == null ? 'unavailable' : '${percent.toStringAsFixed(digits)}%';

String formatDuration(int seconds) {
  final d = Duration(seconds: seconds);
  if (d.inDays > 0) return '${d.inDays} d ${d.inHours % 24} h';
  if (d.inHours > 0) return '${d.inHours} h ${d.inMinutes % 60} min';
  if (d.inMinutes > 0) return '${d.inMinutes} min';
  return '$seconds s';
}

/// Windows FILETIME (100 ns ticks since 1601) to local time.
DateTime? fromFileTime(num? ticks) {
  if (ticks == null || ticks == 0) return null;
  return DateTime.utc(1601).add(Duration(microseconds: ticks ~/ 10)).toLocal();
}

String formatTime(DateTime t) {
  String two(int n) => n.toString().padLeft(2, '0');
  return '${t.year}-${two(t.month)}-${two(t.day)} ${two(t.hour)}:${two(t.minute)}:${two(t.second)}';
}
