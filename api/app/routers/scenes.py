from typing import Literal, Optional
from fastapi import APIRouter, Depends, HTTPException, Request
from pydantic import BaseModel
from sqlmodel import Session, select

import auth
from auth import require_admin
from db.database import get_session
from db.models import Device, Scene, SwitchChannel
import lights as lights_mod
import mqtt
import scenes as scenes_mod

router = APIRouter(prefix="/scenes", tags=["Scenes"])


class SceneActionPayload(BaseModel):
    kind: Literal["light", "blind", "all_lights"]
    id: Optional[str] = None
    op: str
    value: Optional[int] = None


class ScenePayload(BaseModel):
    name: str
    icon: str = "sparkles"
    actions: list[SceneActionPayload] = []


def _validate_actions(actions: list[SceneActionPayload]) -> list[dict]:
    cleaned: list[dict] = []
    for a in actions:
        if a.kind == "all_lights":
            if a.op not in ("on", "off", "toggle"):
                raise HTTPException(status_code=422, detail="all_lights op must be on, off or toggle")
            cleaned.append({"kind": "all_lights", "op": a.op})
        elif a.kind == "light":
            if not a.id or not a.id.startswith("L"):
                raise HTTPException(status_code=422, detail="light action requires a valid light id (Lzzdd)")
            if a.op not in ("on", "off", "toggle"):
                raise HTTPException(status_code=422, detail="light op must be on, off or toggle")
            cleaned.append({"kind": "light", "id": a.id, "op": a.op})
        elif a.kind == "blind":
            if not a.id or not a.id.startswith("B"):
                raise HTTPException(status_code=422, detail="blind action requires a valid blind id (Bzzdd)")
            if a.op not in ("up", "down", "stop", "set"):
                raise HTTPException(status_code=422, detail="blind op must be up, down, stop or set")
            if a.op == "set":
                if a.value is None or not (0 <= a.value <= 100):
                    raise HTTPException(status_code=422, detail="blind set action requires value 0..100")
                cleaned.append({"kind": "blind", "id": a.id, "op": "set", "value": int(a.value)})
            else:
                cleaned.append({"kind": "blind", "id": a.id, "op": a.op})
    return cleaned


def _serialize_scene(scene: Scene, channels: list[SwitchChannel]) -> dict:
    bound = [
        {"switch_id": c.switch_id, "channel": c.channel, "name": c.name}
        for c in channels
        if c.scene_id == scene.id
    ]
    return {
        "id":       scene.id,
        "name":     scene.name,
        "icon":     scene.icon,
        "actions":  scene.actions or [],
        "bindings": bound,
    }


def _next_scene_id(session: Session) -> int:
    used = {s.id for s in session.exec(select(Scene)).all() if s.id is not None}
    for candidate in range(1, 256):
        if candidate not in used:
            return candidate
    raise HTTPException(status_code=409, detail="Maximum of 255 scenes reached")


@router.get("")
def list_scenes(session: Session = Depends(get_session)):
    rows = sorted(session.exec(select(Scene)).all(), key=lambda s: s.id or 0)
    channels = session.exec(select(SwitchChannel)).all()
    return [_serialize_scene(s, channels) for s in rows]


@router.post("", dependencies=[Depends(require_admin)])
def create_scene(data: ScenePayload, session: Session = Depends(get_session)):
    name = data.name.strip()
    if not name:
        raise HTTPException(status_code=422, detail="Scene name is required")
    actions = _validate_actions(data.actions)
    scene_id = _next_scene_id(session)
    scene = Scene(
        id=scene_id,
        name=name,
        icon=(data.icon or "sparkles").strip() or "sparkles",
        actions=actions,
    )
    session.add(scene)
    session.commit()
    session.refresh(scene)
    mqtt._push("scenes_updated", {"id": scene.id})
    return _serialize_scene(scene, [])


@router.put("/{scene_id}", dependencies=[Depends(require_admin)])
def update_scene(scene_id: int, data: ScenePayload, session: Session = Depends(get_session)):
    scene = session.get(Scene, scene_id)
    if not scene:
        raise HTTPException(status_code=404, detail="Scene not found")
    name = data.name.strip()
    if not name:
        raise HTTPException(status_code=422, detail="Scene name is required")
    scene.name = name
    scene.icon = (data.icon or "sparkles").strip() or "sparkles"
    scene.actions = _validate_actions(data.actions)
    session.add(scene)
    session.commit()
    session.refresh(scene)
    channels = session.exec(select(SwitchChannel).where(SwitchChannel.scene_id == scene_id)).all()
    mqtt._push("scenes_updated", {"id": scene.id})
    return _serialize_scene(scene, channels)


@router.delete("/{scene_id}", dependencies=[Depends(require_admin)])
def delete_scene(scene_id: int, session: Session = Depends(get_session)):
    scene = session.get(Scene, scene_id)
    if not scene:
        raise HTTPException(status_code=404, detail="Scene not found")

    affected_channels = session.exec(
        select(SwitchChannel).where(SwitchChannel.scene_id == scene_id)
    ).all()
    affected_switches: set[str] = set()
    for ch in affected_channels:
        ch.scene_id = None
        session.add(ch)
        affected_switches.add(ch.switch_id)

    session.delete(scene)
    session.commit()

    # Re-push updated sceneId[2] to every switch that referenced this scene
    for switch_id in affected_switches:
        dev = session.get(Device, switch_id)
        if not dev:
            continue
        channels = lights_mod.get_switch_channels(switch_id, session)
        mqtt.mark_config_dirty(switch_id)
        mqtt.publish(
            f"tp/{switch_id}/a",
            bytes([lights_mod.CMD_SET_SCENES]) + lights_mod.pack_scenes(channels, dev.channels),
        )

    mqtt._push("scenes_updated", {"deleted": scene_id})
    return {"deleted": scene_id, "updated_switches": sorted(affected_switches)}


@router.post("/{scene_id}/run")
def run_scene(scene_id: int, request: Request, session: Session = Depends(get_session)):
    scene = session.get(Scene, scene_id)
    if not scene:
        raise HTTPException(status_code=404, detail="Scene not found")
    result = scenes_mod.execute_scene(scene, session, mqtt.publish, allow_locked=auth.is_admin(request))
    mqtt._push("scene_triggered", {
        "scene_id":  scene.id,
        "name":      scene.name,
        "switch_id": None,
        "channel":   None,
    })
    return result
