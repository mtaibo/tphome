from fastapi import APIRouter, Depends, HTTPException, Query
from sqlmodel import Session, select
from db.database import get_session
from db.models import Device, Blind, Light, SwitchChannel
from pydantic import BaseModel
from typing import Optional, Union
from auth import require_admin
from lock import CMD_SET_LOCK, MIN_FIRMWARE, supports_lock, is_locked, ensure_unlocked
import lights as lights_mod
import json
import struct
import mqtt
import ota as ota_mod
import update

router = APIRouter(tags=["Admin"])

# Admin Commands
CMD_OTA         = 0xA0
CMD_REBOOT      = 0xA1
CMD_RESET_MEM   = 0xA2
CMD_GET_INFO    = 0xA3
CMD_SET_POS     = 0xA4
CMD_SET_PREFS   = 0xA5
CMD_SET_CHANNEL = lights_mod.CMD_SET_CHANNEL
CMD_SET_PINS    = lights_mod.CMD_SET_PINS


class BlindPrefsPayload(BaseModel):
    up_time:         int
    down_time:       int
    down_pos:        int
    inverted_relays: bool


class BulkOtaPayload(BaseModel):
    target:          Optional[str] = None        # lights, blinds or all
    ids:             Optional[list[str]] = None  # or these devices (switch ids, blind ids or logical lights)
    version:         Optional[str] = None        # safety check: must match the active firmware
    force:           bool = False                # also the ones already on that version
    include_offline: bool = False                # also send to devices marked offline
    concurrency:     int = 2                     # switches downloading at the same time
    timeout:         int = 180                   # seconds to wait for each one to come back
    dry_run:         bool = False                # only show the plan


class LightPrefsPayload(BaseModel):
    power_on: int


class PinsPayload(BaseModel):
    preset:     Optional[int] = None
    channels:   Optional[int] = None
    led_net:    int = 7
    backlight:  int = 9
    zero_cross: int = 23
    btn:        list[int] = [8, 255]
    led:        list[int] = [20, 255]
    relay:      list[int] = [24, 255]


def _get_device(id: str, session: Session) -> Device:
    device = session.exec(select(Device).where(Device.id == id)).first()
    if not device:
        raise HTTPException(status_code=404, detail="Device not found")
    return device


def _cmd(id: str, cmd_byte: int, payload: bytes = b""):
    mqtt.publish(f"tp/{id}/a", bytes([cmd_byte]) + payload)


@router.post("/update", dependencies=[Depends(require_admin)])
async def start_update():
    await update.start()
    return {"sent": "UPDATE"}


@router.post("/admin/{id}/prefs", dependencies=[Depends(require_admin)])
def set_prefs(
    id: str,
    prefs: Union[BlindPrefsPayload, LightPrefsPayload],
    session: Session = Depends(get_session),
):
    if isinstance(prefs, LightPrefsPayload):
        if prefs.power_on not in (0, 1, 2):
            raise HTTPException(status_code=422, detail="power_on must be 0, 1 or 2")
        # Resolve logical light Lzzdd to its Master switch + channel
        master = lights_mod.find_master_channel(id, session) if id.startswith("L") else None
        if master:
            dev, ch = master
            ch.power_on = prefs.power_on
            session.add(ch)
            light = session.get(Light, id)
            if light:
                light.power_on = prefs.power_on
                session.add(light)
            session.commit()
            mqtt.mark_config_dirty(dev.id)
            if dev.channels > 1 or ch.channel > 0 or dev.id.startswith("S"):
                channels = lights_mod.get_switch_channels(dev.id, session)
                active = [c for c in channels if c.channel < dev.channels]
                payload = lights_mod.pack_prefs(active)
                _cmd(dev.id, CMD_SET_PREFS, payload)
            else:
                payload = bytes([prefs.power_on])
                _cmd(dev.id, CMD_SET_PREFS, payload)
            return {
                "status": "admin_cmd_sent",
                "device": dev.id,
                "bytes_sent": len(payload),
                "hex_payload": payload.hex().upper(),
            }

        dev = _get_device(id, session)
        light = session.get(Light, id)
        if light:
            light.power_on = prefs.power_on
            session.add(light)
            session.commit()
        payload = bytes([prefs.power_on])
        _cmd(dev.id, CMD_SET_PREFS, payload)
        return {
            "status": "admin_cmd_sent",
            "device": dev.id,
            "bytes_sent": len(payload),
            "hex_payload": payload.hex().upper(),
        }

    _get_device(id, session)
    try:
        payload = struct.pack('<HHH?',
            prefs.up_time, prefs.down_time, prefs.down_pos, prefs.inverted_relays)
        _cmd(id, CMD_SET_PREFS, payload)
        return {
            "status": "admin_cmd_sent",
            "device": id,
            "bytes_sent": len(payload),
            "hex_payload": payload.hex().upper()
        }
    except Exception as e:
        raise HTTPException(status_code=500, detail=f"Packaging error: {str(e)}")


@router.post("/admin/{id}/pins", dependencies=[Depends(require_admin)])
def set_pins(id: str, data: PinsPayload, session: Session = Depends(get_session)):
    dev = _get_device(id, session)
    if not lights_mod.is_light_switch(dev.id):
        raise HTTPException(status_code=422, detail="Only light switches support SET_PINS")

    if data.preset is not None:
        if data.preset not in (lights_mod.PRESET_BSEED_1G, lights_mod.PRESET_BSEED_2G):
            raise HTTPException(status_code=422, detail="Unknown board preset")
        dev.channels = 2 if data.preset == lights_mod.PRESET_BSEED_2G else 1
        dev.board_preset = data.preset
        dev.pins_json = None
        session.add(dev)
        session.commit()
        lights_mod.ensure_switch_channels(dev, session)
        mqtt.mark_config_dirty(dev.id)
        _cmd(dev.id, CMD_SET_PINS, bytes([data.preset]))
        return {"sent": "SET_PINS", "device": dev.id, "preset": data.preset, "config_synced": False}

    if data.channels not in (1, 2):
        raise HTTPException(status_code=422, detail="channels must be 1 or 2")

    pins_dict = {
        "channels":   data.channels,
        "led_net":    data.led_net,
        "backlight":  data.backlight,
        "zero_cross": data.zero_cross,
        "btn":        list(data.btn[:2]),
        "led":        list(data.led[:2]),
        "relay":      list(data.relay[:2]),
    }
    payload = lights_mod.pack_board_pins(**pins_dict)
    dev.channels = data.channels
    dev.board_preset = None
    dev.pins_json = json.dumps(pins_dict)
    session.add(dev)
    session.commit()
    lights_mod.ensure_switch_channels(dev, session)
    mqtt.mark_config_dirty(dev.id)
    _cmd(dev.id, CMD_SET_PINS, payload)
    return {"sent": "SET_PINS", "device": dev.id, "channels": data.channels, "config_synced": False}


@router.post("/admin/ota", dependencies=[Depends(require_admin)])
async def bulk_ota(body: BulkOtaPayload, session: Session = Depends(get_session)):
    """Update every light switch or blind (or a list of devices) to the active firmware, a few at a time."""
    if not 1 <= body.concurrency <= 10:
        raise HTTPException(status_code=422, detail="concurrency must be between 1 and 10")
    if not 30 <= body.timeout <= 900:
        raise HTTPException(status_code=422, detail="timeout must be between 30 and 900 seconds")
    target = body.target.strip().lower() if body.target else None
    items = ota_mod.plan(target, body.ids, body.version, body.force, body.include_offline, session)
    if body.dry_run:
        return {"state": "dry_run", "devices": items}
    if not any(i["status"] == "queued" for i in items):
        return {"state": "nothing_to_do", "devices": items}
    return await ota_mod.start(items, body.concurrency, body.timeout)


@router.get("/admin/ota", dependencies=[Depends(require_admin)])
def bulk_ota_status():
    return ota_mod.snapshot() or {"state": "idle", "devices": []}


@router.delete("/admin/ota", dependencies=[Depends(require_admin)])
def bulk_ota_cancel():
    return ota_mod.cancel()


@router.post("/admin/{id}/ota", dependencies=[Depends(require_admin)])
def ota(id: str, version: str, session: Session = Depends(get_session)):
    _get_device(id, session)

    # Validate format of the version code
    parts = version.split(".")
    if len(parts) != 3: raise HTTPException(status_code=422, detail="Invalid version format: major.minor.patch (1.2.12)")
    major, minor, patch = [int(p) for p in parts]

    # Validate each part of the version code
    for name, value in [("major", major), ("minor", minor), ("patch", patch)]:
        if not (0 <= value <= 255): raise HTTPException(status_code=422, detail=f"Version {name} must be between 0 and 255")

    # Older blind firmware ignores the lock, a locked switch would come back unlocked
    if id[0] == "B" and (major, minor, patch) < MIN_FIRMWARE and is_locked(id, session):
        raise HTTPException(status_code=423, detail="Device locked by an admin, older firmware can't keep the lock")

    payload = struct.pack("BBB", major, minor, patch)
    _cmd(id, CMD_OTA, payload)

    return {"sent": "OTA", "device": id, "version": f"{major}.{minor}.{patch}"}


@router.post("/admin/{id}/info", dependencies=[Depends(require_admin)])
def info(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    _cmd(id, CMD_GET_INFO)
    return {"sent": "INFO", "device": id}


@router.post("/admin/{id}/reboot", dependencies=[Depends(require_admin)])
def reboot(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    _cmd(id, CMD_REBOOT)
    return {"sent": "REBOOT", "device": id}


@router.post("/admin/{id}/reset", dependencies=[Depends(require_admin)])
def reset_mem(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_unlocked(id, session) # Wiping the switch would also clear its lock
    _cmd(id, CMD_RESET_MEM)
    return {"sent": "RESET_MEM", "device": id}


@router.post("/admin/{id}/set/{value}", dependencies=[Depends(require_admin)])
def set_position(id: str, value: int, session: Session = Depends(get_session)):
    if not (0 <= value <= 10000):
        raise HTTPException(status_code=422, detail="Position must be between 0 and 10000")
    _get_device(id, session)
    _cmd(id, CMD_SET_POS, struct.pack("<H", value))
    return {"sent": "SET_POS", "value": value, "device": id}


def _set_lock(id: str, locked: bool, channel: Optional[int], session: Session):
    # Blind lock
    if id.startswith("B"):
        device = _get_device(id, session)
        row = session.get(Blind, id)
        if not row:
            raise HTTPException(status_code=404, detail="Blind not found")
        if not supports_lock(id, device.firmware_version):
            raise HTTPException(status_code=409, detail=f"Firmware {device.firmware_version} doesn't support the lock, update it to 2.3.0 or later and refresh its info")
        row.locked = locked
        session.add(row)
        session.commit()
        _cmd(id, CMD_SET_LOCK, bytes([1 if locked else 0]))
        mqtt.push_lock(id, locked, confirmed=False)
        return {"sent": "LOCK" if locked else "UNLOCK", "device": id, "online": device.online}

    # Physical light switch lock (global or per-channel)
    if id.startswith("S"):
        device = _get_device(id, session)
        channels = lights_mod.ensure_switch_channels(device, session)
        targets = [c for c in channels if channel is None or c.channel == channel]
        if not targets:
            raise HTTPException(status_code=422, detail="Invalid channel index")
        affected_lights = []
        for ch in targets:
            ch.locked = locked
            session.add(ch)
            if ch.role == lights_mod.ROLE_MASTER and ch.light_id:
                light = lights_mod.ensure_light_row(ch.light_id, session)
                if light:
                    light.locked = locked
                    session.add(light)
                    affected_lights.append(ch.light_id)
        session.commit()
        if channel is not None:
            _cmd(id, CMD_SET_LOCK, bytes([1 if locked else 0, channel]))
        else:
            _cmd(id, CMD_SET_LOCK, bytes([1 if locked else 0]))
        mqtt.push_lock(id, locked, confirmed=False)
        for lid in affected_lights:
            mqtt.push_lock(lid, locked, confirmed=False)
        return {"sent": "LOCK" if locked else "UNLOCK", "device": id, "online": device.online}

    # Logical light lock (Lzzdd) -> routes to its Master switch/channel
    if id.startswith("L"):
        master = lights_mod.find_master_channel(id, session)
        if master:
            dev, ch = master
            ch.locked = locked
            session.add(ch)
            light = lights_mod.ensure_light_row(id, session)
            if light:
                light.locked = locked
                session.add(light)
            session.commit()
            if dev.channels > 1 or ch.channel > 0:
                _cmd(dev.id, CMD_SET_LOCK, bytes([1 if locked else 0, ch.channel]))
            else:
                _cmd(dev.id, CMD_SET_LOCK, bytes([1 if locked else 0]))
            mqtt.push_lock(id, locked, confirmed=False)
            return {"sent": "LOCK" if locked else "UNLOCK", "device": id, "switch": dev.id, "online": dev.online}

        device = _get_device(id, session)
        light = lights_mod.ensure_light_row(id, session)
        light.locked = locked
        session.add(light)
        session.commit()
        _cmd(id, CMD_SET_LOCK, bytes([1 if locked else 0]))
        mqtt.push_lock(id, locked, confirmed=False)
        return {"sent": "LOCK" if locked else "UNLOCK", "device": id, "online": device.online}

    raise HTTPException(status_code=422, detail="Only blinds and lights can be locked")


@router.post("/admin/{id}/lock")
def lock(id: str, channel: Optional[int] = Query(default=None), session: Session = Depends(get_session), admin: dict = Depends(require_admin)):
    return _set_lock(id, True, channel, session)


@router.post("/admin/{id}/unlock")
def unlock(id: str, channel: Optional[int] = Query(default=None), session: Session = Depends(get_session), admin: dict = Depends(require_admin)):
    return _set_lock(id, False, channel, session)
