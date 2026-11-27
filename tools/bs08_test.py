"""Pretend to be BentoStation (an AiXun BS08 hub) from the Mac: find the H31x gun, connect to its stock service
0x00EE, say hello on EE02, then read EE01 and show the link state ('0') and status ('9') records. The gun asks to
confirm "BS08 connecting" on its screen the first time. Only records '0' and '9' are decoded: the others can hold the
gun's Wi-Fi password, so they are never printed. Mirrors BentoStation v0.10 gun_proto.cpp.
Usage: python -I bs08_test.py [seconds to watch, default 90]
       python -I bs08_test.py cmd     (setpoint, fan, sleep/wake commands; restores the setpoints)"""
import asyncio, struct, sys
from bleak import BleakClient, BleakScanner

EE01 = "0000ee01-0000-1000-8000-00805f9b34fb"   # gun state, read
EE02 = "0000ee02-0000-1000-8000-00805f9b34fb"   # records to the gun, write
TEST_ID = "BS08_0A0B0C0D0E0F"                   # 17 chars like a real BS08; fixed so the gun remembers one entry


def hello():
    return b"1" + bytes([17]) + TEST_ID.encode() + b"0\x01\x01"


def parse(p):
    """-> (linked or None, status dict or None, raw '9' bytes or None)"""
    linked = status = raw9 = None
    i = 0
    while i + 2 <= len(p):
        tag, n = p[i], p[i + 1]
        if i + 2 + n > len(p):
            break
        v = p[i + 2:i + 2 + n]
        if tag == ord("0") and n >= 1:
            linked = v[0] == 2
        elif tag == ord("9"):
            raw9 = v
            if n == 12 and v[0] == 1:
                _, wifi, busy, power, temp, fan, set_t, set_f = struct.unpack("<BBBBhhhh", v)
                heat = "standby" if not busy else ("heating" if power else "cooling")
                status = dict(heat=heat, temp=temp, set_temp=set_t, fan=fan, set_fan=set_f, power=power)
        i += 2 + n
    return linked, status, raw9


async def status(c):
    for _ in range(30):
        linked, st, _ = parse(bytes(await c.read_gatt_char(EE01)))
        if linked and st:
            return st
        await asyncio.sleep(1)
    raise SystemExit("not linked: agree on the gun's screen, then run again")


async def send(c, label, rec, check=None):
    await c.write_gatt_char(EE02, rec, response=True)
    await asyncio.sleep(1.5)
    st = await status(c)
    ok = "" if check is None else ("  OK" if check(st) else "  NOT APPLIED")
    print(f"{label:24} -> set_temp={st['set_temp']} set_fan={st['set_fan']} heat={st['heat']}{ok}", flush=True)


async def command_test(c):
    """Setpoint and sleep/wake commands only: none heats a handle that is in its holder. Restores the setpoints."""
    st0 = await status(c)
    t0, f0 = st0["set_temp"], st0["set_fan"]
    t1, f1 = (t0 + 10 if t0 + 10 <= 500 else t0 - 10), (f0 + 5 if f0 + 5 <= 100 else f0 - 5)
    print(f"start: set_temp={t0} set_fan={f0} heat={st0['heat']}")
    await send(c, f"temp {t1} (3C)", bytes([0x3C, 2]) + struct.pack("<h", t1), lambda s: s["set_temp"] == t1)
    await send(c, f"fan {f1} (3D)", bytes([0x3D, 1, f1]), lambda s: s["set_fan"] == f1)
    await send(c, "sleep (40 24)", bytes([0x40, 1, 0x24]))
    await send(c, "wake (40 13)", bytes([0x40, 1, 0x13]))
    await send(c, f"restore temp {t0}", bytes([0x3C, 2]) + struct.pack("<h", t0), lambda s: s["set_temp"] == t0)
    await send(c, f"restore fan {f0}", bytes([0x3D, 1, f0]), lambda s: s["set_fan"] == f0)


async def main(watch_s, test_cmds=False):
    print("scanning 10 s for the gun...")
    found = await BleakScanner.discover(timeout=10, return_adv=True)
    guns = [(d, a) for d, a in found.values()
            if (d.name or "").startswith("H31") and len(d.name) > 3 and d.name[3].isdigit()]
    print(f"heard {len(found)} devices; guns: {[(d.name, a.rssi) for d, a in guns]}")
    if not guns:
        return
    dev = max(guns, key=lambda g: g[1].rssi)[0]
    async with BleakClient(dev, timeout=15) as c:
        print("connected to", dev.name, "mtu", c.mtu_size)
        svc = [s.uuid for s in c.services]
        print("services:", svc)
        await c.write_gatt_char(EE02, hello(), response=True)
        print("hello sent as", TEST_ID, "- confirm on the gun's screen if it asks")
        if test_cmds:
            await command_test(c)
            return
        last = None
        for _ in range(int(watch_s)):
            linked, status, raw9 = parse(bytes(await c.read_gatt_char(EE01)))
            line = f"linked={linked} " + (str(status) if status else f"raw9={raw9.hex() if raw9 else None}")
            if line != last:
                print(line, flush=True)
                last = line
            await asyncio.sleep(1)


if __name__ == "__main__":
    if sys.argv[1:2] == ["cmd"]:
        asyncio.run(main(0, test_cmds=True))
    else:
        asyncio.run(main(float(sys.argv[1]) if len(sys.argv) > 1 else 90))
