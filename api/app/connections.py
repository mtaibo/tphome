from fastapi.websockets import WebSocket, WebSocketDisconnect
from fastapi import APIRouter
from typing import List
import asyncio

router = APIRouter(tags=["WebSocket"])

WS_IDLE_PING_SECONDS = 45.0


class ConnectionManager:

    def __init__(self):
        self.active: List[WebSocket] = []

    async def connect(self, websocket: WebSocket):
        await websocket.accept()
        self.active.append(websocket)

    def disconnect(self, websocket: WebSocket):
        if websocket in self.active:
            self.active.remove(websocket)

    async def broadcast(self, message: dict):
        for connection in self.active[:]:
            try:
                await connection.send_json(message)
            except Exception:
                self.disconnect(connection)


manager = ConnectionManager()


@router.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket):
    await manager.connect(websocket)

    try:
        while True:
            try:
                text = await asyncio.wait_for(websocket.receive_text(), timeout=WS_IDLE_PING_SECONDS)
            except asyncio.TimeoutError:
                await websocket.send_json({"event": "ping", "data": {}})
                continue

            if text == "ping":
                await websocket.send_json({"event": "pong", "data": {}})

    except (WebSocketDisconnect, Exception):
        manager.disconnect(websocket)
