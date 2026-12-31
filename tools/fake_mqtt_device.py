#!/usr/bin/env python3
"""
Zero-dependency MQTT 3.1.1 kamu eszköz szimulátor a Wii-Home automatizmusok élő bemutatásához.
Folyamatosan hullámoztatja a hőmérsékletet (20.4 - 23.6 °C) és a páratartalmat (44 - 58 %),
így ~20-30 mp alatt minden automatizmus-lépcső (BE / KI / ÉS / VAGY / MQTT riasztás / toggle)
láthatóan lefut a WebUI-n.
Használat: python3 tools/fake_mqtt_device.py [host] [port] [user] [pass]
"""
import select
import socket
import struct
import sys
import time

HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 1883
USER = sys.argv[3] if len(sys.argv) > 3 else ""
PASS = sys.argv[4] if len(sys.argv) > 4 else ""


def enc_rem_len(n: int) -> bytes:
    out = bytearray()
    while True:
        b = n % 128
        n //= 128
        if n > 0:
            b |= 0x80
        out.append(b)
        if n == 0:
            break
    return bytes(out)


def enc_str(s: str) -> bytes:
    b = s.encode("utf-8")
    return struct.pack("!H", len(b)) + b


def pkt_connect(client_id: str, user: str = "", password: str = "") -> bytes:
    flags = 0x02  # Clean Session
    payload = enc_str(client_id)
    if user:
        flags |= 0x80
        payload += enc_str(user)
        if password:
            flags |= 0x40
            payload += enc_str(password)
    var_hdr = enc_str("MQTT") + bytes([4, flags]) + struct.pack("!H", 60)
    body = var_hdr + payload
    return bytes([0x10]) + enc_rem_len(len(body)) + body


def pkt_subscribe(pkt_id: int, topic: str) -> bytes:
    body = struct.pack("!H", pkt_id) + enc_str(topic) + bytes([0])
    return bytes([0x82]) + enc_rem_len(len(body)) + body


def pkt_publish(topic: str, message: str, retain: bool = False) -> bytes:
    hdr = 0x30 | (0x01 if retain else 0x00)
    body = enc_str(topic) + message.encode("utf-8")
    return bytes([hdr]) + enc_rem_len(len(body)) + body


def main():
    print(f"[SIM] Csatlakozás a Wii-Home MQTT brókerhez: {HOST}:{PORT} ...")
    sock = socket.create_connection((HOST, PORT), timeout=5)
    sock.sendall(pkt_connect("wii_fake_esp32", USER, PASS))

    connack = sock.recv(4)
    if len(connack) < 4 or connack[0] != 0x20 or connack[3] != 0:
        code = connack[3] if len(connack) >= 4 else -1
        print(f"[SIM HIBA] Bróker elutasította a kapcsolatot (CONNACK kód: {code})")
        return

    print("[SIM] Sikeresen csatlakozva! Feliratkozás: teszt/rele/+/set")
    sock.sendall(pkt_subscribe(1, "teszt/rele/+/set"))

    # Hullamzo ciklus: 20.4 C <-> 23.6 C, 44 % <-> 58 %
    temp = 21.0
    temp_dir = 0.4
    hum = 46.0
    hum_dir = 2.0
    relays = {"1": "off", "2": "off"}
    last_pub = 0.0
    last_ping = time.time()

    for rid, st in relays.items():
        sock.sendall(pkt_publish(f"teszt/rele/{rid}/state", st, retain=True))

    print("[SIM] Szimuláció fut (2 mp-enként lépteti a szenzorokat, Ctrl+C a leállításhoz)...")
    try:
        while True:
            now = time.time()
            if now - last_pub >= 2.0:
                temp = round(temp + temp_dir, 1)
                if temp >= 23.6:
                    temp = 23.6
                    temp_dir = -0.4
                elif temp <= 20.4:
                    temp = 20.4
                    temp_dir = 0.4

                hum = round(hum + hum_dir, 0)
                if hum >= 58.0:
                    hum = 58.0
                    hum_dir = -2.0
                elif hum <= 44.0:
                    hum = 44.0
                    hum_dir = 2.0

                t_str = f"{temp:.1f}"
                h_str = f"{hum:.0f}"
                sock.sendall(pkt_publish("teszt/szenzor/homerseklet", t_str))
                sock.sendall(pkt_publish("teszt/szenzor/paratartalom", h_str))
                print(f"[SIM -> BROKER] Hőmérséklet: {t_str} °C | Páratartalom: {h_str} % | Relé1: {relays['1']} | Relé2: {relays['2']}")
                last_pub = now

            if now - last_ping >= 30.0:
                sock.sendall(b"\xc0\x00")
                last_ping = now

            r, _, _ = select.select([sock], [], [], 0.2)
            if r:
                data = sock.recv(4096)
                if not data:
                    print("[SIM] A bróker bontotta a kapcsolatot.")
                    break
                # Tobb erkezo MQTT PUBLISH csomag feldolgozasa egy csomagbol is
                idx = 0
                while idx + 2 <= len(data):
                    hdr = data[idx]
                    pos = idx + 1
                    rem_len = 0
                    mult = 1
                    while pos < len(data):
                        b = data[pos]
                        pos += 1
                        rem_len += (b & 0x7F) * mult
                        if (b & 0x80) == 0:
                            break
                        mult *= 128
                    end = pos + rem_len
                    if end > len(data):
                        break
                    if (hdr & 0xF0) == 0x30 and pos + 2 <= end:
                        tlen = struct.unpack("!H", data[pos:pos + 2])[0]
                        t_start = pos + 2
                        topic = data[t_start:t_start + tlen].decode("utf-8", errors="ignore")
                        payload = data[t_start + tlen:end].decode("utf-8", errors="ignore").strip()
                        print(f"[BROKER -> SIM] Parancs érkezett: {topic} = {payload}")
                        if topic.startswith("teszt/rele/") and topic.endswith("/set"):
                            rid = topic.split("/")[2]
                            relays[rid] = payload
                            sock.sendall(pkt_publish(f"teszt/rele/{rid}/state", payload, retain=True))
                            print(f"[SIM -> BROKER] Relé {rid} visszaigazolva: {payload}")
                    idx = end
    except KeyboardInterrupt:
        print("\n[SIM] Leállítva.")
    finally:
        try:
            sock.sendall(b"\xe0\x00")
        except OSError:
            pass
        sock.close()


if __name__ == "__main__":
    main()
