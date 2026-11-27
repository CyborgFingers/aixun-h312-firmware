"""Install our H312 chip firmware over AiXun's own PLAIN-HTTP update path (no certificate, no hardware). Run with
python -u so output streams. The chip's stock app (kind=1 of its 0x6640 TCP command on port 6666) downloads an image
over http with Range/resume, checks its MD5 against the digest in the command, writes it to ota_1, and reboots.
    cd ~/Downloads/bentostation-fw-work/aixun-fw && ../venv/bin/python -u -I tools/http_install.py
AiXun's cloud is blocked on the home DNS; the chip already has the Wi-Fi network saved."""
import hashlib, http.server, re, socket, struct, sys, threading, time
sys.path.insert(0, "tools")
import serial
from first_install import frame, frames_in, read_for

PORT = "SERIAL_PORT"
IMG = open("/Users/joshuamcnabbmoss/Downloads/bentostation-fw-work/h312-esp/build/h312_esp.bin", "rb").read()
MAC_IP = socket.gethostbyname(socket.gethostname()) if False else None
HTTP_PORT = 8070


def my_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("DNS_IP", 53)); ip = s.getsockname()[0]; s.close(); return ip


class H(http.server.BaseHTTPRequestHandler):
    def rng(self):
        r = self.headers.get("Range")
        if r and (m := re.match(r"bytes=(\d+)-(\d*)", r)):
            a = int(m.group(1)); b = int(m.group(2)) if m.group(2) else len(IMG) - 1
            return a, min(b, len(IMG) - 1)
        return None

    def do_HEAD(self):
        self.send_response(200); self.send_header("Content-Length", str(len(IMG)))
        self.send_header("Accept-Ranges", "bytes"); self.end_headers()

    def do_GET(self):
        rg = self.rng()
        if rg:
            a, b = rg; body = IMG[a:b + 1]; self.send_response(206)
            self.send_header("Content-Range", f"bytes {a}-{b}/{len(IMG)}")
        else:
            body = IMG; self.send_response(200)
        self.send_header("Content-Length", str(len(body))); self.send_header("Accept-Ranges", "bytes"); self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *a):
        pass


def cmd(url, size, kind, d1, d2):
    u = url.encode()
    return frame(0x40, bytes([1, kind, len(u)]) + u + struct.pack("<I", size) + d1 + d2, ch=0x66)


def get_ip(s):
    s.write(frame(4, bytes([0x50, 1, 0x32])))   # Wi-Fi on
    for _ in range(200):
        s.write(frame(1, b"T"))
        for f in frames_in(read_for(s, 0.5)):
            if f[0] == 1 and f[1] == 0xAA and f[7] == 0x54:
                v = f[9:9 + f[8]].decode("latin1")
                if v and v != "ip_lost":
                    return v
    return None


def main():
    md5 = hashlib.md5(IMG).digest()
    url = f"http://{my_ip()}:{HTTP_PORT}/fw.bin"
    print(f"image {len(IMG)} bytes, md5 {md5.hex()}, serving at {url}", flush=True)
    srv = http.server.ThreadingHTTPServer(("0.0.0.0", HTTP_PORT), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    for attempt in range(1, 8):
        s = serial.Serial(PORT, 115200, timeout=0.05)
        s.reset_input_buffer(); s.write(b"JC_esp_raw"); read_for(s, 3)
        ip = get_ip(s)
        print(f"attempt {attempt}: chip IP = {ip}", flush=True)
        if not ip:
            s.write(b"JC_esp_end"); time.sleep(0.5); s.close(); continue
        t = socket.create_connection((ip, 6666), timeout=5)
        t.sendall(cmd(url, len(IMG), 1, md5, bytes(16)))
        t.settimeout(3)
        try:
            print("  command reply:", t.recv(64).hex(" "), flush=True)
        except OSError:
            print("  no reply", flush=True)
        res, end = "timeout", time.time() + 220
        while time.time() < end:
            out = read_for(s, 3)
            if b"ESP-ROM" in out or b"entry 0x" in out:
                res = "chip rebooted"; break
            if b"JC_boot" in out:
                res = "GUN BOOTLOADER (stop)"; break
        print("  result:", res, flush=True)
        s.write(b"JC_esp_end"); time.sleep(1); s.close()
        if res != "timeout":
            break
    srv.shutdown()


if __name__ == "__main__":
    main()
