from sqlmodel import Session, select
from db.database import engine
from db.models import Device, Blind, Light, Config, DeviceLog, PendingDevice
from connections import manager

import paho.mqtt.client as mqtt
import update
import lock
import threading
import asyncio
import struct
import os

BROKER_HOST = os.getenv("MQTT_BROKER", "mqtt-broker")
BROKER_PORT = int(os.getenv("MQTT_PORT", 1883))
CMD_PING = 0xC3  # the same ping as routers/commands.py, on the command topic tp/<id>/c

client = mqtt.Client()
_loop: asyncio.AbstractEventLoop = None


def _push(event: str, data: dict):
    asyncio.run_coroutine_threadsafe(
        manager.broadcast({"event": event, "data": data}),
        _loop
    )


# --- Payload decoders ---

# Light info: id (3) + version (3) + MAC (2) + power_on (1) + locked (1)
LIGHT_INFO_LEN = 10


def _decode_state_msg(payload: bytes, device_id: str = "") -> tuple[str, str]:
    is_light = device_id[:1] == "L"
    if len(payload) == 1 and payload[0] == 0x01: return "PING", ""
    # Firmware before 2.2.0 sent the will message with stack garbage after 0xFF
    if payload and payload[0] == 0xFF: return "LWT_OFFLINE", "" if len(payload) == 1 else f"{len(payload)}B"
    if len(payload) == 2:
        if is_light: return "STATE", "on" if payload[0] else "off"
        motor_names = {0: "IDLE", 1: "WAITING", 2: "MOVING", 3: "STOPPING"}
        return "STATE", f"pos={payload[0]}% state={motor_names.get(payload[1], payload[1])}"
    if len(payload) >= 15 or (is_light and len(payload) >= LIGHT_INFO_LEN):
        return "DEVICE_INFO", f"{len(payload)}B"
    return "UNKNOWN", ""


RESET_REASONS = {
    0: "power on",
    1: "hardware watchdog",
    2: "exception",
    3: "software watchdog",
    4: "software restart",
    5: "deep sleep wake",
    6: "external reset",
}


def _decode_log_msg(payload: bytes) -> tuple[str, str]:
    if not payload: return "UNKNOWN", ""
    code = payload[0]
    if code == 0x01:
        if len(payload) >= 2: return "BOOT", RESET_REASONS.get(payload[1], f"reason={payload[1]}")
        return "BOOT", "chip rebooted"
    if code == 0x20: return "MQTT_CONNECTED", "MQTT reconnected"
    if code == 0x30 and len(payload) >= 3:
        total = struct.unpack_from('<H', payload, 1)[0]
        return "FLASH_WRITE", f"total={total}"
    return f"LOG_0x{code:02X}", ""


def _decode_incoming(topic_parts: list, payload: bytes) -> tuple[str, str]:
    suffix = topic_parts[2] if len(topic_parts) > 2 else ""
    if suffix == "s": return _decode_state_msg(payload, topic_parts[1] if len(topic_parts) > 1 else "")
    if suffix == "l": return _decode_log_msg(payload)
    return suffix.upper(), ""


def _decode_outgoing(topic: str, payload: bytes) -> tuple[str, str]:
    parts = topic.split("/")
    suffix = parts[-1] if parts else ""
    if suffix == "c":
        if not payload: return "EMPTY", ""
        cmd = payload[0]
        if len(parts) > 1 and parts[1][:1] == "L":
            if cmd <= 100: return ("ON" if cmd else "OFF"), ""
            names = {0xC0: "ON", 0xC1: "OFF", 0xC2: "TOGGLE", 0xC3: "PING", 0xC4: "GET_STATE"}
            return names.get(cmd, f"CMD_0x{cmd:02X}"), ""
        if cmd <= 100: return "SET_POSITION", f"pos={cmd}%"
        names = {0xC0: "UP", 0xC1: "DOWN", 0xC2: "STOP", 0xC3: "PING", 0xC4: "GET_STATE"}
        return names.get(cmd, f"CMD_0x{cmd:02X}"), ""
    if suffix == "a":
        if not payload: return "EMPTY", ""
        cmd = payload[0]
        names = {
            0xA0: "OTA", 0xA1: "REBOOT", 0xA2: "RESET_MEM",
            0xA3: "GET_INFO", 0xA4: "SET_POS", 0xA5: "SET_PREFS", 0xA6: "SET_LOCK"
        }
        detail = ""
        if cmd == 0xA0 and len(payload) >= 4:
            detail = f"v{payload[1]}.{payload[2]}.{payload[3]}"
        elif cmd == 0xA6 and len(payload) >= 2:
            detail = "lock" if payload[1] else "unlock"
        elif cmd == 0xA4 and len(payload) >= 3:
            detail = f"pos={struct.unpack_from('<H', payload, 1)[0]}"
        return names.get(cmd, f"ADMIN_0x{cmd:02X}"), detail
    return suffix.upper(), ""


def _log_message(device_id: str, direction: str, topic: str, payload: bytes, event_label: str, event_detail: str = ""):
    try:
        entry = DeviceLog(
            device_id=device_id,
            direction=direction,
            topic=topic,
            payload_hex=payload.hex().upper() if payload else "",
            event_label=event_label,
            event_detail=event_detail,
        )
        with Session(engine) as session:
            session.add(entry)
            session.commit()
            session.refresh(entry)

        _push("device_log", {
            "id": entry.id,
            "device_id": device_id,
            "timestamp": entry.timestamp.isoformat(),
            "direction": direction,
            "topic": topic,
            "payload_hex": entry.payload_hex,
            "event_label": event_label,
            "event_detail": event_detail,
        })
    except Exception as e:
        print(f"[MQTT] Error saving log entry: {e}")


# --- MQTT handlers ---

def on_connect(client, userdata, flags, rc):
    if rc != 0:
        print(f"[MQTT] Connection error. Code: {rc}")
    else:
        print("[MQTT] Connected to broker")
        client.subscribe("tp/#")
        client.subscribe("def/#")
        _ping_known_devices()


def _ping_known_devices():
    """A switch tells the API it's back with its BOOT/MQTT_CONNECTED log. If it reconnected to
    the broker before the API subscribed (a restart of either, a deploy), that log reached nobody
    and it looked offline until its next message, or was marked offline by a retained LWT. So on
    every connection each known switch is asked; the ones that answer are online again."""
    with Session(engine) as session:
        ids = [device.id for device in session.exec(select(Device)).all()]
    for device_id in ids:
        publish(f"tp/{device_id}/c", bytes([CMD_PING]))
    if ids:
        print(f"[MQTT] Pinged {len(ids)} known devices")


def on_message(client, userdata, message):
    topic = message.topic.split("/")
    payload = message.payload

    if len(topic) < 3: return

    device_id = topic[1]

    # A switch without an ID goes by the last 4 hex digits of its MAC: as soon as it says
    # anything it shows up as pending, ready to be placed from the control panel
    if topic[0] in ("tp", "def") and _is_unconfigured(device_id):
        _register_pending(device_id)

    # Log incoming state and chip-log messages (skip echoed commands/admin)
    if topic[0] in ("tp", "def") and device_id != "a" and topic[2] in ("s", "l"):
        label, detail = _decode_incoming(topic, payload)
        _log_message(device_id, "rx", message.topic, payload, label, detail)

    # BOOT or MQTT_CONNECTED log — the device just (re)connected, after its LWT if there was one
    if topic[0] == "tp" and topic[2] == "l" and payload[:1] in (b"\x01", b"\x20"):
        _update_online(device_id, online=True)
        _push("device_online", {"id": device_id})
        _resend_lock(device_id)
        return

    if topic[2] != "s": return  # Stop here for /l and other non-state topics
    if len(payload) == 0: return

    # DeviceID announcement
    if len(payload) == 1 and payload[0] == 0x01 and update.is_active():
        update.handle_announcement(device_id)
        return

    # LWT — device disconnected unexpectedly (any length, see _decode_state_msg)
    if payload[0] == 0xFF:
        _update_online(device_id, online=False)
        _push("device_offline", {"id": device_id})
        return

    # Ping — device is alive
    if len(payload) == 1 and payload[0] == 0x01:
        _update_online(device_id, online=True)
        _push("device_online", {"id": device_id})
        return

    # Light state: on (100) or off (0), and a byte kept at 0
    if len(payload) == 2 and device_id[0] == "L":
        _update_light_state(device_id, on=payload[0] > 0)
        _push("device_state", {"id": device_id, "state": {"on": payload[0] > 0}})
        return

    # Light info
    if len(payload) >= LIGHT_INFO_LEN and device_id[0] == "L":
        try:
            unpacked = struct.unpack("<BBB3s2sBB", payload[:LIGHT_INFO_LEN])
        except struct.error as e:
            print(f"Error decodificando payload de {device_id}: {e}")
            return
        info = {
            "id": f"{chr(unpacked[0])}{unpacked[1]:02d}{unpacked[2]:02d}",
            "hardware": {
                "mac":              unpacked[4].hex(':'),
                "firmware_version": unpacked[3].hex('.'),
            },
            "prefs":  {"power_on": unpacked[5]},
            "locked": unpacked[6] == 1,
        }
        _update_device_info(device_id, info)
        _push("device_info", info)
        return

    # State update — position + motor state
    if len(payload) == 2:
        _update_state(device_id, position=payload[0], motor_state=payload[1])
        state = {
            "id" : device_id,
            "state" : {
                "position": payload[0],
                "motor_state": payload[1]
            }
        }
        _push("device_state", state)

    if len(payload) >= 15:

        try:

            unpacked = struct.unpack("<BBB3s2sHHH?", payload[:15])

            info = {
                "id": f"{chr(unpacked[0])}{unpacked[1]:02d}{unpacked[2]:02d}",

                "hardware" : {
                    "mac"                  : unpacked[4].hex(':'),
                    "firmware_version"     : unpacked[3].hex('.'),
                },

                "prefs": {
                    "up_time"          : unpacked[5],
                    "down_time"        : unpacked[6],
                    "down_pos"         : unpacked[7],
                    "inverted_relays"  : unpacked[8]
                }
            }

            # Firmware 2.3.0 appends the lock state
            if len(payload) >= 16:
                info["locked"] = payload[15] == 1

            _update_device_info(device_id, info)
            _push("device_info", info)

        except struct.error as e:
            print(f"Error decodificando payload de {device_id}: {e}")



def _is_unconfigured(device_id: str) -> bool:
    return len(device_id) == 4 and all(c in "0123456789ABCDEF" for c in device_id)


def _same_mac(stored: str, short: str) -> bool:
    # Devices keep "E95C" when set up and "e9:5c" once their info arrives
    return stored.replace(":", "").upper() == short


def _register_pending(mac: str):
    with Session(engine) as session:
        if session.get(PendingDevice, mac): return
        # Just set up: it still talks under its old name for the 3 s before it reboots
        if any(_same_mac(d.mac, mac) for d in session.exec(select(Device)).all()): return
        session.add(PendingDevice(mac=mac))
        session.commit()
    print(f"[MQTT] New switch {mac} waiting to be set up")
    _push("device_pending", {"mac": mac})


def _update_online(device_id: str, online: bool):
    from datetime import datetime
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        if not device:
            return
        device.online = online
        if online:
            device.last_seen = datetime.now()
        session.add(device)
        session.commit()


def _update_state(id: str, position: int, motor_state: int):
    from datetime import datetime
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == id)).first()
        if not device:
            print("LOG: Device to update state was not found")
            return

        device.online = True
        device.last_seen = datetime.now()

        if device.id[0] == "B":
            blind = session.exec(select(Blind).where(Blind.id == id)).first()
            blind.position = position
            blind.motor_state = motor_state
            session.add(blind)

        session.add(device)
        session.commit()


def _update_light_state(id: str, on: bool):
    from datetime import datetime
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == id)).first()
        light  = session.exec(select(Light).where(Light.id == id)).first()
        if not device or not light:
            print("LOG: Light to update state was not found")
            return
        device.online = True
        device.last_seen = datetime.now()
        light.on = on
        session.add(device)
        session.add(light)
        session.commit()


def _reconcile_lock(device_id: str, row, info: dict):
    """The admin's choice wins: a switch that disagrees (it missed the command while
    offline, or its storage was wiped) is sent the lock again"""
    if "locked" not in info: return
    if info["locked"] != row.locked:
        publish(f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if row.locked else 0]))
    else:
        push_lock(device_id, row.locked, confirmed=True)


def _update_device_info(device_id: str, info: dict):
    light_locked = None
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        if not device:
            print("LOG: Device to update its info was not found")
            return

        device.firmware_version = info["hardware"]["firmware_version"]
        device.mac = info["hardware"]["mac"]

        if device.id[0] == "B":
            blind        = session.exec(select(Blind).where(Blind.id == device_id)).first()
            device_prefs = info["prefs"]

            config       = session.get(Config, 1)
            config_prefs = (
                config.devices.get("blinds", {}).get(device_id, {}).get("prefs", {})
                if config and config.devices else {}
            )

            if config_prefs and any(config_prefs.get(k) != device_prefs.get(k) for k in config_prefs):
                try:
                    payload = struct.pack('<HHH?',
                        config_prefs['up_time'], config_prefs['down_time'],
                        config_prefs['down_pos'], config_prefs['inverted_relays']
                    )
                    publish(f"tp/{device_id}/a", bytes([0xA5]) + payload)
                except (KeyError, struct.error) as e:
                    print(f"[MQTT] Drift correction failed for {device_id}: {e}")

            _reconcile_lock(device_id, blind, info)

            blind.up_time        = device_prefs["up_time"]
            blind.down_time      = device_prefs["down_time"]
            blind.down_pos       = device_prefs["down_pos"]
            blind.inverted_relays = device_prefs["inverted_relays"]
            session.add(blind)

        elif device.id[0] == "L":
            light = session.exec(select(Light).where(Light.id == device_id)).first()
            if light:
                light.power_on = info["prefs"]["power_on"]
                session.add(light)
                light_locked = light.locked

        session.add(device)
        session.commit()

    # After the commit: publishing logs the message, which needs the database unlocked
    if device_id[0] == "L" and light_locked is not None:
        _reconcile_lock(device_id, Light(id=device_id, locked=light_locked), info)


def push_lock(device_id: str, locked: bool, confirmed: bool):
    _push("device_lock", {"id": device_id, "locked": locked, "confirmed": confirmed})


def _resend_lock(device_id: str):
    """A lock or unlock sent while the switch was offline is lost (MQTT QoS 0, not retained),
    so it's sent again whenever the switch reconnects. The switch answers with its info."""
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        row    = lock.lockable(device_id, session)
        if not device or not row or not lock.supports_lock(device_id, device.firmware_version): return
        locked = row.locked
    publish(f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if locked else 0]))


def publish(topic: str, payload: bytes):
    parts = topic.split("/")
    if len(parts) == 3 and parts[0] in ("tp", "def") and parts[1] != "a":
        label, detail = _decode_outgoing(topic, payload)
        _log_message(parts[1], "tx", topic, payload, label, detail)
    client.publish(topic, payload)


def setup(loop: asyncio.AbstractEventLoop):
    global _loop
    _loop = loop

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(BROKER_HOST, BROKER_PORT)

    thread = threading.Thread(target=client.loop_forever)
    thread.daemon = True
    thread.start()
