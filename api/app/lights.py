import json
import struct
from typing import Optional
from sqlmodel import Session, select
from db.models import Device, Light, SwitchChannel

MAX_CHANNELS = 2
NO_PIN = 255

ROLE_OFF       = 0
ROLE_MASTER    = 1
ROLE_SATELLITE = 2

CH_FLAG_LOCKED = 0x01

CMD_SET_PREFS   = 0xA5
CMD_SET_CHANNEL = 0xA7
CMD_SET_PINS    = 0xA8
CMD_SET_SCENES  = 0xA9

PRESET_BSEED_1G = 0
PRESET_BSEED_2G = 1

# Exact 10-byte Pins::BoardPins layouts matching firmware/include/hardware/bk7231n/pinout.h
BSEED_1G_PINS = bytes([1, 7, 9, 23, 8, NO_PIN, 20, NO_PIN, 24, NO_PIN])
BSEED_2G_PINS = bytes([2, 7, 9, 23, 6, 10, NO_PIN, 22, 24, 20])


def is_light_switch(device_id: str) -> bool:
    return bool(device_id) and device_id[0] in ("L", "S")


def encode_light_id(light_id: Optional[str]) -> int:
    """'L0502' -> 0x0502 (zone << 8 | device); None/empty -> 0."""
    if not light_id or len(light_id) < 5 or light_id[0] != "L":
        return 0
    try:
        zone = int(light_id[1:3])
        dev  = int(light_id[3:5])
        return ((zone & 0xFF) << 8) | (dev & 0xFF)
    except ValueError:
        return 0


def decode_light_id(val: int) -> Optional[str]:
    if not val:
        return None
    zone = (val >> 8) & 0xFF
    dev  = val & 0xFF
    return f"L{zone:02d}{dev:02d}"


def pack_channel_binding(ch: SwitchChannel) -> bytes:
    """6-byte firmware Settings::ChannelBinding."""
    flags = CH_FLAG_LOCKED if ch.locked else 0
    return struct.pack(
        "<HBBBB",
        encode_light_id(ch.light_id),
        ch.role & 0xFF,
        ch.relay_idx & 0xFF,
        ch.power_on & 0xFF,
        flags,
    )


def unpack_channel_binding(buf: bytes) -> dict:
    light_val, role, relay_idx, power_on, flags = struct.unpack("<HBBBB", buf[:6])
    return {
        "light_id":  decode_light_id(light_val),
        "role":      role,
        "relay_idx": relay_idx,
        "power_on":  power_on,
        "locked":    bool(flags & CH_FLAG_LOCKED),
    }


def pack_prefs(channels: list[SwitchChannel]) -> bytes:
    """12-byte firmware Settings::Prefs (2 x ChannelBinding)."""
    by_idx = {c.channel: c for c in channels}
    out = bytearray()
    for idx in range(MAX_CHANNELS):
        ch = by_idx.get(idx)
        if ch:
            out += pack_channel_binding(ch)
        else:
            out += struct.pack("<HBBBB", 0, ROLE_OFF, NO_PIN, 2, 0)
    return bytes(out)


def pack_board_pins(
    channels: int,
    led_net: int,
    backlight: int,
    zero_cross: int,
    btn: list[int],
    led: list[int],
    relay: list[int],
) -> bytes:
    """10-byte firmware Pins::BoardPins."""
    b = (btn + [NO_PIN, NO_PIN])[:2]
    l = (led + [NO_PIN, NO_PIN])[:2]
    r = (relay + [NO_PIN, NO_PIN])[:2]
    return struct.pack(
        "<BBBBBBBBBB",
        channels, led_net, backlight, zero_cross,
        b[0], b[1], l[0], l[1], r[0], r[1],
    )


def unpack_board_pins(buf: bytes) -> dict:
    """Decode 10-byte firmware Pins::BoardPins into a JSON-friendly dict."""
    ch, led_net, backlight, zero_cross, b0, b1, l0, l1, r0, r1 = struct.unpack("<BBBBBBBBBB", buf[:10])
    return {
        "channels":   ch,
        "led_net":    led_net,
        "backlight":  backlight,
        "zero_cross": zero_cross,
        "btn":        [b0, b1],
        "led":        [l0, l1],
        "relay":      [r0, r1],
    }


def preset_for_device(device: Device) -> Optional[int]:
    if device.pins_json:
        return None
    if device.board_preset in (PRESET_BSEED_1G, PRESET_BSEED_2G):
        return device.board_preset
    return PRESET_BSEED_2G if device.channels >= 2 else PRESET_BSEED_1G


def board_pins_for_device(device: Device) -> bytes:
    """Authoritative 10-byte BoardPins for a light switch according to DB."""
    if device.pins_json:
        try:
            d = json.loads(device.pins_json)
            return pack_board_pins(
                channels=int(d.get("channels", device.channels)),
                led_net=int(d.get("led_net", 7)),
                backlight=int(d.get("backlight", 9)),
                zero_cross=int(d.get("zero_cross", 23)),
                btn=[int(x) for x in d.get("btn", [8, NO_PIN])],
                led=[int(x) for x in d.get("led", [20, NO_PIN])],
                relay=[int(x) for x in d.get("relay", [24, NO_PIN])],
            )
        except Exception:
            pass
    preset = preset_for_device(device)
    return BSEED_2G_PINS if preset == PRESET_BSEED_2G else BSEED_1G_PINS


def board_info_for_device(device: Device) -> dict:
    return {
        "preset": preset_for_device(device),
        "pins":   unpack_board_pins(board_pins_for_device(device)),
    }


def pack_scenes(channels: list[SwitchChannel], max_channels: int = MAX_CHANNELS) -> bytes:
    """2-byte firmware sceneId[MAX_CHANNELS] (0 = none, 1..255 = scene ID)."""
    by_idx = {c.channel: c for c in channels}
    out = bytearray()
    for idx in range(MAX_CHANNELS):
        ch = by_idx.get(idx) if idx < max_channels else None
        sid = ch.scene_id if (ch and ch.scene_id and 1 <= ch.scene_id <= 255) else 0
        out.append(sid)
    return bytes(out)


def find_master_channel(light_id: str, session: Session) -> Optional[tuple[Device, SwitchChannel]]:
    """Find the physical switch + channel that owns the relay for logical light `light_id`."""
    ch = session.exec(
        select(SwitchChannel).where(
            SwitchChannel.light_id == light_id,
            SwitchChannel.role == ROLE_MASTER,
        )
    ).first()
    if ch:
        dev = session.get(Device, ch.switch_id)
        if dev:
            return dev, ch
    return None


def get_switch_channels(switch_id: str, session: Session) -> list[SwitchChannel]:
    return sorted(
        session.exec(select(SwitchChannel).where(SwitchChannel.switch_id == switch_id)).all(),
        key=lambda c: c.channel,
    )


def ensure_switch_channels(device: Device, session: Session) -> list[SwitchChannel]:
    """Guarantee SwitchChannel rows exist for 0 .. device.channels - 1."""
    existing = {c.channel: c for c in get_switch_channels(device.id, session)}
    created = False
    for idx in range(max(1, min(device.channels, MAX_CHANNELS))):
        if idx not in existing:
            ch = SwitchChannel(
                switch_id=device.id,
                channel=idx,
                name="",
                light_id=device.id if (idx == 0 and device.id.startswith("L")) else None,
                role=ROLE_MASTER if idx == 0 else ROLE_OFF,
                relay_idx=idx if idx == 0 else NO_PIN,
                power_on=2,
                locked=False,
            )
            session.add(ch)
            existing[idx] = ch
            created = True
    if created:
        session.commit()
    return [existing[i] for i in sorted(existing)]


def ensure_light_row(light_id: Optional[str], session: Session, power_on: int = 2) -> Optional[Light]:
    if not light_id or not light_id.startswith("L"):
        return None
    light = session.get(Light, light_id)
    if not light:
        light = Light(id=light_id, power_on=power_on)
        session.add(light)
    return light


def serialize_channel(ch: SwitchChannel) -> dict:
    return {
        "channel":   ch.channel,
        "name":      ch.name,
        "light_id":  ch.light_id,
        "role":      ch.role,
        "relay_idx": ch.relay_idx,
        "power_on":  ch.power_on,
        "locked":    ch.locked,
        "scene_id":  ch.scene_id,
    }
