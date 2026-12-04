from auth import require_admin
from fastapi import APIRouter, Depends, HTTPException
from sqlmodel import Session, select
from db.database import get_session
from db.models import Device, Blind, Light, PendingDevice, Config
from pydantic import BaseModel
from typing import Union
from routers.admin import reset_mem
import mqtt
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


# AUX MODELS


class Response(BaseModel): # Returning model  return device info to frontend
    id: str
    hardware: dict
    connection: dict
    prefs: Union[BlindPrefs, dict]
    state: Union[BlindState, dict]

class Update(BaseModel): # Receiving model to update device prefs
    prefs: Union[BlindPrefs, dict]

class ConfigureDevice(BaseModel): # 
    id: str
    mac: str
    prefs: Union[BlindPrefs, dict] = {}  # Lights have none, the panel leaves it out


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

    elif device.id[0] == "L":
        light = session.exec(select(Light).where(Light.id == device.id)).first()
        if light:
            state = {"on": light.on}
            prefs = {"power_on": light.power_on}

    return Response(
        id=device.id,
        hardware={
            "mac" : device.mac,
            "firmware_version" : device.firmware_version
        },
        connection={
            "online" : device.online,
            "last_seen" : str(device.last_seen)
        },
        prefs=prefs,
        state=state
    )


def _encode_device_id(id: str) -> bytes:
    type = id[0]
    zone = int(id[1:3])
    device = int(id[3:5])
    return bytes([ord(type), zone, device])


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

    result = []
    for device_id, cfg in config_lights.items():
        device = session.exec(select(Device).where(Device.id == device_id)).first()
        light  = session.exec(select(Light).where(Light.id == device_id)).first()

        state      = None
        connection = None
        if device and light:
            state      = {"on": light.on}
            connection = {"online": device.online, "last_seen": str(device.last_seen)}

        result.append({
            "id":         device_id,
            "name":       cfg.get("name", device_id),
            "map":        cfg.get("map", {}),
            "state":      state,
            "connection": connection,
            "locked":     bool(light and light.locked),
        })
    return result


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
    elif id[0] == "L":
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

    # Create Device
    device = Device(id=data.id, mac=data.mac)
    session.add(device)

    if data.id[0] == "B":
        prefs_dict = data.prefs.model_dump() if isinstance(data.prefs, BlindPrefs) else data.prefs
        blind = Blind(id=data.id, **prefs_dict)
        session.add(blind)

    elif data.id[0] == "L":
        session.add(Light(id=data.id))

    # Remove device from pending table
    session.delete(pending)
    
    # Save changes on db or throw an error before sending new config to the device
    try:
        session.commit()
    except Exception as e:
        session.rollback()
        raise HTTPException(status_code=500, detail=f"Database error during configuration: {e}")

    # Send new ID + prefs to device via MQTT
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
    else:
        mqtt.publish(f"def/{data.mac}/a", device_id_bytes)

    return {"configured": { "id": data.id, "mac": data.mac}}