"""
epass Discovery Test Device (MicroPython)
==========================================
Usage on bare ESP32 with WS2812 LED:
  1. Burn MicroPython firmware to ESP32
  2. Edit WS2812_PIN below to match your GPIO
  3. Upload: mpremote cp mpy_discovery_test.py :main.py
  4. Reset the device

Behavior:
  - Creates WiFi AP "epass-test" (open, no password)
  - Periodically scans for "epass-" prefix APs
  - WS2812 LED: blue breathing when idle, green flash when main device found
  - Prints discovery log to serial console
"""
import network
import time
from machine import Pin
from neopixel import NeoPixel

# ---------- Config ----------
DEVICE_NAME = "test"
WS2812_PIN = 48      # Change to your GPIO pin number
NUM_LEDS = 1           # Number of WS2812 LEDs
SCAN_INTERVAL_S = 3    # Seconds between scans
# -----------------------------

np = NeoPixel(Pin(WS2812_PIN), NUM_LEDS)

def set_led(r, g, b):
    """Set all LEDs to the same color."""
    for i in range(NUM_LEDS):
        np[i] = (r, g, b)
    np.write()

def rssi_to_text(rssi):
    """Convert RSSI to approximate distance text."""
    if rssi > -40:
        return "immediate (<1m)"
    elif rssi >= -55:
        return "near (1-5m)"
    elif rssi >= -70:
        return "medium (5-20m)"
    elif rssi >= -85:
        return "far (20-50m)"
    else:
        return "unknown (>50m)"

def breathing_blue_step(phase):
    """Compute breathing blue LED value for given phase (0-99)."""
    # Triangle wave: 0→50→99→50→0
    if phase < 50:
        brightness = phase * 5  # 0→250
    else:
        brightness = (99 - phase) * 5  # 250→0
    # Blue with a hint of purple
    r = brightness // 4
    g = 0
    b = brightness
    return (r, g, b)

def main():
    print("=== epass Discovery Test ===")
    print(f"Device: epass-{DEVICE_NAME}")
    print(f"WS2812 on GPIO{WS2812_PIN}")

    # Setup WiFi AP
    ap = network.WLAN(network.AP_IF)
    ap.active(True)
    ap.config(essid=f"epass-{DEVICE_NAME}", authmode=network.AUTH_OPEN)
    print(f"AP started: epass-{DEVICE_NAME}")

    # Setup STA for scanning
    sta = network.WLAN(network.STA_IF)
    sta.active(True)

    phase = 0
    scan_t0 = 0

    print("Scanning for nearby epass devices...")
    print("(Press Ctrl+C to stop)")

    while True:
        # Breathing LED background
        set_led(*breathing_blue_step(phase))
        phase = (phase + 1) % 100

        # Scan every SCAN_INTERVAL_S seconds
        now = time.ticks_ms()
        if time.ticks_diff(now, scan_t0) > SCAN_INTERVAL_S * 1000:
            scan_t0 = now

            try:
                nets = sta.scan()
            except Exception as e:
                print(f"Scan error: {e}")
                time.sleep_ms(100)
                continue

            found_any = False
            for net in nets:
                ssid = net[0].decode() if isinstance(net[0], bytes) else net[0]
                if ssid.startswith("epass-") and DEVICE_NAME not in ssid:
                    rssi = net[3]
                    dist = rssi_to_text(rssi)
                    print(f"  FOUND: {ssid:20s}  RSSI={rssi:4d}  {dist}")
                    found_any = True

            if not found_any:
                print("  (no epass devices found)")

            # Green flash if any device found
            if found_any:
                set_led(0, 255, 0)
                time.sleep_ms(300)
                set_led(0, 0, 0)

        time.sleep_ms(50)

if __name__ == "__main__":
    main()
