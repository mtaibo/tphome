from sqlmodel import Session, select
from db.models import Device, Config, Scene, SwitchChannel
import lights as lights_mod
import lock as lock_mod

CMD_UP     = 0xC0
CMD_DOWN   = 0xC1
CMD_STOP   = 0xC2
CMD_ON     = CMD_UP
CMD_OFF    = CMD_DOWN
CMD_TOGGLE = CMD_STOP

LIGHT_OPS = {"on": CMD_ON, "off": CMD_OFF, "toggle": CMD_TOGGLE}
BLIND_OPS = {"up": CMD_UP, "down": CMD_DOWN, "stop": CMD_STOP}


def _send_light_op(light_id: str, op_byte: int, session: Session, publish_fn, allow_locked: bool = False) -> str:
    """Execute one light action. Returns 'ok', 'locked', or 'missing'."""
    master = lights_mod.find_master_channel(light_id, session)
    if master:
        dev, ch = master
        if not allow_locked and (lock_mod.is_locked(light_id, session) or lock_mod.is_locked(dev.id, session, channel=ch.channel)):
            return "locked"
        target_ch = ch.channel if (ch.channel > 0 or dev.channels > 1) else None
        payload = bytes([op_byte]) if target_ch is None else bytes([op_byte, target_ch])
        publish_fn(f"tp/{dev.id}/c", payload)
        return "ok"

    dev = session.get(Device, light_id)
    if not dev:
        return "missing"
    if not allow_locked and lock_mod.is_locked(light_id, session):
        return "locked"
    publish_fn(f"tp/{dev.id}/c", bytes([op_byte]))
    return "ok"


def _send_blind_op(blind_id: str, op: str, value: int | None, session: Session, publish_fn, allow_locked: bool = False) -> str:
    dev = session.get(Device, blind_id)
    if not dev or not blind_id.startswith("B"):
        return "missing"
    if not allow_locked and lock_mod.is_locked(blind_id, session):
        return "locked"
    if op == "set":
        if value is None or not (0 <= int(value) <= 100):
            return "missing"
        publish_fn(f"tp/{blind_id}/c", bytes([int(value)]))
        return "ok"
    cmd_byte = BLIND_OPS.get(op)
    if cmd_byte is None:
        return "missing"
    publish_fn(f"tp/{blind_id}/c", bytes([cmd_byte]))
    return "ok"


def execute_scene(scene: Scene, session: Session, publish_fn, allow_locked: bool = False) -> dict:
    """Run every action in a Scene, skipping locked (unless allow_locked) or missing targets."""
    executed = 0
    skipped_locked = 0
    skipped_missing = 0

    for action in (scene.actions or []):
        kind = action.get("kind")
        op   = action.get("op")

        if kind == "all_lights":
            op_byte = LIGHT_OPS.get(op)
            if op_byte is None:
                continue
            # Collect every logical light from Config and every MASTER channel
            light_ids: list[str] = []
            seen: set[str] = set()
            cfg = session.get(Config, 1)
            cfg_lights = cfg.devices.get("lights", {}) if cfg and cfg.devices else {}
            for lid in cfg_lights.keys():
                if lid not in seen:
                    seen.add(lid)
                    light_ids.append(lid)
            for ch in session.exec(select(SwitchChannel).where(SwitchChannel.role == lights_mod.ROLE_MASTER)).all():
                if ch.light_id and ch.light_id not in seen:
                    seen.add(ch.light_id)
                    light_ids.append(ch.light_id)

            for lid in light_ids:
                res = _send_light_op(lid, op_byte, session, publish_fn, allow_locked=allow_locked)
                if res == "ok":
                    executed += 1
                elif res == "locked":
                    skipped_locked += 1
                else:
                    skipped_missing += 1

        elif kind == "light":
            lid = action.get("id")
            op_byte = LIGHT_OPS.get(op)
            if not lid or op_byte is None:
                continue
            res = _send_light_op(lid, op_byte, session, publish_fn, allow_locked=allow_locked)
            if res == "ok":
                executed += 1
            elif res == "locked":
                skipped_locked += 1
            else:
                skipped_missing += 1

        elif kind == "blind":
            bid = action.get("id")
            if not bid:
                continue
            res = _send_blind_op(bid, op, action.get("value"), session, publish_fn, allow_locked=allow_locked)
            if res == "ok":
                executed += 1
            elif res == "locked":
                skipped_locked += 1
            else:
                skipped_missing += 1

    return {
        "scene_id":        scene.id,
        "name":            scene.name,
        "executed":        executed,
        "skipped_locked":  skipped_locked,
        "skipped_missing": skipped_missing,
    }
