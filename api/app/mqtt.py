from sqlmodel import Session, select
from db.database import engine
from db.models import Device, Blind, Light, SwitchChannel, Config, DeviceLog, PendingDevice, Scene
from connections import manager

import paho.mqtt.client as mqtt
import update
import lock
import lights as lights_mod
import scenes as scenes_mod
import threading
import asyncio
import struct
import time
import os

BROKER_HOST = os.getenv("MQTT_BROKER", "mqtt-broker")
BROKER_PORT = int(os.getenv("MQTT_PORT", 1883))
CMD_PING = 0xC3  # the same ping as routers/commands.py, on the command topic tp/<id>/c
CMD_STATE = 0xC4
CMD_RESET_MEM = 0xA2
CMD_GET_INFO = 0xA3
EVT_SCENE = 0x01
_UNKNOWN_RESET_COOLDOWN = 15.0  # seconds between auto-resets for the same unregistered ID
_PINS_SYNC_COOLDOWN = 15.0      # seconds between SET_PINS reboots for the same switch
_INFO_REQ_COOLDOWN = 5.0        # seconds between unsolicited GET_INFO reconciliation requests
_last_unknown_reset: dict[str, float] = {}
_last_pins_sync: dict[str, float] = {}
_last_info_req: dict[str, float] = {}
_config_synced: dict[str, bool] = {}

client = mqtt.Client()
_loop: asyncio.AbstractEventLoop = None


def is_config_synced(device_id: str) -> bool:
    return bool(_config_synced.get(device_id, False))


def _set_config_synced(device_id: str, synced: bool):
    prev = _config_synced.get(device_id)
    _config_synced[device_id] = synced
    if prev != synced:
        _push("device_sync", {"id": device_id, "config_synced": synced})


def mark_config_dirty(device_id: str):
    _set_config_synced(device_id, False)


# When each switch last sent its BOOT log, so a bulk OTA knows the new image really started
_last_boot: dict[str, float] = {}


def last_boot(device_id: str) -> float:
    return _last_boot.get(device_id, 0.0)


def _push(event: str, data: dict):
    if _loop is None:
        return
    asyncio.run_coroutine_threadsafe(
        manager.broadcast({"event": event, "data": data}),
        _loop
    )


# --- Payload decoders ---

# Light info v1: id (3) + version (3) + MAC (2) + power_on0 (1) + locked (1) = 10 B
# Light info v2: v1 (10) + channels (1) + ChannelBinding[2] (12) = 23 B
# Light info v3: v2 (23) + BoardPins (10) + sceneId[2] (2) = 35 B
LIGHT_INFO_LEN    = 10
LIGHT_INFO_V2_LEN = 23
LIGHT_INFO_V3_LEN = 35


def _decode_state_msg(payload: bytes, device_id: str = "") -> tuple[str, str]:
    is_light = lights_mod.is_light_switch(device_id)
    if len(payload) == 1 and payload[0] == 0x01: return "PING", ""
    # Firmware before 2.2.0 sent the will message with stack garbage after 0xFF
    if payload and payload[0] == 0xFF: return "LWT_OFFLINE", "" if len(payload) == 1 else f"{len(payload)}B"
    if len(payload) == 2:
        if is_light: return "STATE", "on" if payload[0] else "off"
        motor_names = {0: "IDLE", 1: "WAITING", 2: "MOVING", 3: "STOPPING"}
        return "STATE", f"pos={payload[0]}% state={motor_names.get(payload[1], payload[1])}"
    if is_light and len(payload) == 4:
        s0 = "on" if payload[0] else "off"
        s1 = "on" if payload[1] else "off"
        return "STATE", f"ch0={s0} ch1={s1} lock=0x{payload[2]:02X}"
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


def _decode_event_msg(payload: bytes) -> tuple[str, str]:
    if len(payload) >= 3 and payload[0] == EVT_SCENE:
        return "SCENE", f"ch{payload[1]} -> scene #{payload[2]}"
    return "EVENT", payload.hex().upper()


def _decode_incoming(topic_parts: list, payload: bytes) -> tuple[str, str]:
    suffix = topic_parts[2] if len(topic_parts) > 2 else ""
    if suffix == "s": return _decode_state_msg(payload, topic_parts[1] if len(topic_parts) > 1 else "")
    if suffix == "l": return _decode_log_msg(payload)
    if suffix == "e": return _decode_event_msg(payload)
    return suffix.upper(), ""


def _decode_outgoing(topic: str, payload: bytes) -> tuple[str, str]:
    parts = topic.split("/")
    suffix = parts[-1] if parts else ""
    if suffix == "c":
        if not payload: return "EMPTY", ""
        cmd = payload[0]
        if len(parts) > 1 and lights_mod.is_light_switch(parts[1]):
            ch_suffix = f" ch{payload[1]}" if len(payload) >= 2 else ""
            if cmd <= 100: return ("ON" if cmd else "OFF"), ch_suffix.strip()
            names = {0xC0: "ON", 0xC1: "OFF", 0xC2: "TOGGLE", 0xC3: "PING", 0xC4: "GET_STATE"}
            return names.get(cmd, f"CMD_0x{cmd:02X}"), ch_suffix.strip()
        if cmd <= 100: return "SET_POSITION", f"pos={cmd}%"
        names = {0xC0: "UP", 0xC1: "DOWN", 0xC2: "STOP", 0xC3: "PING", 0xC4: "GET_STATE"}
        return names.get(cmd, f"CMD_0x{cmd:02X}"), ""
    if suffix == "a":
        if not payload: return "EMPTY", ""
        cmd = payload[0]
        names = {
            0xA0: "OTA", 0xA1: "REBOOT", 0xA2: "RESET_MEM",
            0xA3: "GET_INFO", 0xA4: "SET_POS", 0xA5: "SET_PREFS", 0xA6: "SET_LOCK",
            0xA7: "SET_CHANNEL", 0xA8: "SET_PINS", 0xA9: "SET_SCENES",
        }
        detail = ""
        if cmd == 0xA0 and len(payload) >= 4:
            detail = f"v{payload[1]}.{payload[2]}.{payload[3]}"
        elif cmd == 0xA5 and len(parts) > 1 and lights_mod.is_light_switch(parts[1]):
            if len(payload) == 13:
                detail = "2ch prefs"
            elif len(payload) == 2:
                detail = f"power_on={payload[1]}"
        elif cmd == 0xA6 and len(payload) >= 2:
            action = "lock" if payload[1] else "unlock"
            detail = f"{action} ch{payload[2]}" if len(payload) >= 3 else action
        elif cmd == 0xA4 and len(payload) >= 3:
            detail = f"pos={struct.unpack_from('<H', payload, 1)[0]}"
        elif cmd == 0xA7 and len(payload) >= 8:
            b = lights_mod.unpack_channel_binding(payload[2:8])
            detail = f"ch{payload[1]} -> {b['light_id'] or 'none'} role={b['role']}"
        elif cmd == 0xA8:
            detail = f"preset={payload[1]}" if len(payload) == 2 else f"{len(payload)-1}B"
        elif cmd == 0xA9 and len(payload) >= 3:
            detail = f"ch0=#{payload[1]} ch1=#{payload[2]}"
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
    every connection each known switch is asked; light switches also report state and info."""
    with Session(engine) as session:
        ids = [device.id for device in session.exec(select(Device)).all()]
    for device_id in ids:
        publish(f"tp/{device_id}/c", bytes([CMD_PING]))
        if lights_mod.is_light_switch(device_id):
            publish(f"tp/{device_id}/c", bytes([CMD_STATE]))
            publish(f"tp/{device_id}/a", bytes([CMD_GET_INFO]))
    if ids:
        print(f"[MQTT] Pinged {len(ids)} known devices")


def _broadcast_online(device_id: str, online: bool):
    event = "device_online" if online else "device_offline"
    _push(event, {"id": device_id})
    # Also notify every logical light mastered by this physical switch
    if lights_mod.is_light_switch(device_id):
        with Session(engine) as session:
            channels = lights_mod.get_switch_channels(device_id, session)
            for ch in channels:
                if ch.role == lights_mod.ROLE_MASTER and ch.light_id and ch.light_id != device_id:
                    _push(event, {"id": ch.light_id})


def on_message(client, userdata, message):
    topic = message.topic.split("/")
    payload = message.payload

    if len(topic) < 3: return

    device_id = topic[1]

    # A switch without an ID goes by the last 4 hex digits of its MAC: as soon as it says
    # anything it shows up as pending, ready to be placed from the control panel
    if topic[0] in ("tp", "def") and _is_unconfigured(device_id):
        _register_pending(device_id)

    # Log incoming state, chip-log and event messages (skip echoed commands/admin)
    if topic[0] in ("tp", "def") and device_id != "a" and topic[2] in ("s", "l", "e"):
        label, detail = _decode_incoming(topic, payload)
        _log_message(device_id, "rx", message.topic, payload, label, detail)

    # Auto-wipe any switch that still holds a configured ID removed from the web while offline
    is_lwt = topic[2] == "s" and len(payload) > 0 and payload[0] == 0xFF
    if topic[0] == "tp" and topic[2] in ("s", "l", "e") and not is_lwt:
        if _reset_if_unregistered(device_id):
            return

    # Scene / button events from light switches: tp/{ID}/e -> [0x01, ch, sceneId]
    if topic[0] == "tp" and topic[2] == "e":
        if len(payload) >= 3 and payload[0] == EVT_SCENE:
            _update_online(device_id, online=True)
            _handle_scene_event(device_id, payload[1], payload[2])
        return

    # BOOT or MQTT_CONNECTED log — the device just (re)connected, after its LWT if there was one
    if topic[0] == "tp" and topic[2] == "l" and payload[:1] in (b"\x01", b"\x20"):
        if payload[:1] == b"\x01":
            _last_boot[device_id] = time.time()
        _update_online(device_id, online=True)
        _broadcast_online(device_id, online=True)
        _reconcile_on_connect(device_id)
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
        _broadcast_online(device_id, online=False)
        return

    # Ping — device is alive
    if len(payload) == 1 and payload[0] == 0x01:
        _update_online(device_id, online=True)
        _broadcast_online(device_id, online=True)
        return

    # Light switch state: 1G (2 bytes) or 2G (4 bytes)
    if lights_mod.is_light_switch(device_id) and len(payload) in (2, 4):
        if len(payload) == 2:
            states = [(0, payload[0] > 0, None)]
            channels_reported = None
        else:
            lock_mask = payload[2]
            channels_reported = payload[3]
            states = [
                (0, payload[0] > 0, bool(lock_mask & 0x01)),
                (1, payload[1] > 0, bool(lock_mask & 0x02)),
            ]
        _update_light_switch_state(device_id, states, channels_reported)
        return

    # Light switch info: v1 (10 bytes), v2 (23 bytes) or v3 (35 bytes)
    if lights_mod.is_light_switch(device_id) and len(payload) >= LIGHT_INFO_LEN:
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
        raw_prefs: bytes | None = None
        raw_pins: bytes | None = None
        raw_scenes: bytes | None = None
        reported_channels: int | None = None
        if len(payload) >= LIGHT_INFO_V2_LEN:
            reported_channels = payload[10]
            raw_prefs = payload[11:23]
            info["bindings"] = [
                lights_mod.unpack_channel_binding(payload[11:17]),
                lights_mod.unpack_channel_binding(payload[17:23]),
            ]
        if len(payload) >= LIGHT_INFO_V3_LEN:
            raw_pins = payload[23:33]
            raw_scenes = payload[33:35]
            info["board_pins"] = lights_mod.unpack_board_pins(raw_pins)
            info["scenes"] = [raw_scenes[0], raw_scenes[1]]
        _update_device_info(
            device_id,
            info,
            reported_channels=reported_channels,
            raw_prefs=raw_prefs,
            raw_pins=raw_pins,
            raw_scenes=raw_scenes,
        )
        _push("device_info", info)
        return

    # Blind state update — position + motor state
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
        return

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
            if len(payload) >= 16:
                info["locked"] = payload[15] == 1

            _update_device_info(device_id, info)
            _push("device_info", info)

        except struct.error as e:
            print(f"Error decodificando payload de {device_id}: {e}")


def _is_unconfigured(device_id: str) -> bool:
    return len(device_id) == 4 and all(c in "0123456789ABCDEF" for c in device_id)


def _is_configured_id(device_id: str) -> bool:
    return len(device_id) == 5 and device_id[0] in ("B", "L", "S") and device_id[1:].isdigit()


def _reset_if_unregistered(device_id: str) -> bool:
    """If a switch talks with a configured ID (B/L/Szzdd) not in the DB (e.g. deleted from the
    panel while offline), send RESET_MEM so it wipes its flash and reappears as pending."""
    if not _is_configured_id(device_id):
        return False
    with Session(engine) as session:
        if session.get(Device, device_id) is not None:
            return False
    now = time.monotonic()
    if now - _last_unknown_reset.get(device_id, 0.0) < _UNKNOWN_RESET_COOLDOWN:
        return True
    _last_unknown_reset[device_id] = now
    print(f"[MQTT] Unregistered switch {device_id} came online -> sending RESET_MEM")
    publish(f"tp/{device_id}/a", bytes([CMD_RESET_MEM]))
    return True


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
            if blind:
                blind.position = position
                blind.motor_state = motor_state
                session.add(blind)

        session.add(device)
        session.commit()


def _update_light_switch_state(switch_id: str, states: list[tuple[int, bool, bool | None]], channels_reported: int | None):
    from datetime import datetime
    pushed_lights: list[tuple[str, bool]] = []
    request_info = False
    with Session(engine) as session:
        device = session.get(Device, switch_id)
        if not device:
            print(f"LOG: Light switch {switch_id} to update state was not found")
            return

        device.online = True
        device.last_seen = datetime.now()
        # DB is the single source of truth for device.channels: never overwrite it from chip reports.
        # If the chip reports a different channel count, ask for DEVICE_INFO so reconciliation fixes it.
        if channels_reported and channels_reported in (1, 2) and device.channels != channels_reported:
            request_info = True
        session.add(device)

        channels = {c.channel: c for c in lights_mod.get_switch_channels(switch_id, session)}
        for ch_idx, is_on, _ch_locked in states:
            ch = channels.get(ch_idx)
            target_id = None
            if ch and ch.role == lights_mod.ROLE_MASTER and ch.light_id:
                target_id = ch.light_id
            elif not ch and ch_idx == 0 and switch_id.startswith("L"):
                target_id = switch_id

            if target_id:
                light = lights_mod.ensure_light_row(target_id, session)
                if light:
                    light.on = is_on
                    session.add(light)
                    pushed_lights.append((target_id, is_on))

        session.commit()

    if request_info:
        mark_config_dirty(switch_id)
        now = time.monotonic()
        if now - _last_info_req.get(switch_id, 0.0) >= _INFO_REQ_COOLDOWN:
            _last_info_req[switch_id] = now
            publish(f"tp/{switch_id}/a", bytes([CMD_GET_INFO]))

    for light_id, is_on in pushed_lights:
        _push("device_state", {"id": light_id, "state": {"on": is_on}})
    _push("switch_state", {
        "id": switch_id,
        "channels": [{"channel": idx, "on": on} for idx, on, _ in states],
    })


def _handle_scene_event(switch_id: str, channel: int, scene_id: int):
    if not (1 <= scene_id <= 255):
        return
    with Session(engine) as session:
        scene = session.get(Scene, scene_id)
        if not scene:
            print(f"[MQTT] Switch {switch_id} ch{channel} triggered unknown scene #{scene_id}")
            return
        scene_name = scene.name
        result = scenes_mod.execute_scene(scene, session, publish)
    print(f"[MQTT] Scene #{scene_id} ({scene_name}) triggered by {switch_id} ch{channel}: {result}")
    _push("scene_triggered", {
        "scene_id":  scene_id,
        "name":      scene_name,
        "switch_id": switch_id,
        "channel":   channel,
    })


def _reconcile_lock(device_id: str, expected_locked: bool, info: dict):
    """The admin's choice wins: a switch that disagrees (it missed the command while
    offline, or its storage was wiped) is sent the lock again"""
    if "locked" not in info: return
    if info["locked"] != expected_locked:
        publish(f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if expected_locked else 0]))
    else:
        push_lock(device_id, expected_locked, confirmed=True)


def _update_device_info(
    device_id: str,
    info: dict,
    reported_channels: int | None = None,
    raw_prefs: bytes | None = None,
    raw_pins: bytes | None = None,
    raw_scenes: bytes | None = None,
):
    pending_publishes: list[tuple[str, bytes]] = []
    confirm_lock: tuple[str, bool] | None = None
    config_synced: bool | None = None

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
                    pending_publishes.append((f"tp/{device_id}/a", bytes([0xA5]) + payload))
                except (KeyError, struct.error) as e:
                    print(f"[MQTT] Drift correction failed for {device_id}: {e}")

            if blind:
                if "locked" in info:
                    if info["locked"] != blind.locked:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if blind.locked else 0])))
                    else:
                        confirm_lock = (device_id, blind.locked)
                blind.up_time        = device_prefs["up_time"]
                blind.down_time      = device_prefs["down_time"]
                blind.down_pos       = device_prefs["down_pos"]
                blind.inverted_relays = device_prefs["inverted_relays"]
                session.add(blind)

        elif lights_mod.is_light_switch(device.id):
            # DB is authoritative: never overwrite device.channels from chip reports.
            info["channels"] = device.channels

            db_channels_list = lights_mod.ensure_switch_channels(device, session)
            active_channels = [c for c in db_channels_list if c.channel < device.channels]

            # 1. BoardPins reconciliation (highest priority because SET_PINS reboots the chip)
            expected_pins = lights_mod.board_pins_for_device(device)
            pins_mismatch = (
                (raw_pins is not None and raw_pins != expected_pins)
                or (raw_pins is None and reported_channels is not None and reported_channels != device.channels)
            )
            if pins_mismatch:
                config_synced = False
                now = time.monotonic()
                if now - _last_pins_sync.get(device_id, 0.0) >= _PINS_SYNC_COOLDOWN:
                    _last_pins_sync[device_id] = now
                    preset = lights_mod.preset_for_device(device)
                    if preset is not None:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lights_mod.CMD_SET_PINS, preset])))
                    else:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lights_mod.CMD_SET_PINS]) + expected_pins))
            else:
                # 2. Channel bindings reconciliation (atomic 12-byte SET_PREFS)
                if raw_prefs is not None:
                    expected_prefs = lights_mod.pack_prefs(active_channels)
                    if raw_prefs != expected_prefs:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lights_mod.CMD_SET_PREFS]) + expected_prefs))

                # 3. Scenes reconciliation (atomic 2-byte SET_SCENES, v2.1+ chips)
                if raw_scenes is not None:
                    expected_scenes = lights_mod.pack_scenes(active_channels, device.channels)
                    if raw_scenes != expected_scenes:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lights_mod.CMD_SET_SCENES]) + expected_scenes))

                # 4. Device-level lock reconciliation
                if device.id.startswith("L") and device.channels <= 1:
                    light = session.get(Light, device_id)
                    if light:
                        if "locked" in info:
                            if info["locked"] != light.locked:
                                pending_publishes.append((f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if light.locked else 0])))
                            else:
                                confirm_lock = (device_id, light.locked)
                        if raw_prefs is None and info["prefs"]["power_on"] != light.power_on:
                            pending_publishes.append((f"tp/{device_id}/a", bytes([lights_mod.CMD_SET_PREFS, light.power_on])))
                elif "locked" in info:
                    all_locked = bool(active_channels and all(c.locked for c in active_channels))
                    if info["locked"] and not all_locked:
                        pending_publishes.append((f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 0])))

                config_synced = len(pending_publishes) == 0

            info["config_synced"] = bool(config_synced)

        session.add(device)
        session.commit()

    # Publish outside the DB transaction so _log_message never hits "database is locked"
    for topic, payload in pending_publishes:
        publish(topic, payload)
    if confirm_lock:
        push_lock(confirm_lock[0], confirm_lock[1], confirmed=True)
    if config_synced is not None:
        _set_config_synced(device_id, config_synced)


def push_lock(device_id: str, locked: bool, confirmed: bool):
    _push("device_lock", {"id": device_id, "locked": locked, "confirmed": confirmed})


def _reconcile_on_connect(device_id: str):
    """On BOOT / MQTT_CONNECTED: resend blind locks, or ask light switches for DEVICE_INFO
    so _update_device_info reconciles BoardPins, channel bindings, scenes and locks atomically."""
    publishes: list[tuple[str, bytes]] = []
    with Session(engine) as session:
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        if not device:
            return
        if device_id.startswith("B"):
            if not lock.supports_lock(device_id, device.firmware_version):
                return
            row = session.get(Blind, device_id)
            if row:
                publishes.append((f"tp/{device_id}/a", bytes([lock.CMD_SET_LOCK, 1 if row.locked else 0])))
        elif lights_mod.is_light_switch(device_id):
            publishes.append((f"tp/{device_id}/a", bytes([CMD_GET_INFO])))
    for topic, payload in publishes:
        publish(topic, payload)


# Alias kept for any external callers
_resend_lock = _reconcile_on_connect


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
