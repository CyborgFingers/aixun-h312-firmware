"""Gun's ESP32-C3 bridge from the Mac: `on` (bridge on + module reset; hold GPIO9 low for the ROM loader),
`off` (bridge off + module reset), `version`. Usage: python -I esp_bridge.py PORT on|off|version"""
import sys, time, serial

def talk(port, data, wait):
    with serial.Serial(port, 115200, timeout=0.1) as s:
        s.reset_input_buffer(); s.write(data); time.sleep(wait)
        return s.read(4096)

if __name__ == "__main__":
    port, cmd = sys.argv[1], sys.argv[2]
    msg = {"on": (b"JC_esp_raw", 1.0), "off": (b"JC_esp_end", 0.5), "version": (b"JC_version\r\n", 0.5)}[cmd]
    print(talk(port, *msg).decode("latin1"))
