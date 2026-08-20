import json
import amisense_hub as ah
import time

# Discover once:
devs = ah.list_devices()
print("Devices:")
for name, ip, port in devs:
    print(f" - {name} @ {ip}:{port}")

# Pick the first device (or match by partial name)
if not devs:
    raise SystemExit("No devices found.")
name, ip, port = devs[0]  # or search devs for the one you want
TARGET = ip                # use IP to avoid a second discovery

tele = ah.get_log(TARGET)
print("\nTelemetry:")
print(json.dumps(tele, indent=2))

print("\nRelay ON ->", ah.relay_on(TARGET))
time.sleep(2)
# print("Relay OFF ->", ah.relay_off(TARGET))
