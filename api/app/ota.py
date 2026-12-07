"""Bulk OTA: update every switch of a kind, or a chosen list, with the active firmware.

Switches download the binary from the Pi, so they go in small waves instead of all at once:
each wave waits until its switches reboot reporting the new version (or time out) before the
next one starts. Only one rollout runs at a time; its progress is kept in memory and pushed on
the WebSocket as `ota_progress`."""

import asyncio
import time
from datetime import datetime
from typing import Optional

from fastapi import HTTPException
from sqlmodel import Session, select

from connections import manager
from db.database import engine
from db.models import Device, FirmwareInfo
from lock import MIN_FIRMWARE, is_locked
import lights as lights_mod
import mqtt

CMD_OTA = 0xA0
POLL_SECONDS = 2
KINDS = ("lights", "blinds")

_job: Optional[dict] = None
_task: Optional[asyncio.Task] = None


def kind_of(device_id: str) -> str:
    return "lights" if lights_mod.is_light_switch(device_id) else "blinds"


def _reported(version: Optional[str]) -> Optional[tuple]:
    # Devices report each version byte in hex ("02.01.0a")
    try:
        return tuple(int(p, 16) for p in version.split("."))
    except (AttributeError, ValueError):
        return None


def _published(version: str) -> tuple:
    # Firmware rows keep it in decimal ("2.1.10")
    return tuple(int(p) for p in version.split("."))


def _fmt(v: Optional[tuple]) -> Optional[str]:
    return ".".join(str(n) for n in v) if v else None


def _active_firmware(kind: str, session: Session) -> Optional[FirmwareInfo]:
    query = select(FirmwareInfo).where(FirmwareInfo.active == True)
    query = query.where(FirmwareInfo.target == "lights") if kind == "lights" else query.where(FirmwareInfo.target != "lights")
    return session.exec(query).first()


def _resolve_devices(target: Optional[str], ids: Optional[list[str]], session: Session) -> list[Device]:
    if ids:
        devices, unknown = [], []
        for raw in dict.fromkeys(i.strip() for i in ids if i.strip()):
            dev = session.get(Device, raw)
            if not dev and raw.startswith("L"):
                # A logical light: update the switch that drives its relay
                master = lights_mod.find_master_channel(raw, session)
                dev = master[0] if master else None
            if dev:
                if dev not in devices:
                    devices.append(dev)
            else:
                unknown.append(raw)
        if unknown:
            raise HTTPException(status_code=404, detail=f"Unknown devices: {', '.join(unknown)}")
        return devices

    if target not in (*KINDS, "all"):
        raise HTTPException(status_code=422, detail="Give a target (lights, blinds or all) or a list of ids")
    devices = session.exec(select(Device).order_by(Device.id)).all()
    return [d for d in devices if target == "all" or kind_of(d.id) == target]


def plan(
    target: Optional[str],
    ids: Optional[list[str]],
    version: Optional[str],
    force: bool,
    include_offline: bool,
    session: Session,
) -> list[dict]:
    devices = _resolve_devices(target, ids, session)
    firmwares = {k: _active_firmware(k, session) for k in KINDS}

    # The switch installs whatever is active; `version` only guards against updating to the wrong one
    if version:
        kinds = {kind_of(d.id) for d in devices}
        for k in kinds:
            fw = firmwares[k]
            if fw and _published(fw.version) != _published(version):
                raise HTTPException(status_code=409, detail=f"The active {k} firmware is {fw.version}, not {version}")

    items = []
    for dev in devices:
        kind = kind_of(dev.id)
        fw = firmwares[kind]
        current = _reported(dev.firmware_version)
        item = {
            "id": dev.id,
            "name": dev.name,
            "kind": kind,
            "from": _fmt(current),
            "to": fw.version if fw else None,
            "status": "queued",
            "detail": "",
        }
        if not fw:
            item.update(status="skipped", detail=f"no active {kind} firmware")
        elif not dev.online and not include_offline:
            item.update(status="skipped", detail="offline")
        elif current == _published(fw.version) and not force:
            item.update(status="skipped", detail="already up to date")
        elif kind == "blinds" and _published(fw.version) < MIN_FIRMWARE and is_locked(dev.id, session):
            item.update(status="skipped", detail="locked, that firmware can't keep the lock")
        items.append(item)
    return items


def snapshot() -> Optional[dict]:
    if not _job:
        return None
    counts: dict[str, int] = {}
    for item in _job["devices"]:
        counts[item["status"]] = counts.get(item["status"], 0) + 1
    return {**{k: v for k, v in _job.items() if k != "devices"}, "counts": counts, "devices": _job["devices"]}


def is_running() -> bool:
    return _task is not None and not _task.done()


async def _push():
    await manager.broadcast({"event": "ota_progress", "data": snapshot()})


def _device_back(device_id: str, target: tuple, sent_at: float) -> bool:
    if mqtt.last_boot(device_id) < sent_at:
        return False
    with Session(engine) as session:
        dev = session.get(Device, device_id)
        return bool(dev and dev.online and _reported(dev.firmware_version) == target)


async def _update_one(item: dict, timeout: float):
    target = _published(item["to"])
    sent_at = time.time()
    item.update(status="updating", detail="")
    mqtt.publish(f"tp/{item['id']}/a", bytes([CMD_OTA, *target]))
    await _push()

    while time.time() - sent_at < timeout:
        await asyncio.sleep(POLL_SECONDS)
        if _device_back(item["id"], target, sent_at):
            item.update(status="updated", detail=f"{round(time.time() - sent_at)} s")
            return

    # Not back in time: maybe it refused (a blind moving), failed the download or is still flashing
    with Session(engine) as session:
        dev = session.get(Device, item["id"])
        now = _fmt(_reported(dev.firmware_version)) if dev else None
    item.update(status="failed", detail=f"not back on {item['to']} after {round(timeout)} s (reports {now})")


async def _run(concurrency: int, timeout: float):
    queued = [i for i in _job["devices"] if i["status"] == "queued"]
    try:
        for start in range(0, len(queued), concurrency):
            wave = queued[start:start + concurrency]
            await asyncio.gather(*(_update_one(i, timeout) for i in wave))
            await _push()
        _job["state"] = "done"
    except asyncio.CancelledError:
        for item in _job["devices"]:
            if item["status"] == "queued":
                item.update(status="cancelled", detail="")
            elif item["status"] == "updating":
                item.update(status="cancelled", detail="OTA already sent, check its version later")
        _job["state"] = "cancelled"
        raise
    finally:
        _job["finished_at"] = datetime.now().isoformat(timespec="seconds")
        await _push()


async def start(items: list[dict], concurrency: int, timeout: float) -> dict:
    global _job, _task
    if is_running():
        raise HTTPException(status_code=409, detail="An OTA rollout is already running")
    _job = {
        "state": "running",
        "started_at": datetime.now().isoformat(timespec="seconds"),
        "finished_at": None,
        "concurrency": concurrency,
        "timeout": timeout,
        "devices": items,
    }
    _task = asyncio.create_task(_run(concurrency, timeout))
    return snapshot()


def cancel() -> Optional[dict]:
    """Stops queueing new switches; the ones already downloading finish on their own."""
    if not is_running():
        raise HTTPException(status_code=409, detail="No OTA rollout is running")
    _job["state"] = "cancelling"
    _task.cancel()
    return snapshot()
