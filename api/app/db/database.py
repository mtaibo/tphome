from sqlmodel import create_engine, Session, SQLModel, select
from sqlalchemy import inspect, text
import os

DATABASE_URL = os.getenv("DATABASE_URL", "sqlite:///./tphome.db")

engine = create_engine(DATABASE_URL)

# Columns added after the table was first created, create_all() doesn't add them
_ADDED_COLUMNS = {
    "device": {
        "channels":     "INTEGER NOT NULL DEFAULT 1",
        "name":         "TEXT NOT NULL DEFAULT ''",
        "board_preset": "INTEGER",
        "pins_json":    "TEXT",
    },
    "blind": {"locked": "BOOLEAN NOT NULL DEFAULT 0"},
    "light": {
        "locked":   "BOOLEAN NOT NULL DEFAULT 0",
        "power_on": "INTEGER NOT NULL DEFAULT 2",
    },
    "switchchannel": {
        "scene_id": "INTEGER",
    },
    "firmwareinfo": {
        "features":   "TEXT NOT NULL DEFAULT ''",
        "size_bytes": "INTEGER NOT NULL DEFAULT 0",
        "sha256":     "TEXT NOT NULL DEFAULT ''",
    },
}


def _migrate_legacy_lights():
    """Ensure every pre-v2 Light device (Device.id == 'Lzzdd') has a channel-0 MASTER row."""
    from db.models import Device, Light, SwitchChannel
    with Session(engine) as session:
        devices = session.exec(select(Device)).all()
        changed = False
        for d in devices:
            if not d.id.startswith("L"):
                continue
            existing = session.exec(
                select(SwitchChannel).where(SwitchChannel.switch_id == d.id)
            ).first()
            if existing:
                continue
            light = session.get(Light, d.id)
            session.add(SwitchChannel(
                switch_id=d.id,
                channel=0,
                name="",
                light_id=d.id,
                role=1,
                relay_idx=0,
                power_on=light.power_on if light else 2,
                locked=light.locked if light else False,
            ))
            changed = True
        if changed:
            session.commit()


def setup():
    SQLModel.metadata.create_all(engine)
    inspector = inspect(engine)
    with engine.begin() as conn:
        for table, columns in _ADDED_COLUMNS.items():
            existing = {c["name"] for c in inspector.get_columns(table)}
            for name, ddl in columns.items():
                if name not in existing:
                    conn.execute(text(f"ALTER TABLE {table} ADD COLUMN {name} {ddl}"))
        # Non-MASTER channels never drive a local relay
        conn.execute(text("UPDATE switchchannel SET relay_idx = 255 WHERE role != 1 AND relay_idx != 255"))
    _migrate_legacy_lights()


def get_session():
    with Session(engine) as session:
        yield session
