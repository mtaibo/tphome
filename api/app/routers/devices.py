from auth import require_admin
from fastapi import APIRouter, Depends, HTTPException
from sqlmodel import Session, select
from db.database import get_session
from db.models import Device, Blind, Light, SwitchChannel, PendingDevice, Config, Scene
from pydantic import BaseModel
from typing import Optional, Union
from routers.admin import reset_mem
import lights as lights_mod
import mqtt
import json
import struct

router = APIRouter(tags=["Devices"])


# BLIND MODELS


class BlindState(BaseModel):
    position: int
    motor_state: int


class BlindPrefs(BaseModel):
    up_time: int
    down_time: int
    down_pos: int
    inverted_relays: bool


# LIGHT SWITCH MODELS


class ChannelBindingPayload(BaseModel):
    channel: int = 0
    name: str = ""
    light_id: Optional[str] = None
    role: int = lights_mod.ROLE_MASTER
    relay_idx: int = 0
    power_on: int = 2
    locked: bool = False
    scene_id: Optional[int] = None


class SwitchChannelsPayload(BaseModel):
    bindings: list[ChannelBindingPayload]


class SwitchPatch(BaseModel):
    name: Optional[str] = None
    channels: Optional[int] = None


# AUX MODELS


class Response(BaseModel): # Returning model return device info to frontend
    id: str
    hardware: dict
    connection: dict
    prefs: Union[BlindPrefs, dict]
    state: Union[BlindState, dict]


class Update(BaseModel): # Receiving model to update device prefs
    prefs: Union[BlindPrefs, dict]


class ConfigureDevice(BaseModel):
    id: str
    mac: str
    prefs: Union[BlindPrefs, dict] = {}
    name: str = ""
    channels: int = 1
    board_preset: Optional[int] = None
    pins: Optional[dict] = None
    bindings: Optional[list[ChannelBindingPayload]] = None


# AUX FUNCTIONS


def _get_device(id: str, session: Session) -> Device:
    device = session.exec(select(Device).where(Device.id == id)).first()
    if not device:
        raise HTTPException(status_code=404, detail="Device not found")
    return device


def _build_response(device: Device, session: Session) -> Response:

    state = {}
    prefs = {}

    if device.id[0] == "B":
        blind = session.exec(select(Blind).where(Blind.id == device.id)).first()
        if blind:
            state = BlindState(position=blind.position, motor_state=blind.motor_state)
            prefs = BlindPrefs(
                up_time=blind.up_time, down_time=blind.down_time,
                down_pos=blind.down_pos, inverted_relays=blind.inverted_relays
            )
        else: raise HTTPException(status_code=404, detail=f"Device {device.id} not found on blinds database table")

    elif lights_mod.is_light_switch(device.id):
        channels = lights_mod.get_switch_channels(device.id, session)
        light = session.get(Light, device.id) if device.id.startswith("L") else None
        board_info = lights_mod.board_info_for_device(device)
        state = {"on": light.on} if light else {}
        prefs = {
            "power_on": channels[0].power_on if channels else (light.power_on if light else 2),
            "channels": device.channels,
            "board_preset": board_info["preset"],
            "board_pins": board_info["pins"],
            "config_synced": mqtt.is_config_synced(device.id),
            "bindings": [lights_mod.serialize_channel(c) for c in channels],
        }

    return Response(
        id=device.id,
        hardware={
            "mac": device.mac,
            "firmware_version": device.firmware_version,
            "channels": device.channels,
        },
        connection={
            "online": device.online,
            "last_seen": str(device.last_seen),
        },
        prefs=prefs,
        state=state,
    )


def _normalize_scene_id(scene_id: Optional[int], session: Session) -> Optional[int]:
    if scene_id is None or scene_id == 0:
        return None
    if not (1 <= scene_id <= 255):
        raise HTTPException(status_code=422, detail="scene_id must be between 1 and 255")
    if session.get(Scene, scene_id) is None:
        raise HTTPException(status_code=404, detail=f"Scene #{scene_id} not found")
    return scene_id


def _validate_channel_binding(b: ChannelBindingPayload):
    if not (0 <= b.channel < lights_mod.MAX_CHANNELS):
        raise HTTPException(status_code=422, detail="Channel must be 0 or 1")
    if b.role not in (lights_mod.ROLE_OFF, lights_mod.ROLE_MASTER, lights_mod.ROLE_SATELLITE):
        raise HTTPException(status_code=422, detail="Invalid role (0=OFF, 1=MASTER, 2=SATELLITE)")
    if b.power_on not in (0, 1, 2):
        raise HTTPException(status_code=422, detail="power_on must be 0, 1 or 2")
    if b.relay_idx not in (0, 1, lights_mod.NO_PIN):
        raise HTTPException(status_code=422, detail="relay_idx must be 0, 1 or 255")


def _effective_relay_idx(b: ChannelBindingPayload) -> int:
    if b.role == lights_mod.ROLE_OFF:
        return lights_mod.NO_PIN
    if b.role == lights_mod.ROLE_SATELLITE:
        # Satellites normally use NO_PIN (255); relay 0 is allowed as LED-only mirror
        # on Bseed 2G Button 1 (where LED 1 is hardwired to Relay 1 / P24) when unwired.
        return b.relay_idx if b.relay_idx in (0, 1) else lights_mod.NO_PIN
    return b.relay_idx


def _validate_no_shared_relays(bindings: list[ChannelBindingPayload]):
    seen_ch: set[int] = set()
    used_relays: set[int] = set()
    for b in bindings:
        _validate_channel_binding(b)
        if b.channel in seen_ch:
            raise HTTPException(status_code=422, detail=f"Duplicate channel {b.channel}")
        seen_ch.add(b.channel)
        relay_idx = _effective_relay_idx(b)
        if relay_idx != lights_mod.NO_PIN:
            if relay_idx in used_relays:
                raise HTTPException(
                    status_code=422,
                    detail=f"Two channels cannot share relay {relay_idx}",
                )
            used_relays.add(relay_idx)


def _encode_device_id(id: str) -> bytes:
    type = id[0]
    zone = int(id[1:3])
    device = int(id[3:5])
    return bytes([ord(type), zone, device])


def _switch_display_name(device: Device, config_lights: dict) -> str:
    if device.name:
        return device.name
    if device.id in config_lights:
        return config_lights[device.id].get("name", device.id)
    return device.id


# DB DEVICES ROUTES


@router.get("/devices", response_model=list[Response])
def get_devices(session: Session = Depends(get_session)):
    devices = session.exec(select(Device)).all()
    return [_build_response(device, session) for device in devices]


@router.get("/devices/blinds")
def get_blinds(session: Session = Depends(get_session)):
    config = session.get(Config, 1)
    config_blinds = config.devices.get("blinds", {}) if config and config.devices else {}

    result = []
    for device_id, cfg in config_blinds.items():
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        blind  = session.exec(select(Blind).where(Blind.id == device_id)).first()

        state      = None
        connection = None
        if device and blind:
            state      = {"position": blind.position, "motor_state": blind.motor_state}
            connection = {"online": device.online, "last_seen": str(device.last_seen)}

        prefs = cfg.get("prefs") or (BlindPrefs(
            up_time=blind.up_time, down_time=blind.down_time,
            down_pos=blind.down_pos, inverted_relays=blind.inverted_relays
        ).model_dump() if blind else {})

        result.append({
            "id":         device_id,
            "name":       cfg.get("name", device_id),
            "map":        cfg.get("map", {}),
            "prefs":      prefs,
            "state":      state,
            "connection": connection,
            "locked":     bool(blind and blind.locked),
        })
    return result


@router.get("/devices/lights")
def get_lights(session: Session = Depends(get_session)):
    config = session.get(Config, 1)
    config_lights = config.devices.get("lights", {}) if config and config.devices else {}
    all_channels = session.exec(select(SwitchChannel)).all()
    all_devices  = {d.id: d for d in session.exec(select(Device)).all()}

    result = []
    for light_id, cfg in config_lights.items():
        light = session.get(Light, light_id)
        bound = [c for c in all_channels if c.light_id == light_id]
        master_ch = next((c for c in bound if c.role == lights_mod.ROLE_MASTER), None)
        master_dev = all_devices.get(master_ch.switch_id) if master_ch else all_devices.get(light_id)

        state      = None
        connection = None
        if master_dev:
            if not light:
                light = Light(id=light_id, on=False, power_on=master_ch.power_on if master_ch else 2)
            state      = {"on": bool(light.on)}
            connection = {"online": master_dev.online, "last_seen": str(master_dev.last_seen)}

        satellites = [
            {
                "switch_id":   c.switch_id,
                "switch_name": _switch_display_name(all_devices[c.switch_id], config_lights) if c.switch_id in all_devices else c.switch_id,
                "channel":     c.channel,
                "name":        c.name,
                "online":      all_devices[c.switch_id].online if c.switch_id in all_devices else False,
                "scene_id":    c.scene_id,
            }
            for c in bound
            if c.role == lights_mod.ROLE_SATELLITE
        ]

        master_info = None
        if master_dev:
            master_info = {
                "switch_id":   master_dev.id,
                "switch_name": _switch_display_name(master_dev, config_lights),
                "channel":     master_ch.channel if master_ch else 0,
                "scene_id":    master_ch.scene_id if master_ch else None,
            }

        is_locked = bool((light and light.locked) or (master_ch and master_ch.locked))
        power_on  = master_ch.power_on if master_ch else (light.power_on if light else 2)

        result.append({
            "id":         light_id,
            "name":       cfg.get("name", light_id),
            "map":        cfg.get("map", {}),
            "prefs":      {"power_on": power_on},
            "state":      state,
            "connection": connection,
            "locked":     is_locked,
            "master":     master_info,
            "satellites": satellites,
        })
    return result


@router.get("/devices/switches")
def get_switches(session: Session = Depends(get_session)):
    """Every physical 1G/2G light switch (both legacy L* and S* IDs) with its channel bindings."""
    config = session.get(Config, 1)
    config_lights = config.devices.get("lights", {}) if config and config.devices else {}
    devices = [d for d in session.exec(select(Device)).all() if lights_mod.is_light_switch(d.id)]
    result = []
    for dev in devices:
        channels = lights_mod.ensure_switch_channels(dev, session)
        light_row = session.get(Light, dev.id) if dev.id.startswith("L") else None
        locked = bool(light_row and light_row.locked) or (bool(channels) and all(c.locked for c in channels))
        board_info = lights_mod.board_info_for_device(dev)
        result.append({
            "id":            dev.id,
            "name":          _switch_display_name(dev, config_lights),
            "channels":      dev.channels,
            "board_preset":  board_info["preset"],
            "board_pins":    board_info["pins"],
            "config_synced": mqtt.is_config_synced(dev.id),
            "hardware": {
                "mac":              dev.mac,
                "firmware_version": dev.firmware_version,
            },
            "connection": {
                "online":    dev.online,
                "last_seen": str(dev.last_seen),
            },
            "locked":   locked,
            "bindings": [lights_mod.serialize_channel(c) for c in channels[:dev.channels]],
        })
    return result


@router.patch("/devices/switches/{switch_id}", dependencies=[Depends(require_admin)])
def patch_switch(switch_id: str, data: SwitchPatch, session: Session = Depends(get_session)):
    dev = _get_device(switch_id, session)
    if not lights_mod.is_light_switch(dev.id):
        raise HTTPException(status_code=422, detail="Not a light switch")
    if data.name is not None:
        dev.name = data.name.strip()
    channels_changed = False
    if data.channels is not None:
        if data.channels not in (1, 2):
            raise HTTPException(status_code=422, detail="Channels must be 1 or 2")
        if dev.channels != data.channels:
            dev.channels = data.channels
            channels_changed = True
            if not dev.pins_json:
                dev.board_preset = lights_mod.PRESET_BSEED_2G if data.channels == 2 else lights_mod.PRESET_BSEED_1G
    session.add(dev)
    session.commit()
    channels = lights_mod.ensure_switch_channels(dev, session)
    if channels_changed:
        mqtt.mark_config_dirty(dev.id)
    board_info = lights_mod.board_info_for_device(dev)
    return {
        "id":            dev.id,
        "name":          dev.name,
        "channels":      dev.channels,
        "board_preset":  board_info["preset"],
        "board_pins":    board_info["pins"],
        "config_synced": mqtt.is_config_synced(dev.id),
        "bindings":      [lights_mod.serialize_channel(c) for c in channels[:dev.channels]],
    }


def _push_switch_state_atomic(switch_id: str, session: Session, push_scenes: bool = True):
    dev = session.get(Device, switch_id)
    if not dev:
        return
    channels = lights_mod.get_switch_channels(switch_id, session)
    active = [c for c in channels if c.channel < dev.channels]
    mqtt.mark_config_dirty(switch_id)
    mqtt.publish(
        f"tp/{switch_id}/a",
        bytes([lights_mod.CMD_SET_PREFS]) + lights_mod.pack_prefs(active),
    )
    if push_scenes:
        mqtt.publish(
            f"tp/{switch_id}/a",
            bytes([lights_mod.CMD_SET_SCENES]) + lights_mod.pack_scenes(active, dev.channels),
        )


@router.put("/devices/switches/{switch_id}/channels", dependencies=[Depends(require_admin)])
def put_switch_channels(
    switch_id: str,
    data: SwitchChannelsPayload,
    session: Session = Depends(get_session),
):
    """Atomically save all channel bindings for a switch in one transaction and push one 0xA5 + 0xA9."""
    dev = _get_device(switch_id, session)
    if not lights_mod.is_light_switch(dev.id):
        raise HTTPException(status_code=422, detail="Not a light switch")
    if not data.bindings:
        raise HTTPException(status_code=422, detail="At least one channel binding is required")

    _validate_no_shared_relays(data.bindings)

    demoted_switches: set[str] = set()
    updated_rows: list[SwitchChannel] = []

    for b in data.bindings:
        scene_id = _normalize_scene_id(b.scene_id, session)
        relay_idx = _effective_relay_idx(b)

        # Ensure only one MASTER owns a given logical light_id across all switches
        if b.role == lights_mod.ROLE_MASTER and b.light_id:
            others = session.exec(
                select(SwitchChannel).where(
                    SwitchChannel.light_id == b.light_id,
                    SwitchChannel.role == lights_mod.ROLE_MASTER,
                )
            ).all()
            for other in others:
                if other.switch_id == switch_id:
                    continue
                other.role = lights_mod.ROLE_SATELLITE
                other.relay_idx = lights_mod.NO_PIN
                session.add(other)
                demoted_switches.add(other.switch_id)

        row = session.get(SwitchChannel, (switch_id, b.channel))
        if not row:
            row = SwitchChannel(switch_id=switch_id, channel=b.channel)

        row.name      = b.name.strip()
        row.light_id  = b.light_id or None
        row.role      = b.role
        row.relay_idx = relay_idx
        row.power_on  = b.power_on
        row.locked    = b.locked
        row.scene_id  = scene_id
        session.add(row)
        updated_rows.append(row)

        if row.role == lights_mod.ROLE_MASTER and row.light_id:
            light = lights_mod.ensure_light_row(row.light_id, session, power_on=row.power_on)
            if light:
                light.power_on = row.power_on
                light.locked   = row.locked
                session.add(light)

        if b.channel + 1 > dev.channels:
            dev.channels = b.channel + 1
            if not dev.pins_json:
                dev.board_preset = lights_mod.PRESET_BSEED_2G if dev.channels == 2 else lights_mod.PRESET_BSEED_1G
            session.add(dev)

    session.commit()

    # Push atomic 12B SET_PREFS + 2B SET_SCENES to the switch (and atomic SET_PREFS to demoted switches)
    _push_switch_state_atomic(switch_id, session, push_scenes=True)
    for other_id in sorted(demoted_switches):
        _push_switch_state_atomic(other_id, session, push_scenes=False)

    channels = lights_mod.get_switch_channels(switch_id, session)
    return {
        "switch_id":     switch_id,
        "config_synced": False,
        "bindings":      [lights_mod.serialize_channel(c) for c in channels[:dev.channels]],
    }


@router.put("/devices/switches/{switch_id}/channels/{channel}", dependencies=[Depends(require_admin)])
def put_switch_channel(
    switch_id: str,
    channel: int,
    data: ChannelBindingPayload,
    session: Session = Depends(get_session),
):
    dev = _get_device(switch_id, session)
    if not lights_mod.is_light_switch(dev.id):
        raise HTTPException(status_code=422, detail="Not a light switch")
    payload = data.model_copy(update={"channel": channel})
    _validate_channel_binding(payload)
    scene_id = _normalize_scene_id(data.scene_id, session)

    relay_idx = _effective_relay_idx(payload)

    # Reject relay collision with another channel on the same switch
    if relay_idx != lights_mod.NO_PIN:
        for sibling in lights_mod.get_switch_channels(switch_id, session):
            if sibling.channel != channel and sibling.role != lights_mod.ROLE_OFF and sibling.relay_idx == relay_idx:
                raise HTTPException(
                    status_code=422,
                    detail=f"Channel {sibling.channel} already uses relay {relay_idx}; use PUT /devices/switches/{switch_id}/channels to update channels atomically",
                )

    # Ensure only one MASTER owns a given logical light_id
    demoted_switches: set[str] = set()
    if data.role == lights_mod.ROLE_MASTER and data.light_id:
        others = session.exec(
            select(SwitchChannel).where(
                SwitchChannel.light_id == data.light_id,
                SwitchChannel.role == lights_mod.ROLE_MASTER,
            )
        ).all()
        for other in others:
            if other.switch_id == switch_id and other.channel == channel:
                continue
            other.role = lights_mod.ROLE_SATELLITE
            other.relay_idx = lights_mod.NO_PIN
            session.add(other)
            if other.switch_id != switch_id:
                demoted_switches.add(other.switch_id)

    row = session.get(SwitchChannel, (switch_id, channel))
    if not row:
        row = SwitchChannel(switch_id=switch_id, channel=channel)

    row.name      = data.name.strip()
    row.light_id  = data.light_id or None
    row.role      = data.role
    row.relay_idx = relay_idx
    row.power_on  = data.power_on
    row.locked    = data.locked
    row.scene_id  = scene_id
    session.add(row)

    if row.role == lights_mod.ROLE_MASTER and row.light_id:
        light = lights_mod.ensure_light_row(row.light_id, session, power_on=row.power_on)
        if light:
            light.power_on = row.power_on
            light.locked   = row.locked
            session.add(light)

    if channel + 1 > dev.channels:
        dev.channels = channel + 1
        if not dev.pins_json:
            dev.board_preset = lights_mod.PRESET_BSEED_2G if dev.channels == 2 else lights_mod.PRESET_BSEED_1G
        session.add(dev)

    session.commit()
    session.refresh(row)

    # Push atomic 12B SET_PREFS + 2B SET_SCENES to the switch (and any demoted former Master)
    _push_switch_state_atomic(switch_id, session, push_scenes=True)
    for other_id in sorted(demoted_switches):
        _push_switch_state_atomic(other_id, session, push_scenes=False)

    return {"switch_id": switch_id, "config_synced": False, "binding": lights_mod.serialize_channel(row)}


@router.get("/devices/pending", response_model=list[str])
def get_pending(session: Session = Depends(get_session)):
    # Drop any left over from a switch that has been set up since (it said something under
    # its old name before rebooting with the new one)
    configured = {d.mac.replace(":", "").upper() for d in session.exec(select(Device)).all()}
    pending = session.exec(select(PendingDevice)).all()
    for stale in [p for p in pending if p.mac in configured]:
        session.delete(stale)
    session.commit()
    return [p.mac for p in pending if p.mac not in configured]


@router.get("/devices/{id}", response_model=Response)
def get_device(id: str, session: Session = Depends(get_session)):
    device = _get_device(id, session)
    return _build_response(device, session)


@router.put("/devices/{id}", dependencies=[Depends(require_admin)])
def update_device(id: str, data: Update, session: Session = Depends(get_session)):
    device = _get_device(id, session)
    device.prefs = data.prefs
    session.add(device)
    session.commit()
    session.refresh(device)
    return _build_response(device, session)


@router.delete("/devices/{id}", dependencies=[Depends(require_admin)])
def delete_device(id: str, session: Session = Depends(get_session)):
    device = _get_device(id, session)
    reset_mem(id, session)
    if id[0] == "B":
        blind = session.exec(select(Blind).where(Blind.id == id)).first()
        if blind:
            session.delete(blind)
    elif lights_mod.is_light_switch(id):
        for ch in lights_mod.get_switch_channels(id, session):
            session.delete(ch)
        if id[0] == "L":
            light = session.exec(select(Light).where(Light.id == id)).first()
            if light:
                session.delete(light)
    session.delete(device)
    session.commit()
    return {"deleted": id}


# DB PROVISIONING DEVICES ROUTES


@router.post("/devices/pending/configure", dependencies=[Depends(require_admin)])
def configure_device(data: ConfigureDevice, session: Session = Depends(get_session)):

    pending = session.exec(select(PendingDevice).where(PendingDevice.mac == data.mac)).first()
    if not pending:
        raise HTTPException(status_code=404, detail="Pending device not found")

    if data.channels not in (1, 2):
        raise HTTPException(status_code=422, detail="Channels must be 1 or 2")

    is_light = lights_mod.is_light_switch(data.id)
    if is_light and data.bindings:
        _validate_no_shared_relays(data.bindings)

    board_preset: Optional[int] = None
    pins_json: Optional[str] = None
    if is_light:
        if data.pins is not None:
            pins_json = json.dumps(data.pins)
            board_preset = None
        elif data.board_preset in (lights_mod.PRESET_BSEED_1G, lights_mod.PRESET_BSEED_2G):
            board_preset = data.board_preset
        else:
            board_preset = lights_mod.PRESET_BSEED_2G if data.channels == 2 else lights_mod.PRESET_BSEED_1G

    # Create Device
    device = Device(
        id=data.id,
        mac=data.mac,
        name=data.name.strip(),
        channels=data.channels if is_light else 1,
        board_preset=board_preset,
        pins_json=pins_json,
    )
    session.add(device)

    created_channels: list[SwitchChannel] = []
    demoted_switches: set[str] = set()

    if data.id[0] == "B":
        prefs_dict = data.prefs.model_dump() if isinstance(data.prefs, BlindPrefs) else data.prefs
        blind = Blind(id=data.id, **prefs_dict)
        session.add(blind)

    elif is_light:
        if data.bindings:
            for b in data.bindings:
                scene_id = _normalize_scene_id(b.scene_id, session)
                relay_idx = _effective_relay_idx(b)
                if b.role == lights_mod.ROLE_MASTER and b.light_id:
                    others = session.exec(
                        select(SwitchChannel).where(
                            SwitchChannel.light_id == b.light_id,
                            SwitchChannel.role == lights_mod.ROLE_MASTER,
                        )
                    ).all()
                    for other in others:
                        other.role = lights_mod.ROLE_SATELLITE
                        other.relay_idx = lights_mod.NO_PIN
                        session.add(other)
                        demoted_switches.add(other.switch_id)
                ch = SwitchChannel(
                    switch_id=data.id,
                    channel=b.channel,
                    name=b.name.strip(),
                    light_id=b.light_id or None,
                    role=b.role,
                    relay_idx=relay_idx,
                    power_on=b.power_on,
                    locked=b.locked,
                    scene_id=scene_id,
                )
                session.add(ch)
                created_channels.append(ch)
                if ch.role == lights_mod.ROLE_MASTER and ch.light_id:
                    lights_mod.ensure_light_row(ch.light_id, session, power_on=ch.power_on)
        elif data.id.startswith("L"):
            lights_mod.ensure_light_row(data.id, session)
            ch = SwitchChannel(
                switch_id=data.id,
                channel=0,
                name="",
                light_id=data.id,
                role=lights_mod.ROLE_MASTER,
                relay_idx=0,
                power_on=2,
                locked=False,
            )
            session.add(ch)
            created_channels.append(ch)

    # Remove device from pending table
    session.delete(pending)

    # Save changes on db or throw an error before sending new config to the device
    try:
        session.commit()
    except Exception as e:
        session.rollback()
        raise HTTPException(status_code=500, detail=f"Database error during configuration: {e}")

    # Send new ID + prefs (+ BoardPins for v2.1 lights) via MQTT
    device_id_bytes = _encode_device_id(data.id)

    if data.id[0] == "B":
        prefs = data.prefs if isinstance(data.prefs, dict) else data.prefs.model_dump()
        prefs_payload = struct.pack('<HHH?',
            prefs['up_time'],
            prefs['down_time'],
            prefs['down_pos'],
            prefs['inverted_relays']
        )
        mqtt.publish(f"def/{data.mac}/a", device_id_bytes + prefs_payload)
    elif is_light:
        mqtt.mark_config_dirty(data.id)
        prefs_bytes = lights_mod.pack_prefs(created_channels)
        pins_bytes = lights_mod.board_pins_for_device(device)
        # ProvisionDataV2 (25 B): DeviceID (3 B) + Prefs (12 B) + BoardPins (10 B)
        mqtt.publish(f"def/{data.mac}/a", device_id_bytes + prefs_bytes + pins_bytes)
        for other_id in sorted(demoted_switches):
            _push_switch_state_atomic(other_id, session, push_scenes=False)
    else:
        mqtt.publish(f"def/{data.mac}/a", device_id_bytes)

    return {"configured": {"id": data.id, "mac": data.mac}}
