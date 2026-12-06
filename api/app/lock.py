from fastapi import HTTPException, Request
from sqlmodel import Session, select
from db.models import Blind, Light, SwitchChannel
import auth
import lights as lights_mod

CMD_SET_LOCK = 0xA6

# First blind firmware that understands SET_LOCK, older ones would silently ignore it.
# Every light firmware has it.
MIN_FIRMWARE = (2, 3, 0)


def supports_lock(device_id: str, firmware_version: str | None) -> bool:
    if lights_mod.is_light_switch(device_id):
        return True
    # Stored as the hex of each version byte, "02.03.00"
    try:
        return tuple(int(part, 16) for part in firmware_version.split(".")) >= MIN_FIRMWARE
    except (AttributeError, ValueError):
        return False


def lockable(id: str, session: Session) -> Blind | Light | None:
    """The row that keeps a blind's or logical light's lock."""
    model = {"B": Blind, "L": Light}.get(id[:1])
    return session.exec(select(model).where(model.id == id)).first() if model else None


def is_locked(id: str, session: Session, channel: int | None = None) -> bool:
    if id[:1] == "B":
        row = session.get(Blind, id)
        return bool(row and row.locked)

    if id[:1] == "S":
        channels = lights_mod.get_switch_channels(id, session)
        if channel is not None:
            ch = next((c for c in channels if c.channel == channel), None)
            if ch and ch.locked:
                return True
        return bool(channels and all(c.locked for c in channels))

    if id[:1] == "L":
        row = session.get(Light, id)
        if row and row.locked:
            return True
        master = lights_mod.find_master_channel(id, session)
        if master and master[1].locked:
            return True

    return False


def ensure_unlocked(id: str, session: Session, channel: int | None = None):
    if is_locked(id, session, channel=channel):
        raise HTTPException(status_code=423, detail="Device locked by an admin")


def ensure_can_control(
    id: str,
    session: Session,
    request: Request | None = None,
    channel: int | None = None,
):
    """Unlocked devices can be moved by anyone; locked devices can still be moved by an admin."""
    if is_locked(id, session, channel=channel):
        if request is not None and auth.is_admin(request):
            return
        raise HTTPException(status_code=423, detail="Device locked by an admin")
