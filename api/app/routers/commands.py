from fastapi import APIRouter, Depends, HTTPException, Query, Request
from sqlmodel import Session, select
from db.database import get_session
from db.models import Device
from lock import ensure_can_control
import lights as lights_mod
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


def _cmd(id: str, byte: int, channel: int | None = None):
    payload = bytes([byte]) if channel is None else bytes([byte, channel])
    mqtt.publish(f"tp/{id}/c", payload)


def _resolve_target(id: str, session: Session) -> tuple[Device, int | None]:
    """Resolve a physical device or a logical light Lzzdd to (physical Device, channel)."""
    device = session.get(Device, id)
    if device:
        return device, None
    if id.startswith("L"):
        master = lights_mod.find_master_channel(id, session)
        if master:
            return master[0], master[1].channel
    raise HTTPException(status_code=404, detail="Device not found")


@router.post("/up")
def up(id: str, request: Request, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_can_control(id, session, request)
    _cmd(id, CMD_UP)
    return {"sent": "UP", "device": id}


@router.post("/down")
def down(id: str, request: Request, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_can_control(id, session, request)
    _cmd(id, CMD_DOWN)
    return {"sent": "DOWN", "device": id}


@router.post("/stop")
def stop(id: str, request: Request, session: Session = Depends(get_session)):
    _get_device(id, session)
    ensure_can_control(id, session, request)
    _cmd(id, CMD_STOP)
    return {"sent": "STOP", "device": id}


@router.post("/ping")
def ping(id: str, session: Session = Depends(get_session)):
    device, _ = _resolve_target(id, session)
    _cmd(device.id, CMD_PING)
    return {"sent": "PING", "device": device.id}


@router.post("/state")
def state(id: str, session: Session = Depends(get_session)):
    device, _ = _resolve_target(id, session)
    _cmd(device.id, CMD_STATE)
    return {"sent": "STATE", "device": device.id}


@router.post("/set/{value}")
def set_pos(id: str, value: int, request: Request, session: Session = Depends(get_session)):
    if not (0 <= value <= 100):
        raise HTTPException(status_code=422, detail="Position must be between 0 and 100")
    _get_device(id, session)
    ensure_can_control(id, session, request)
    _cmd(id, value)
    return {"sent": "SET", "value": value, "device": id}


# LIGHTS (logical Lzzdd or physical switch Szzdd with ?channel=0|1)


def _light_cmd(id: str, byte: int, name: str, channel: int | None, request: Request, session: Session):
    if id.startswith("L"):
        master = lights_mod.find_master_channel(id, session)
        if master:
            dev, ch = master
            ensure_can_control(id, session, request)
            # Send 1-byte for 1G/legacy ch0 (compatible with v1.0.x), 2-byte for ch>0 or 2G
            target_ch = ch.channel if (ch.channel > 0 or dev.channels > 1) else None
            _cmd(dev.id, byte, target_ch)
            return {"sent": name, "device": id, "switch": dev.id, "channel": ch.channel}
        # Legacy fallback: Light device with no SwitchChannel row
        dev = _get_device(id, session)
        ensure_can_control(id, session, request)
        _cmd(dev.id, byte)
        return {"sent": name, "device": id}

    if id.startswith("S"):
        dev = _get_device(id, session)
        ch_idx = 0 if channel is None else channel
        if not (0 <= ch_idx < dev.channels):
            raise HTTPException(status_code=422, detail="Invalid channel index")
        ensure_can_control(dev.id, session, request, channel=ch_idx)
        _cmd(dev.id, byte, ch_idx)
        return {"sent": name, "device": dev.id, "channel": ch_idx}

    raise HTTPException(status_code=422, detail="Not a light")


@router.post("/on")
def on(id: str, request: Request, channel: int | None = Query(default=None), session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_ON, "ON", channel, request, session)


@router.post("/off")
def off(id: str, request: Request, channel: int | None = Query(default=None), session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_OFF, "OFF", channel, request, session)


@router.post("/toggle")
def toggle(id: str, request: Request, channel: int | None = Query(default=None), session: Session = Depends(get_session)):
    return _light_cmd(id, CMD_TOGGLE, "TOGGLE", channel, request, session)
