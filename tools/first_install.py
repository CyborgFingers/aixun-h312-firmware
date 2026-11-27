"""Install our chip firmware on the H312's ESP32-C3 using AiXun's own update command, so no programming mode is needed.
Run it in macOS Terminal (it asks for the Wi-Fi password without echoing it):
    cd ~/Downloads/bentostation-fw-work/aixun-fw && ../venv/bin/python -I tools/first_install.py [--dry-run] [--saved]
--saved: AiXun's app already has the Wi-Fi network (from an earlier run): nothing is typed.

What it does, all through the gun's USB (bridge build bt23):
 1. serves the firmware from this Mac on port 8070;
 2. turns the gun's bridge on (resets the chip into AiXun's app);
 3. gives AiXun's app the Wi-Fi network and turns Wi-Fi on (record 'T' "ssid;password;4", record 'P' '2');
 4. waits for an IP address, then sends record 0x6640 over TCP to the chip's port 6666 (AiXun's PC-app server):
    kind 2 = "update yourself from this URL". AiXun's app downloads the image, installs it to ota_1 and restarts
    into it. macOS must allow incoming connections for this Python (its firewall is on): click Allow if asked;
 5. turns the bridge off.
AiXun's servers must be blocked on the home DNS first (AdGuard user_rules, done 2026-11-26).
Never sends credential-clearing, bootloader or gun-update commands."""
import getpass, http.server, os, socket, struct, sys, threading, time
import serial

PORT = "SERIAL_PORT"
IMAGE = os.path.expanduser("~/Downloads/bentostation-fw-work/h312-esp/build/h312_esp.bin")
HTTP_PORT = 8070
got = {"requests": []}


def crc8(b):
    c = 0
    for x in b:
        c ^= x
        for _ in range(8):
            c = ((c << 1) ^ 7) & 0xFF if c & 0x80 else (c << 1) & 0xFF
    return c


def frame(t, payload, ch=0):
    n = len(payload) + 8
    f = bytes([t, ch, n & 0xFF, n >> 8, 0, 0, 1]) + payload
    return f + bytes([crc8(f)])


def frames_in(buf):
    out, j = [], 0
    while j + 8 <= len(buf):
        n = buf[j + 2] | buf[j + 3] << 8
        if 8 <= n <= 0x210 and j + n <= len(buf) and buf[j + 1] in (0, 0xAA, 0xBB) and crc8(buf[j:j + n - 1]) == buf[j + n - 1]:
            out.append(buf[j:j + n]); j += n
        else:
            j += 1
    return out


def rec(i, v):
    return bytes([i, len(v)]) + v


def ota_frame(url, size):
    u = url.encode()
    assert len(u) <= 127, "URL must be at most 127 bytes"
    p = bytes([1, 2, len(u)]) + u + struct.pack("<I", size) + b"2.0.0".ljust(16, b"\0") + bytes(16)
    return frame(0x40, p, ch=0x66)


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        got["requests"].append((time.strftime("%H:%M:%S"), self.client_address[0], self.path))
        if self.path != "/h312_esp.bin":
            self.send_error(404); return
        data = open(IMAGE, "rb").read()
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *a):
        pass


def my_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("DNS_IP", 53))
    ip = s.getsockname()[0]
    s.close()
    return ip


def read_for(s, secs):
    buf, t = b"", time.time()
    while time.time() - t < secs:
        buf += s.read(4096)
    return buf


def main():
    dry = "--dry-run" in sys.argv
    size = os.path.getsize(IMAGE)
    data = open(IMAGE, "rb").read(1)
    assert data == b"\xe9" and size <= 0x12C000, "not an app image, or too big for the slot"
    url = f"http://{my_ip()}:{HTTP_PORT}/h312_esp.bin"
    print(f"image {size} bytes, will be served at {url}")
    print("OTA frame:", ota_frame(url, size).hex(" "))
    if dry:
        return
    saved = "--saved" in sys.argv   # AiXun's app already has the network: no need to type it again
    if not saved:
        ssid = input("Wi-Fi network name for the gun: ").strip()
        pwd = getpass.getpass("Wi-Fi password (not shown): ")
        if not ssid or ";" in ssid + pwd:
            sys.exit("network name missing, or ';' in it (AiXun's format can't carry that)")

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", HTTP_PORT), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    s = serial.Serial(PORT, 115200, timeout=0.05)
    try:
        s.reset_input_buffer(); s.write(b"JC_esp_raw")
        boot = read_for(s, 4)
        print("bridge on:", b"JC_esp_raw:ok" in boot, "| chip started:", b"entry 0x" in boot or len(boot) > 100)
        if saved:
            s.write(frame(4, rec(0x50, b"2")))
        else:
            s.write(frame(4, rec(0x54, f"{ssid};{pwd};4".encode()) + rec(0x50, b"2")))
            del pwd
        print("waiting for an IP address (up to 90 s); the update is sent the moment one appears...")
        ip = None
        for _ in range(180):   # its connection can drop after a few seconds: ask every half second
            s.write(frame(1, b"T"))
            for f in frames_in(read_for(s, 0.5)):
                if f[0] == 1 and f[7] == 0x54:
                    v = f[9:9 + f[8]].decode("latin1")
                    if v and v != "ip_lost":
                        ip = v
            if ip:
                break
        if not ip:
            sys.exit("the chip did not get an IP address: check the network name/password; nothing was installed")
        print("chip IP:", ip)
        # The command goes to AiXun's app over TCP port 6666 (its PC-app server), not the UART: the 0x66xx records
        # are dispatched only from that socket (0x420126d2 -> 0x42012600). Reply ending 01 03 00 = accepted.
        t = socket.create_connection((ip, 6666), timeout=5)
        t.sendall(ota_frame(url, size))
        t.settimeout(3)
        try:
            print("command reply:", t.recv(64).hex(" "))
        except OSError:
            print("command reply: none")
        print("update command sent; waiting for the download (up to 3 min)...")
        t = time.time()
        while time.time() - t < 180:
            out = read_for(s, 5)
            if got["requests"]:
                print("  served:", got["requests"][-1])
            if b"ESP-ROM" in out or b"entry 0x" in out:
                print("  the chip restarted (into the new firmware if the download finished)")
                time.sleep(5)
                break
        else:
            print("no restart seen within 3 min")
        print("requests seen:", got["requests"])
    finally:
        s.write(b"JC_esp_end"); time.sleep(0.5)
        print("bridge off:", s.read(200))
        s.close()
        srv.shutdown()


if __name__ == "__main__":
    main()
