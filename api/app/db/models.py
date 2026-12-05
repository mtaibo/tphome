from sqlmodel import SQLModel, Field, Column
from sqlalchemy import JSON
from typing import Optional
from datetime import datetime


class Device(SQLModel, table=True):
    id: str = Field(primary_key=True)

    # Hardware
    mac: str
    firmware_version: Optional[str] = None
    channels: int = 1
    name: str = ""
    board_preset: Optional[int] = None      # 0=Bseed 1G, 1=Bseed 2G, None=custom/blind
    pins_json: Optional[str] = None         # JSON BoardPins when custom

    # Connection
    online: bool = False
    last_seen: Optional[datetime] = None


class Config(SQLModel, table=True):
    id: int = Field(default=1, primary_key=True) # Just 1 row

    devices: dict = Field(sa_column=Column(JSON))
    map: dict = Field(sa_column=Column(JSON))


class PendingDevice(SQLModel, table=True):
    mac: str = Field(primary_key=True)


class Blind(SQLModel, table=True):
    id: str = Field(foreign_key="device.id", primary_key=True)

    # Prefs
    up_time: int = 0
    down_time: int = 0
    down_pos: int = 0
    inverted_relays: bool = False

    # State
    position: int = 0
    motor_state: int = 0

    # Admin lock, what the admin asked for: resent to the switch until it reports the same
    locked: bool = False


class Light(SQLModel, table=True):
    id: str = Field(primary_key=True)

    # Prefs: what the light does when the switch powers up, 0 off, 1 on, 2 as it was
    power_on: int = 2

    # State
    on: bool = False

    # Admin lock, same as the blinds'
    locked: bool = False


class SwitchChannel(SQLModel, table=True):
    """One physical button/channel (0..1) on a 1G/2G light switch (L* or S*)."""
    switch_id: str = Field(foreign_key="device.id", primary_key=True)
    channel: int = Field(primary_key=True)  # 0 or 1

    name: str = ""                          # Friendly button label (stored in TPCloud only)
    light_id: Optional[str] = None          # Target logical light e.g. "L0502"
    role: int = 1                           # 0=OFF, 1=MASTER, 2=SATELLITE
    relay_idx: int = 0                      # Local relay 0..1 or 255 (none)
    power_on: int = 2                       # 0=off, 1=on, 2=last
    locked: bool = False                    # Per-channel admin lock
    scene_id: Optional[int] = None          # Optional Scene ID (1..255) triggered on 2s hold


class Scene(SQLModel, table=True):
    """User-defined automation scene (ID 1..255, also triggerable from a 2s switch hold)."""
    id: Optional[int] = Field(default=None, primary_key=True)
    name: str
    icon: str = "sparkles"
    actions: list = Field(default_factory=list, sa_column=Column(JSON))


class FirmwareInfo(SQLModel, table=True):
    id: int = Field(default=None, primary_key=True)
    name: str
    chip: str
    target: str
    version: str
    notes: str = ""
    features: str = ""
    size_bytes: int = 0
    sha256: str = ""
    uploaded_at: str
    active: bool = False


class DeviceLog(SQLModel, table=True):
    id: int | None = Field(default=None, primary_key=True)
    device_id: str = Field(index=True)
    timestamp: datetime = Field(default_factory=datetime.now)
    direction: str        # "rx" | "tx"
    topic: str
    payload_hex: str
    event_label: str
    event_detail: str = ""
