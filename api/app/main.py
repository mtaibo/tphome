from contextlib import asynccontextmanager
from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse
import asyncio

from db import database
import mqtt

from routers import devices, commands, admin, config, firmware, logs, scenes
import connections


@asynccontextmanager
async def lifespan(app: FastAPI):
    database.setup()
    mqtt.setup(asyncio.get_event_loop())
    yield


app = FastAPI(
    lifespan=lifespan,
    title="TPHome API",
    root_path="/api"
)

_UNSAFE = {"POST", "PUT", "PATCH", "DELETE"}


@app.middleware("http")
async def refuse_cross_site_writes(request: Request, call_next):
    """A change from a page of another site, or of another subdomain of this one (the session
    cookie goes along from those), is refused: a browser always says where it comes from. The
    gateway refuses them too; this holds without it. Apps send no Origin."""
    if request.method in _UNSAFE:
        origin = request.headers.get("origin")
        host = (request.headers.get("host") or "").lower()
        if origin is not None and origin.rstrip("/").lower() not in (f"https://{host}", f"http://{host}"):
            return JSONResponse({"detail": "Cross-site request refused"}, status_code=403)
        if request.headers.get("sec-fetch-site", "").lower() in ("cross-site", "same-site"):
            return JSONResponse({"detail": "Cross-site request refused"}, status_code=403)
    return await call_next(request)


app.include_router(connections.router)
app.include_router(commands.router)
app.include_router(devices.router)
app.include_router(config.router)
app.include_router(admin.router)
app.include_router(firmware.router)
app.include_router(logs.router)
app.include_router(scenes.router)
