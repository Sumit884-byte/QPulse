# SPDX-License-Identifier: MIT
import sys
import time
import serial
import serial.tools.list_ports

BAUD = 115200

def find_esp32_port():
    if len(sys.argv) > 1:
        return sys.argv[1]
    ports = list(serial.tools.list_ports.comports())
    for p in ports:
        desc = (p.description or "").lower()
        if any(k in desc for k in ("cp210", "ch340", "usb serial", "uart", "silicon labs")):
            return p.device
    return ports[0].device if ports else None

def main():
    port = find_esp32_port()
    if not port:
        print("[ERROR] No COM port found. Plug in the ESP32 USB cable and retry.")
        sys.exit(1)

    try:
        with serial.Serial(port, BAUD, timeout=1) as ser:
            time.sleep(0.5)
            print(f"[HIL] Connected to ESP32 RFID injector on {port} at {BAUD} baud.")
            print("[HIL] Tap Card 1 (stuck), Card 2 (saturation), or Blue Key Fob (RESET)...")
            while True:
                line = ser.readline().decode("utf-8", errors="ignore").strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("FAULT="):
                    fault = line.split("=", 1)[1]
                    print(f"[HIL -> QPulse] Injecting '{fault}' -> Expect SAFE_STATE + STOP")
                elif line == "RESET":
                    print("[HIL -> QPulse] Technician override -> Clearing latched SAFE_STATE")
                else:
                    print(f"[HIL] Received: {line}")
                sys.stdout.flush()
    except serial.SerialException as err:
        print(f"[ERROR] Could not open {port}: {err}")
        print("[HINT] Close Arduino Serial Monitor first if it is still open.")
        sys.exit(1)
    except KeyboardInterrupt:
        print("\n[HIL] Stopped.")

if __name__ == "__main__":
    main()
