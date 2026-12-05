from auth import require_admin
from fastapi import APIRouter, Depends, HTTPException, UploadFile, File, Form
from fastapi.responses import FileResponse
from pydantic import BaseModel
from sqlmodel import Session, select
from sqlalchemy import update
from db.database import get_session
from db.models import FirmwareInfo
from typing import Optional
import hashlib
import json
import os
import re
from datetime import datetime

router = APIRouter(tags=["Firmware"])

# Next to the database (/app/storage, db/ on the host, in Docker) so binaries survive rebuilds;
# run without Docker, FIRMWARE_DIR points at the state folder.
FIRMWARE_DIR = os.getenv("FIRMWARE_DIR", os.path.join(os.path.dirname(os.path.dirname(__file__)), "storage", "firmwares"))
os.makedirs(FIRMWARE_DIR, exist_ok=True)


class FirmwarePatch(BaseModel):
    name: Optional[str] = None
    chip: Optional[str] = None
    target: Optional[str] = None
    version: Optional[str] = None
    notes: Optional[str] = None
    features: Optional[list[str] | str] = None
    active: Optional[bool] = None


def _get_firmware(id: int, session: Session) -> FirmwareInfo:
    fw = session.get(FirmwareInfo, id)
    if not fw:
        raise HTTPException(status_code=404, detail="Firmware not found")
    return fw


def _parse_features(raw: list[str] | str | None) -> list[str]:
    if not raw:
        return []
    items: list[str]
    if isinstance(raw, list):
        items = [str(x).strip() for x in raw]
    else:
        text = raw.strip()
        if not text:
            return []
        if text.startswith("["):
            try:
                parsed = json.loads(text)
                if isinstance(parsed, list):
                    items = [str(x).strip() for x in parsed]
                else:
                    items = [text]
            except ValueError:
                items = re.split(r"[\n,]+", text)
        else:
            items = re.split(r"[\n,]+", text)
    seen: set[str] = set()
    out: list[str] = []
    for item in items:
        if item and item not in seen:
            seen.add(item)
            out.append(item)
    return out


def _dump_features(items: list[str]) -> str:
    return json.dumps(items, ensure_ascii=False) if items else ""


def _validate_version(version: str) -> str:
    v = version.strip().lstrip("vV")
    parts = v.split(".")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        raise HTTPException(status_code=422, detail="Invalid version format: expected major.minor.patch (e.g. 2.0.3)")
    nums = [int(p) for p in parts]
    if not all(0 <= n <= 255 for n in nums):
        raise HTTPException(status_code=422, detail="Version numbers must be between 0 and 255")
    return f"{nums[0]}.{nums[1]}.{nums[2]}"


def _activate_target_group(fw: FirmwareInfo, session: Session):
    # One active firmware for lights and one for the rest: they update from different binaries.
    # Blinds were uploaded as both "blind" and "blinds", so anything but lights is one group.
    same = FirmwareInfo.target == "lights" if fw.target == "lights" else FirmwareInfo.target != "lights"
    session.exec(update(FirmwareInfo).where(FirmwareInfo.active == True, same).values(active=False))
    fw.active = True
    session.add(fw)


def _serialize(fw: FirmwareInfo) -> dict:
    file_path = os.path.join(FIRMWARE_DIR, f"{fw.id}.bin")
    size_bytes = fw.size_bytes or (os.path.getsize(file_path) if os.path.exists(file_path) else 0)
    return {
        "id": fw.id,
        "name": fw.name,
        "chip": fw.chip,
        "target": fw.target,
        "version": fw.version,
        "notes": fw.notes,
        "features": _parse_features(fw.features),
        "size_bytes": size_bytes,
        "sha256": fw.sha256,
        "uploaded_at": fw.uploaded_at,
        "active": fw.active,
    }


def _check_extension(filename: str | None) -> str:
    name = (filename or "").lower()
    if not name.endswith((".bin", ".uf2")):
        raise HTTPException(status_code=400, detail="Only .bin or .uf2 files are allowed")
    return ".uf2" if name.endswith(".uf2") else ".bin"


async def _read_firmware_bytes(file: UploadFile) -> tuple[bytes, str]:
    content = await file.read()
    if not content:
        raise HTTPException(status_code=400, detail="Firmware file is empty")
    return content, hashlib.sha256(content).hexdigest()


def _write_firmware_bytes(fw_id: int, content: bytes):
    file_path = os.path.join(FIRMWARE_DIR, f"{fw_id}.bin")
    with open(file_path, "wb") as f:
        f.write(content)


@router.post("/firmware/upload", dependencies=[Depends(require_admin)])
async def upload_firmware(
    file: UploadFile = File(...),
    name: str = Form(...),
    chip: str = Form(...),
    target: str = Form(...),
    version: str = Form(...),
    notes: str = Form(""),
    features: str = Form(""),
    activate: bool = Form(False),
    session: Session = Depends(get_session),
):
    # .bin for the ESP8266, .uf2 for BK7231N (LibreTiny only installs UF2 over the air).
    # Both are kept as <id>.bin, the switch gets the bytes as they were uploaded.
    _check_extension(file.filename)
    clean_version = _validate_version(version)
    feature_list = _parse_features(features)
    content, digest = await _read_firmware_bytes(file)

    fw = FirmwareInfo(
        name=name.strip(),
        chip=chip.strip(),
        target=target.strip(),
        version=clean_version,
        notes=notes.strip(),
        features=_dump_features(feature_list),
        size_bytes=len(content),
        sha256=digest,
        uploaded_at=datetime.now().isoformat(),
        active=False,
    )
    session.add(fw)
    session.commit()
    session.refresh(fw)

    _write_firmware_bytes(fw.id, content)
    if activate:
        _activate_target_group(fw, session)
        session.commit()
        session.refresh(fw)

    return _serialize(fw)


@router.post("/firmware/publish", dependencies=[Depends(require_admin)])
async def publish_firmware(
    file: UploadFile = File(...),
    version: str = Form(...),
    name: str = Form(""),
    chip: str = Form(""),
    target: str = Form(""),
    notes: str = Form(""),
    features: str = Form(""),
    activate: bool = Form(True),
    replace: bool = Form(True),
    session: Session = Depends(get_session),
):
    """Ergonomic single-step endpoint for CLI / AI / automation to upload a firmware binary
    with metadata (target, chip, notes, features) and optionally mark it active right away."""
    ext = _check_extension(file.filename)
    clean_version = _validate_version(version)
    content, digest = await _read_firmware_bytes(file)

    resolved_target = target.strip().lower() or ("lights" if ext == ".uf2" else "blinds")
    is_lights = resolved_target == "lights"
    resolved_chip = chip.strip() or ("BK7231N" if (is_lights or ext == ".uf2") else "ESP8266")
    resolved_name = name.strip() or ("Lights" if is_lights else "Blinds")
    feature_list = _parse_features(features)

    existing = None
    if replace:
        existing = session.exec(
            select(FirmwareInfo).where(
                FirmwareInfo.target == resolved_target,
                FirmwareInfo.version == clean_version,
            )
        ).first()

    replaced = existing is not None
    if existing:
        fw = existing
        fw.name = resolved_name
        fw.chip = resolved_chip
        fw.notes = notes.strip()
        fw.features = _dump_features(feature_list)
        fw.size_bytes = len(content)
        fw.sha256 = digest
        fw.uploaded_at = datetime.now().isoformat()
        session.add(fw)
        session.commit()
        session.refresh(fw)
    else:
        fw = FirmwareInfo(
            name=resolved_name,
            chip=resolved_chip,
            target=resolved_target,
            version=clean_version,
            notes=notes.strip(),
            features=_dump_features(feature_list),
            size_bytes=len(content),
            sha256=digest,
            uploaded_at=datetime.now().isoformat(),
            active=False,
        )
        session.add(fw)
        session.commit()
        session.refresh(fw)

    _write_firmware_bytes(fw.id, content)
    if activate:
        _activate_target_group(fw, session)
        session.commit()
        session.refresh(fw)

    return {**_serialize(fw), "replaced": replaced}


@router.patch("/firmware/{fw_id}", dependencies=[Depends(require_admin)])
def update_firmware(fw_id: int, body: FirmwarePatch, session: Session = Depends(get_session)):
    fw = _get_firmware(fw_id, session)
    if body.name is not None:
        fw.name = body.name.strip()
    if body.chip is not None:
        fw.chip = body.chip.strip()
    if body.target is not None:
        fw.target = body.target.strip().lower()
    if body.version is not None:
        fw.version = _validate_version(body.version)
    if body.notes is not None:
        fw.notes = body.notes.strip()
    if body.features is not None:
        fw.features = _dump_features(_parse_features(body.features))
    if body.active is True:
        _activate_target_group(fw, session)
    elif body.active is False:
        fw.active = False

    session.add(fw)
    session.commit()
    session.refresh(fw)
    return _serialize(fw)


@router.get("/firmware/list")
def list_firmware(session: Session = Depends(get_session)):
    firmwares = session.exec(select(FirmwareInfo).order_by(FirmwareInfo.uploaded_at.desc())).all()
    return [_serialize(fw) for fw in firmwares]


@router.post("/firmware/{fw_id}/activate", dependencies=[Depends(require_admin)])
def activate_firmware(fw_id: int, session: Session = Depends(get_session)):
    fw = _get_firmware(fw_id, session)
    _activate_target_group(fw, session)
    session.commit()
    return {"id": fw.id, "name": fw.name, "active": True}


@router.delete("/firmware/{fw_id}", dependencies=[Depends(require_admin)])
def delete_firmware(fw_id: int, session: Session = Depends(get_session)):
    fw = _get_firmware(fw_id, session)

    file_path = os.path.join(FIRMWARE_DIR, f"{fw.id}.bin")
    if os.path.exists(file_path):
        os.remove(file_path)

    session.delete(fw)
    session.commit()

    return {"deleted": fw_id}


@router.get("/firmware")
def serve_firmware(target: str | None = None, session: Session = Depends(get_session)):
    # Lights ask for ?target=lights; the blinds have always fetched plain /firmware
    query = select(FirmwareInfo).where(FirmwareInfo.active == True)
    query = query.where(FirmwareInfo.target == target) if target else query.where(FirmwareInfo.target != "lights")
    active = session.exec(query).first()
    if not active:
        raise HTTPException(status_code=404, detail="No active firmware")

    file_path = os.path.join(FIRMWARE_DIR, f"{active.id}.bin")
    if not os.path.exists(file_path):
        raise HTTPException(status_code=404, detail="Firmware file missing")

    return FileResponse(file_path, media_type="application/octet-stream", filename=f"{active.name}.bin")
