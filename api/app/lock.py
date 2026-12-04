from fastapi import HTTPException
from sqlmodel import Session, select
from db.models import Blind, Light

CMD_SET_LOCK = 0xA6

# First blind firmware that understands SET_LOCK, older ones would silently ignore it.
# Every light firmware has it.
MIN_FIRMWARE = (2, 3, 0)


def supports_lock(device_id: str, firmware_version: str | None) -> bool:
    if device_id[:1] == "L": return True
    # Stored as the hex of each version byte, "02.03.00"
    try: return tuple(int(part, 16) for part in firmware_version.split(".")) >= MIN_FIRMWARE
    except (AttributeError, ValueError): return False


def lockable(id: str, session: Session) -> Blind | Light | None:
    """The row that keeps the device's lock: its Blind or Light, None for other kinds"""
    model = {"B": Blind, "L": Light}.get(id[:1])
    return session.exec(select(model).where(model.id == id)).first() if model else None


def is_locked(id: str, session: Session) -> bool:
    row = lockable(id, session)
    return bool(row and row.locked)


def ensure_unlocked(id: str, session: Session):
    if is_locked(id, session):
        raise HTTPException(status_code=423, detail="Device locked by an admin")
