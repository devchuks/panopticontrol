// Made-up batch 6 answers for the Hardware page (widget tests and screenshots). Shapes follow the
// service's "hardware", "sensor_history" and "battery_history" replies; no value is from a real PC.

const sampleNow = 1796918400;

Map<String, dynamic> _reading(String device, String kind, String deviceName, String name, String unit, num value,
        String id) =>
    {'id': '$device/$id', 'device_id': device, 'device_kind': kind, 'device_name': deviceName, 'name': name,
     'unit': unit, 'value': value};

Map<String, dynamic> sampleHardware({bool cpuTemperature = false, bool throttled = true, String? cpuDriver = 'needs_admin'}) => {
      'sampled_at': sampleNow,
      'battery': {
        'present': true, 'plugged_in': false, 'charging': false, 'charge_percent': 76, 'remaining_seconds': 5800,
        'design_wh': 80.0, 'full_charge_wh': 70.4, 'remaining_wh': 53.5, 'rate_w': -19.2, 'wear_percent': 12.0,
      },
      'nvme_sampled_at': sampleNow - 5,
      'nvme_drives': [
        {'disk_number': 0, 'model': 'Example NVMe A', 'health': null},
        {'disk_number': 1, 'model': 'Example NVMe B', 'health': {
          'temperature_c': 41.85, 'available_spare_percent': 100, 'percentage_used': 4, 'critical_warning': 0,
          'host_written_bytes': '18240000000000', 'unsafe_shutdowns': '12'}},
      ],
      'windows_power_plan': {'id': 'example-plan-id', 'name': 'Balanced'},
      'lenovo': {'vantage_charge_mode': 'conservation', 'charge_limit_percent': null, 'power_mode': null},
      'sensors': {
        'sampled_at': sampleNow - 1,
        'library_available': true,
        'cpu_driver': cpuDriver,
        'readings': [
          if (cpuTemperature) _reading('/cpu/0', 'Cpu', 'Example CPU', 'Core (Tctl/Tdie)', 'celsius', 63.4, 'temperature/0'),
          for (var i = 1; i <= 16; i++)
            _reading('/cpu/0', 'Cpu', 'Example CPU', 'CPU Core #$i', 'percent', 10 + (i * 37) % 60, 'load/$i'),
          _reading('/cpu/0', 'Cpu', 'Example CPU', 'CPU Total', 'percent', 31.5, 'load/0'),
          _reading('/cpu/0', 'Cpu', 'Example CPU', 'Package', 'watts', 0, 'power/0'),
          _reading('/gpu-nvidia/0', 'GpuNvidia', 'Example NVIDIA GPU', 'GPU Core', 'celsius', 71, 'temperature/0'),
          _reading('/gpu-nvidia/0', 'GpuNvidia', 'Example NVIDIA GPU', 'GPU Hot Spot', 'celsius', 79.4, 'temperature/2'),
          _reading('/gpu-nvidia/0', 'GpuNvidia', 'Example NVIDIA GPU', 'GPU Core', 'mhz', 1410, 'clock/0'),
          _reading('/gpu-nvidia/0', 'GpuNvidia', 'Example NVIDIA GPU', 'GPU Package', 'watts', 42.5, 'power/0'),
          _reading('/gpu-amd/0', 'GpuAmd', 'Example AMD GPU', 'GPU VR SoC', 'celsius', 55, 'temperature/4'),
        ],
        'nvidia_clock_events': [
          {'device_index': 0, 'device_name': 'Example NVIDIA GPU', 'reasons_hex': throttled ? '0x20' : '0x0',
           'thermal_throttling': throttled, 'power_capped': false},
        ],
        'lenovo_power_mode': null,
      },
    };

/// One hour of per-minute history: a warm GPU with a spike and three throttled minutes.
Map<String, dynamic> sampleSensorHistory({int range = 3600}) {
  final bucket = range <= 21600 ? 60 : (range / 360).ceil() ~/ 60 * 60 + 60;
  final from = sampleNow - range;
  List<Map<String, dynamic>> points(double base, {double swing = 6, bool spike = false}) => [
        for (var i = 0; i < 60; i++)
          if (i < 20 || i > 24) // the service was off for five minutes
            {
              'start': from + (range - 3600) + i * 60,
              'min': base - 2 + (i % 5) * 0.3,
              'average': base + (i * 7 % 11) / 11 * swing / 2,
              'max': base + (i * 7 % 11) / 11 * swing + (spike && i == 41 ? 12 : 0),
              'samples': 12,
            },
      ];
  return {
    'range_seconds': range, 'bucket_seconds': bucket, 'from': from, 'to': sampleNow,
    'series': [
      {'id': '/gpu-amd/0/temperature/4', 'kind': 'temperature', 'points': points(52, swing: 3)},
      {'id': '/gpu-nvidia/0/temperature/0', 'kind': 'temperature', 'points': points(66, spike: true)},
      {'id': '/nvidia/0/throttle/thermal', 'kind': 'throttle', 'points': [
        for (var i = 38; i < 41; i++)
          {'start': from + (range - 3600) + i * 60, 'min': 0, 'average': 0.5, 'max': 1, 'samples': 12},
      ]},
    ],
  };
}

Map<String, dynamic> sampleBatteryHistory() => {
      'resolution_seconds': 60,
      'points': [
        for (var i = 0; i < 90; i++)
          {'start': sampleNow - 60 - i * 60, 'metric': 'charge_percent', 'average': 76 + i * 0.25, 'samples': 12},
        for (var i = 0; i < 90; i++)
          {'start': sampleNow - 60 - i * 60, 'metric': 'rate_w', 'average': -19.2, 'samples': 12},
      ],
    };
