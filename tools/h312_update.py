"""Sign and install our H312 chip firmware, without the chip's programming mode.

  python -I h312_update.py sign IMAGE VERSION            writes IMAGE.sig.json (manifest + signature)
  python -I h312_update.py usb IMAGE                     installs over the gun's USB (bridge build bt23)
  python -I h312_update.py lan IMAGE http://<chip-ip>    installs over Wi-Fi (POST /update)
  python -I h312_update.py usb-boot-other                recovery: start the chip's other app slot
  python -I h312_update.py hotspot-password              reads the setup hotspot's password over USB

Signature = ECDSA P-256 over SHA-256(manifest), manifest = sha256(image) | size u32 LE | version (16, NUL-padded):
see h312-esp/main/manifest.h. The private key never leaves ~/Downloads/bentostation-fw-work/h312-keys/."""
import hashlib, json, os, struct, subprocess, sys, time, urllib.request

KEY = os.path.expanduser("~/Downloads/bentostation-fw-work/h312-keys/update_private.pem")
PORT = "SERIAL_PORT"
T_UPDATE = 0x70
CHUNK = 448   # data frame = 8 header/crc + 5 + 448 < 0x200, the gun-side frame limit
RESULTS = ["ok", "busy", "bad signature", "not newer than the running version", "bad size", "flash error",
           "not started", "out of order", "image hash mismatch", "not a valid app image"]


def crc8(b):
    c = 0
    for x in b:
        c ^= x
        for _ in range(8):
            c = ((c << 1) ^ 7) & 0xFF if c & 0x80 else (c << 1) & 0xFF
    return c


def frame(t, payload, ch=0):
    n = len(payload) + 8
    f = bytes([t, ch, n & 0xFF, n >> 8, 0, 0, 1]) + payload   # byte 6 = 1: from the PC
    return f + bytes([crc8(f)])


def manifest(img, version):
    v = version.encode()
    assert len(v) < 16 and all(p.isdigit() for p in version.split(".")) and version.count(".") == 2, "version must be a.b.c"
    return hashlib.sha256(img).digest() + struct.pack("<I", len(img)) + v.ljust(16, b"\0")


def app_desc(img):   # esp_app_desc_t at the start of the first segment (file offset 0x20)
    assert struct.unpack_from("<I", img, 0x20)[0] == 0xABCD5432, "no app description in the image"
    field = lambda off, n: img[0x20 + off:0x20 + off + n].split(b"\0")[0].decode()
    return {"version": field(16, 32), "project": field(48, 32), "idf": field(112, 32)}


def sign(image, version):
    img = open(image, "rb").read()
    assert img[0] == 0xE9 and len(img) <= 0x12C000, "not an app image, or too big for the slot"
    d = app_desc(img)
    # what the chip can't check for itself: an image that fails before app_main is never caught by its guard
    assert d["project"] == "h312_esp", f"not our app: {d['project']}"
    assert d["idf"].startswith("v4.4"), f"built with {d['idf']}: the chip's bootloader is ESP-IDF 4.4.3, build with v4.4"
    assert d["version"] == version, f"the image says {d['version']}, not {version}"
    m = manifest(img, version)
    sig = subprocess.run(["openssl", "dgst", "-sha256", "-sign", KEY], input=m, capture_output=True, check=True).stdout
    out = {"version": version, "size": len(img), "sha256": hashlib.sha256(img).hexdigest(), "sig": sig.hex()}
    json.dump(out, open(image + ".sig.json", "w"), indent=1)
    print("signed", image, version, out["sha256"][:16])
    return out


def load_sig(image):
    s = json.load(open(image + ".sig.json"))
    img = open(image, "rb").read()
    assert hashlib.sha256(img).hexdigest() == s["sha256"] and len(img) == s["size"], "image changed since it was signed"
    return img, s


class Usb:
    def __init__(self):
        import serial
        self.s = serial.Serial(PORT, 115200, timeout=0.05)
        self.s.reset_input_buffer()
        self.s.write(b"JC_esp_raw")
        time.sleep(4)   # the bridge resets the chip; let it start
        self.s.reset_input_buffer()

    def ask(self, payload, wait=3.0):
        self.s.write(frame(T_UPDATE, payload))
        buf, t = b"", time.time()
        while time.time() - t < wait:
            buf += self.s.read(256)
            i = buf.find(bytes([T_UPDATE, 0xAA]))
            if i >= 0 and len(buf) >= i + 14 and crc8(buf[i:i + 13]) == buf[i + 13]:
                op, rc = buf[i + 7], buf[i + 8]
                return rc, struct.unpack("<I", buf[i + 9:i + 13])[0]
        return None, None

    def query(self, t, ids):
        self.s.write(frame(t, ids))
        time.sleep(1)
        return self.s.read(512)

    def close(self):
        self.s.write(b"JC_esp_end")
        time.sleep(0.5)
        print("bridge off:", self.s.read(100))
        self.s.close()


def usb_install(image):
    img, s = load_sig(image)
    u = Usb()
    try:
        rc, _ = u.ask(bytes([1]) + struct.pack("<I", s["size"]) + s["version"].encode().ljust(16, b"\0") +
                      bytes.fromhex(s["sha256"]) + bytes.fromhex(s["sig"]), wait=10)
        if rc != 0:
            sys.exit(f"begin refused: {RESULTS[rc] if rc is not None and rc < len(RESULTS) else rc}")
        at, t0 = 0, time.time()
        while at < len(img):
            rc, nxt = u.ask(bytes([2]) + struct.pack("<I", at) + img[at:at + CHUNK])
            if rc == 0:
                at = nxt
            elif rc == 7 and nxt is not None:
                at = nxt   # out of order: resume where the chip is
            else:
                time.sleep(0.2)   # lost reply: ask again from the same place
            if at % (64 * 1024) < CHUNK:
                print(f"  {at * 100 // len(img)}%  {time.time() - t0:.0f}s", flush=True)
        rc, _ = u.ask(bytes([3]), wait=8)
        print("end:", RESULTS[rc] if rc is not None and rc < len(RESULTS) else rc, "(the chip restarts into it)")
        done = True
    finally:
        if not locals().get("done"):
            u.ask(bytes([5]))   # cancel: the half-written slot is wiped
        u.close()


def lan_install(image, base):
    img, s = load_sig(image)
    req = urllib.request.Request(base.rstrip("/") + "/update", data=img, method="POST",
                                 headers={"X-Sha256": s["sha256"], "X-Version": s["version"], "X-Sig": s["sig"],
                                          "Content-Type": "application/octet-stream"})
    print(urllib.request.urlopen(req, timeout=180).read().decode())


def main():
    a = sys.argv[1:]
    if a[:1] == ["sign"] and len(a) == 3:
        sign(a[1], a[2])
    elif a[:1] == ["usb"] and len(a) == 2:
        usb_install(a[1])
    elif a[:1] == ["lan"] and len(a) == 3:
        lan_install(a[1], a[2])
    elif a == ["usb-boot-other"]:
        u = Usb()
        try:
            rc, _ = u.ask(bytes([4]))
            print("boot other:", RESULTS[rc] if rc is not None and rc < len(RESULTS) else rc)
        finally:
            u.close()
    elif a == ["hotspot-password"]:
        u = Usb()
        try:
            r = u.query(1, b"K")
            i = r.find(bytes([1, 0xAA]))
            print("hotspot H312-setup password:", r[i + 9:i + 9 + r[i + 8]].decode() if i >= 0 else "no answer")
        finally:
            u.close()
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
