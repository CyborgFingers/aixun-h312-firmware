#!/usr/bin/env python3
"""Ask the H312 gun's ESP32-C3 wireless module something, through the gun's USB passthrough, and check the answer.

The gun (firmware bt21 or later) forwards `JC_to_esp32:<frame>\r\n` to the module and sends the module's next reply
back as `JC_from_esp32:<frame>\r\n`. Frames: [type][channel][u16 LE len][0][0][byte6][payload][CRC-8 poly 0x07].
Replies are checked (prefix, length field, CRC) and the query is resent up to --tries times: a USB packet is
occasionally lost between the gun and Windows (seen once in 10: exactly one 62-byte packet missing).

Only commands known to be read-only are allowed unless --allow-write is given (some module commands change Wi-Fi
credentials or radio state). The gun sits on COM4 of the bench PC, reached over SSH.

  python3 -I tools/esp_query.py version
  python3 -I tools/esp_query.py wifi-scan
  python3 -I tools/esp_query.py raw --type 2 --payload 51          (BLE on/off state)
"""
import argparse, base64, re, subprocess, sys

HOST, PORT = "user@WINDOWS_PC", "COM4"
NAMED = {                                   # read-only, from AiXun's PC client (AiXUN.exe) and the gun firmware
    "version":   (1, "50"),                 # module firmware version  -> 'P' record
    "ip":        (1, "54"),                 # IP address or "ip_lost"
    "status":    (2, "54505153"),           # T(ssid;password;auth) P(wifi) Q(ble) S(ap) records  ! shows the stored password
    "wifi":      (2, "50"), "ble": (2, "51"), "ap": (2, "53"),
    "wifi-scan": (1, "60" + b"abcdefghijklmno".hex()),   # nearby (or last-seen) networks
    "saved":     (2, "60" + b"abcdefghijklmno".hex()),   # networks the module remembers
}
READ_ONLY = {(t, p) for t, p in NAMED.values()}
WRITES = {                                  # change module state; need --allow-write. Reversible, no credentials touched
    "wifi-on":  (4, "500132"),              # WiFi radio on   (AiXun PC client: type 4, record 'P', '2')
    "wifi-off": (4, "500131"),              # WiFi radio off  (record 'P', '1'); the gun also forces this at boot
}
NAMED.update(WRITES)


def crc8(b):
    c = 0
    for x in b:
        c ^= x
        for _ in range(8):
            c = ((c << 1) ^ 7) & 0xFF if c & 0x80 else (c << 1) & 0xFF
    return c


def frame(typ, payload, byte6=1):
    f = bytes([typ, 0]) + (len(payload) + 8).to_bytes(2, "little") + bytes([0, 0, byte6]) + payload
    return f + bytes([crc8(f)])


PS = r"""
$p = New-Object System.IO.Ports.SerialPort '%(port)s',115200,'None',8,'One'
$p.DtrEnable=$true; $p.RtsEnable=$true; $p.ReadBufferSize=65536
$p.Open(); Start-Sleep -Milliseconds 300; $p.DiscardInBuffer()
$hex='%(hex)s'
[byte[]]$fr = for ($i=0; $i -lt $hex.Length; $i+=2) { [Convert]::ToByte($hex.Substring($i,2),16) }
[byte[]]$msg = [Text.Encoding]::ASCII.GetBytes('JC_to_esp32:') + $fr + [byte[]](13,10)
$sw = [Diagnostics.Stopwatch]::StartNew(); $p.Write($msg, 0, $msg.Length)
$all = New-Object System.Collections.Generic.List[byte]; $last = 0
while ($sw.ElapsedMilliseconds -lt %(wait)d) {
  $n = $p.BytesToRead
  if ($n -gt 0) { $b = New-Object byte[] $n; $r = $p.Read($b,0,$n); $all.AddRange([byte[]]$b[0..($r-1)]); $last = $sw.ElapsedMilliseconds }
  elseif ($all.Count -gt 0 -and $sw.ElapsedMilliseconds - $last -gt 300) { break }
  Start-Sleep -Milliseconds 5 }
"HEX:" + (($all.ToArray() | ForEach-Object { $_.ToString('x2') }) -join '')
$p.Close()
"""


def ask(fr, wait_ms):
    script = PS % {"port": PORT, "hex": fr.hex(), "wait": wait_ms}
    enc = base64.b64encode(script.encode("utf-16-le")).decode()
    out = subprocess.run(["ssh", "-o", "ConnectTimeout=12", HOST, "powershell -NoProfile -EncodedCommand " + enc],
                         capture_output=True, text=True, timeout=wait_ms / 1000 + 60).stdout
    m = re.search(r"HEX:([0-9a-f]*)", out)
    return bytes.fromhex(m.group(1)) if m else b""


def check(raw):
    """-> (frame, problem or None)"""
    if not raw.startswith(b"JC_from_esp32:"):
        return None, "no JC_from_esp32 prefix (%d bytes)" % len(raw)
    end = raw.find(b"\r\n", 14)
    while end != -1 and end - 14 < 9:
        end = raw.find(b"\r\n", end + 1)
    f = raw[14:]
    if len(f) < 10:
        return None, "too short"
    n = f[2] | f[3] << 8
    if len(f) < n + 2 or f[n:n + 2] != b"\r\n":
        return None, "length field %d, got %d bytes" % (n, len(f) - 2)
    f = f[:n]
    if crc8(f[:-1]) != f[-1]:
        return None, "CRC mismatch"
    return f, None


def show(f):
    typ, ch, p = f[0], f[1], f[7:-1]
    print("reply: type %d, channel %#04x, %d bytes, CRC ok" % (typ, ch, len(f)))
    if typ == 1 and p[:1] in (b"P", b"T") and len(p) >= 2:            # 'P' version / 'T' ip: [tag][len][string]
        print("  %s = %r" % (chr(p[0]), p[2:2 + p[1]].decode("utf-8", "replace")))
        return
    i, scan = 0, typ in (1, 2) and p[:1] and 0x60 <= p[0] <= 0x7F
    while i + 2 <= len(p):
        tag, ln = p[i], p[i + 1]
        body = p[i + 2:i + 2 + ln]
        if scan and typ == 2 and b";" in body:                       # saved networks: "ssid;password;auth"
            print("  saved: %r" % body.decode("utf-8", "replace"))
        elif scan and body:
            k = body[0]; ssid = body[1:1 + k].decode("utf-8", "replace"); rest = body[1 + k:]
            print("  %-28r code %-6s tail %s" % (ssid, rest[:6].decode("ascii", "replace"), rest[6:].hex(" ")))
        else:
            print("  %s (%#04x) = %r" % (chr(tag) if 32 <= tag < 127 else "?", tag, body.decode("utf-8", "replace")))
        i += 2 + ln


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=sorted(NAMED) + ["raw"])
    ap.add_argument("--type", type=int); ap.add_argument("--payload", default="")
    ap.add_argument("--byte6", type=int, default=1, help="1 as AiXun's PC client sends (the gun itself sends 0)")
    ap.add_argument("--wait", type=int, default=4000, help="ms to wait for a reply")
    ap.add_argument("--tries", type=int, default=3)
    ap.add_argument("--allow-write", action="store_true", help="permit commands not known to be read-only")
    a = ap.parse_args()
    typ, hexp = NAMED[a.what] if a.what != "raw" else (a.type, a.payload)
    if typ is None:
        sys.exit("raw needs --type and --payload")
    if (typ, hexp.lower()) not in READ_ONLY and not a.allow_write:
        sys.exit("refusing: type %d payload %s is not a known read-only command (use --allow-write)" % (typ, hexp))
    fr = frame(typ, bytes.fromhex(hexp), a.byte6)
    print("sending JC_to_esp32: " + fr.hex(" "))
    for t in range(1, a.tries + 1):
        f, problem = check(ask(fr, a.wait))
        if f is not None:
            show(f)
            return 0
        print("  try %d: %s — resending" % (t, problem))
    print("no valid reply after %d tries" % a.tries)
    return 1


if __name__ == "__main__":
    assert crc8(b"123456789") == 0xF4                     # CRC-8/SMBUS check value
    assert frame(1, b"\x50", 0).hex() == "01000900000000" "50c2"   # the gun's own version query
    assert frame(1, b"\x50", 1).hex().endswith("01" "50d7")         # AiXun PC client form
    sys.exit(main())
