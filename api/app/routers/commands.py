from fastapi import APIRouter, Depends, HTTPException
from sqlmodel import Session, select
from db.database import get_session
from db.models import Device
from lock import ensure_unlocked
import mqtt

router = APIRouter(prefix="/commands/{id}", tags=["Commands"])

CMD_UP    = 0xC0
CMD_DOWN  = 0xC1
CMD_STOP  = 0xC2
CMD_PING  = 0xC3
CMD_STATE = 0xC4

# Lights take the same bytes: up turns on, down turns off, stop toggles
CMD_ON     = CMD_UP
CMD_OFF    = CMD_DOWN
CMD_TOGGLE = CMD_STOP


def _get_device(id: str, session: Session) -> Device:
    device = session.exec(select(Device).where(Device.id == id)).first()
    if not device:
        raise HTTPException(status_code=404, detail="Device not found")
    return device


def _cmd(id: str, byte: int):
    mqtt.publish(f"tp/{id}/c", bytes([byte]))


@router.post("/up")
def up(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_unlocked(id, session)
    _cmd(id, CMD_UP)
    return {"sent": "UP", "device": id}


@router.post("/down")
def down(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_unlocked(id, session)
    _cmd(id, CMD_DOWN)
    return {"sent": "DOWN", "device": id}


@router.post("/stop")
def stop(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_unlocked(id, session)
    _cmd(id, CMD_STOP)
    return {"sent": "STOP", "device": id}


@router.post("/ping")
def ping(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    _cmd(id, CMD_PING)
    return {"sent": "PING", "device": id}


@router.post("/state")
def state(id: str, session: Session = Depends(get_session)):
    _get_device(id, session)
    _cmd(id, CMD_STATE)
    return {"sent": "STATE", "device": id}


@router.post("/set/{value}")
def set_pos(id: str, value: int, session: Session = Depends(get_session)):
    if not (0 <= value <= 100):
        raise HTTPException(status_code=422, detail="Position must be between 0 and 100")
    _get_device(id, session)
    ensure_unlocked(id, session)
    _cmd(id, value)
    return {"sent": "SET", "value": value, "device": id}

# LIGHTS


def _light_cmd(id: str, byte: int, name: str, session: Session):
    device = _get_device(id, session)
    if device.id[0] != "L":
        raise HTTPException(status_code=422, detail="Not a light")
    ensure_unlocked(id, session)
    _cmd(id, byte)
    return {"sent": name, "device": id}


@router.post("/on")
def on(id: str, session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_ON, "ON", session)


@router.post("/off")
def off(id: str, session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_OFF, "OFF", session)


@router.post("/toggle")
def toggle(id: str, session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_TOGGLE, "TOGGLE", session)
