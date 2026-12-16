<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/hero-light.svg" />
  <img alt="TPHome — Home automation, from the chip to the browser." src="./assets/hero-light.svg" width="640" />
</picture>

<p>
  <a href="https://www.migueltaibo.com/tphome"><strong>Read more</strong></a> &nbsp;·&nbsp;
  <a href="https://github.com/mtaibo/tpcloud">TPCloud</a> &nbsp;·&nbsp;
  <a href="https://github.com/mtaibo/tpcloud/tree/main/web/home">Control panel</a>
</p>

The home automation system running my house. I replaced the factory firmware on commercial Wi-Fi blind controllers and light switches with my own C++17 firmware, built a 2-byte binary MQTT protocol and a FastAPI backend on a Raspberry Pi, and wired it into [TPCloud](https://github.com/mtaibo/tpcloud) — driving a live SVG floor plan in [`web/home`](https://github.com/mtaibo/tpcloud/tree/main/web/home) and the native iPhone, Mac and Linux apps.

## Why I built it

Commercial smart switches lock you into vendor clouds, break without internet and won't let you change how a physical button behaves. So I opened the switches, dumped their flash and wrote the entire stack myself:

- **Local first** — switches talk only to a Mosquitto broker on the LAN, with zero vendor cloud in the path.
- **No black boxes** — every byte on the wire is my own binary MQTT protocol.
- **Custom behaviour** — blinds stop at 20 % on the first press down and close fully on the second; light switches support multi-way switching, 2 s scenes and hardware lock.
- **One floor plan** — every blind and light in the house controlled from a single live SVG map on web and native apps.

## What's inside

| Component | What it does | Stack |
|---|---|---|
| **[`firmware/`](firmware/)** | Custom firmware for ESP8266 blinds and BK7231N 1G/2G light switches: non-blocking state machines, ISR touch, multi-way switching, 2 s scenes, AP provisioning and local OTA. | `C++17 · PlatformIO · Arduino · LibreTiny` |
| **[`api/`](api/)** | FastAPI backend bundled into the `tpcloud` binary alongside Mosquitto: bridges REST/WebSocket to binary MQTT, persists SQLite state, runs scenes, provisions new switches and manages bulk OTA rollouts. | `Python · FastAPI · Mosquitto · SQLite` |
| **[`web/home`](https://github.com/mtaibo/tpcloud/tree/main/web/home)** | Live interactive SVG floor plan and settings UI (in `tpcloud`), shared with the iPhone, Mac and Linux apps. | `Vue 3 · Pinia · TPCloud UI` |

## Architecture

```
            browser · iPhone · Mac · Linux
                          │ HTTPS · WSS
             ┌────────────▼────────────┐
             │  tpcloud gateway (Caddy)│
             │  /home · /home/api      │
             └────────────┬────────────┘
                          │
       ┌──────────────────┴──────────────────┐
       ▼                                     ▼
  web/home (tpcloud)                    api/ (home-api)
  live SVG floor plan                   FastAPI · SQLite · OTA
                                             │ binary MQTT
                                   ┌─────────▼─────────┐
                                   │  Mosquitto (LAN)  │
                                   └─────────┬─────────┘
                                             │ Wi-Fi
                              ┌──────────────┴──────────────┐
                              ▼                             ▼
                   4 × ESP8266 blinds          13 × BK7231N switches
```

Everything above the switches runs on the Raspberry Pi inside [TPCloud](https://github.com/mtaibo/tpcloud): the single `tpcloud` binary ships this repo's API and Mosquitto and supervises both when Home is enabled. TPCloud's gateway puts `/home` and `/home/api` behind the same sign-in and exposes only `/firmware` on LAN port 80 for switch OTA downloads.

## How it works

Pressing "down" on a blind from the floor plan:

```
Frontend sends POST /commands/B0101/down
        │
        ▼
API publishes 0xC1 to tp/B0101/c
        │
        ▼
Switch closes the interlocked relay and starts the motor
        │
        ▼
Switch publishes 2-byte state (position + motor state) every second
        │
        ▼
API persists to SQLite and pushes a WebSocket event → floor plan animates live
```

### Binary MQTT protocol

Every device has an ID like `B0102` (blind, zone 01, device 02) or `L0101` (light) and uses compact binary payloads:

| Topic | Direction | Purpose |
|---|---|---|
| `tp/{ID}/c` | to device | Control: `0x00`–`0x64` target position, `0xC0` up, `0xC1` down, `0xC2` stop, `0xC3` ping, `0xC4` state, relay toggles |
| `tp/{ID}/a` | to device | Admin: OTA update, reboot, factory reset, device info, calibration, preferences, hardware lock |
| `tp/{ID}/s` | from device | State: 2-byte position/relay + status; broker publishes `0xFF` Last Will on disconnect |
| `tp/a/c` | broadcast | Discovery: every switch replies with its ID after a jittered delay |

Fresh switches derive a temporary ID from their MAC and announce on `def/{MAC4}/s`, showing up as pending in the panel until assigned a zone and ID. If a switch loses Wi-Fi or the broker, pressing its button in connection mode opens a 10-minute AP at `http://192.168.4.1` for new credentials.

### Firmware design

Split into four strict layers (`logic/` → `network/` → `settings/` → `hardware/`) so porting to a new MCU only touches `hardware/`. Constraints enforced for the 80 KB RAM ESP8266:

- **Zero dynamic heap** — no `new`, `malloc` or `std::vector`; all state lives in fixed, packed structs.
- **Non-blocking loop** — `millis()` timers with a 10 ms modem-sleep idle; nothing blocking (MQTT reconnect, OTA, AP) runs while a blind motor is moving.
- **Hardware safety & controls** — software-interlocked blind relays, ISR touch handling on Bseed capacitive switches, 2 s button-hold scenes, and flash-persisted hardware lock (only TPCloud admins can lock or override locked devices).

## Hardware

| Device | Chip | Running at home | Status |
|---|---|---|---|
| Matismo WIP100 blind controller | TYWE3S · ESP8266 | 4 blinds (`v2.4.1`) | Supported |
| Bseed T34 1G / 2G light switches | CB3S / T34 · BK7231N | 13 switches / 16 lights (`v2.1.2`) | Supported |
| BK7231N blind controller | BK7231N | — | Build env ready, pin map pending |

## Tech stack

| Layer | Technology |
|---|---|
| **Firmware** | C++17 · PlatformIO · Arduino ESP8266 Core · LibreTiny (BK7231N) · PubSubClient |
| **API** | Python · FastAPI · SQLModel · SQLite |
| **Messaging** | Mosquitto (MQTT) · custom 2-byte binary protocol · WebSocket |
| **Control panel** | Vue 3 · Pinia · TPCloud UI ([`tpcloud/web/home`](https://github.com/mtaibo/tpcloud/tree/main/web/home)) |

## How to run

### Server (via TPCloud)

The API and broker ship inside [TPCloud](https://github.com/mtaibo/tpcloud):

```bash
curl -fsSL https://tpcloud.migueltaibo.com/install | sh   # enable Home during setup
# or on an existing TPCloud server:
sudo tpcloud module enable home
```

With Docker instead (after starting TPCloud's compose stack so `tpcloud_gateway` exists):

```bash
git clone https://github.com/mtaibo/tphome && cd tphome
cp .env.example .env
docker compose up -d --build
```

### Building and flashing firmware

First flash requires a **3.3 V** USB-TTL adapter (never 5 V). Credentials are generated from root `.env`:

```bash
cd firmware
pip install -r requirements.txt
./build.sh                        # build blind_esp8266 (default)
./build.sh light_bk7231           # build unified 1G/2G BK7231N light firmware
./build.sh all                    # build all supported targets
./build.sh flash blind_esp8266    # build and flash over serial
```

Subsequent updates ship over the air (individually or in bulk) from the Home firmware screen in TPCloud.

---

<sub>Part of <a href="https://www.migueltaibo.com">migueltaibo.com</a> &nbsp;·&nbsp; <a href="https://github.com/mtaibo">GitHub</a> &nbsp;·&nbsp; <a href="https://github.com/mtaibo/tpcloud">TPCloud</a></sub>
