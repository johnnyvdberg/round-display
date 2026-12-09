// The two chips on the ESP32-S3-Knob-Touch-LCD-1.8 and everything the flasher knows about them.
//
// Hardware fact that drives the whole design: a CH445P analog switch connects the single USB-C
// port to ONE chip at a time, selected by which way round the plug is inserted. So only one of
// the two serial ports exists at any moment, and "wrong chip" is fixed by flipping the plug.

export const TARGETS = {
  s3: {
    key: 's3',
    label: 'ESP32-S3 (main chip: display, knob, touch, haptics)',
    short: 'ESP32-S3',
    chipArg: 'esp32s3',
    imageChipId: 9,            // esp_image_header_t.chip_id
    bootloaderOffset: 0x0,     // where the bootloader header sits in a full (merged) image
    expectedFlashBytes: 16 * 1024 * 1024,
    defaultBaud: 921600,       // native USB-Serial/JTAG ignores baud anyway
    usbIds: ['303A:1001'],     // Espressif USB-Serial/JTAG
    notRespondingHint:
      'Unplug USB, hold the BOOT button, plug USB back in (same orientation), then release BOOT.',
  },
  esp32: {
    key: 'esp32',
    label: 'ESP32-U4WDH (co-processor: Bluetooth speaker + BLE remote)',
    short: 'ESP32 (co-processor)',
    chipArg: 'esp32',
    imageChipId: 0,
    bootloaderOffset: 0x1000,
    expectedFlashBytes: 4 * 1024 * 1024,
    defaultBaud: 460800,       // goes through a USB-UART bridge; 921600 is flaky on some bridges
    // The CH340 bridge (notably on macOS's built-in driver, behind hubs) drops the odd byte in long
    // reads at any baud. Backups are therefore read in pieces, each retried on its own.
    readChunkBytes: 256 * 1024,
    usbIds: ['1A86:7523', '1A86:55D3', '1A86:55D4', '10C4:EA60', '0403:6001'],
    notRespondingHint:
      'Unplug and replug USB in the same orientation. If it still fails, try a different USB-C cable.',
  },
};

// USB IDs we are willing to probe. Probing toggles DTR/RTS, which can reset unrelated
// devices (an Arduino, a 3D printer...), so other ports are ignored unless --all-ports.
export const KNOWN_USB_IDS = new Set(Object.values(TARGETS).flatMap((t) => t.usbIds));

export function otherTarget(key) {
  return key === 's3' ? TARGETS.esp32 : TARGETS.s3;
}

// Map an esptool chip description ("ESP32-S3 (QFN56) (revision v0.2)", "ESP32-U4WDH (revision v3.1)",
// "ESP32-D0WD-V3 ...") to a target key, or null for anything else (S2, C3, ...).
export function classifyChipName(name) {
  if (!name) return null;
  const n = name.toUpperCase().trim();
  if (n.startsWith('ESP32-S3')) return 's3';
  if (/^ESP32(-(D0WD|D0WDQ6|D0WDR2|D2WD|S0WD|U4WDH|PICO)[\w-]*)?(\s|\(|$)/.test(n)) return 'esp32';
  return null;
}
