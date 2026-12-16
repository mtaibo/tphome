<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/hero-light.svg" />
  <img alt="TPHome: Home automation, from the chip to the browser." src="./assets/hero-light.svg" width="840" />
</picture>

<p>
  <a href="https://www.migueltaibo.com/tphome"><strong>migueltaibo.com/tphome</strong></a> &nbsp;·&nbsp;
  <a href="https://github.com/mtaibo/tpcloud">TPCloud</a> &nbsp;·&nbsp;
  <a href="https://github.com/mtaibo/tpcloud/tree/main/web/home">Control panel</a>
</p>

The home automation system running my house. I replaced the factory firmware on commercial Wi-Fi blind controllers and light switches with my own C++17 firmware, built a 2-byte binary MQTT protocol and a FastAPI backend, and plugged it into [TPCloud](https://github.com/mtaibo/tpcloud) to drive a live SVG floor plan across web and native apps.

<p>
  <sub>
    <strong>Contents</strong> &nbsp;·&nbsp;
    <a href="#why-i-built-it">Why I built it</a> &nbsp;·&nbsp;
    <a href="#what-it-does">What it does</a> &nbsp;·&nbsp;
    <a href="#architecture">Architecture</a> &nbsp;·&nbsp;
    <a href="#how-it-was-built">How it was built</a> &nbsp;·&nbsp;
    <a href="#how-to-run">How to run</a>
  </sub>
</p>

## Why I built it

Commercial smart switches trap you in vendor clouds, stop working without internet and never let you customize physical button behaviour.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/why-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/why-light.svg" />
  <img alt="Why TPHome was built: local first, no black boxes, custom wall rules, one live floor plan." src="./assets/why-light.svg" width="840" />
</picture>

For the full hardware breakdown, protocol details and floor plan screenshots, see [migueltaibo.com/tphome](https://www.migueltaibo.com/tphome).

## What it does

Every switch speaks directly to a local Mosquitto broker over a compact binary protocol. The FastAPI backend translates commands, persists state in SQLite and pushes WebSocket updates straight to the live floor plan.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/flow-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/flow-light.svg" />
  <img alt="How TPHome works: wall switches over binary MQTT to FastAPI and SQLite, driving the live floor plan." src="./assets/flow-light.svg" width="840" />
</picture>

<br/>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/pillars-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/pillars-light.svg" />
  <img alt="TPHome hardware and capabilities: ESP8266 blinds, BK7231N lights, discovery and bulk OTA." src="./assets/pillars-light.svg" width="840" />
</picture>

## Architecture

The firmware enforces zero dynamic heap allocation (`80 KB` RAM on ESP8266) across four strict layers (`logic`, `network`, `settings`, `hardware`), so adding a new chip only touches `hardware/`. On the Raspberry Pi, `api/` and Mosquitto ship inside the single `tpcloud` binary behind Caddy auth.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/architecture-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/architecture-light.svg" />
  <img alt="TPHome repository architecture across firmware, api and tpcloud web/home." src="./assets/architecture-light.svg" width="840" />
</picture>

<p>
  <sub>
    <strong>Browse</strong> &nbsp;·&nbsp;
    <a href="firmware/">firmware</a> &nbsp;·&nbsp;
    <a href="api/">api</a> &nbsp;·&nbsp;
    <a href="https://github.com/mtaibo/tpcloud/tree/main/web/home">web/home (tpcloud)</a>
  </sub>
</p>

## How it was built

TPHome started in January 2026 with a single ESP8266 blind switch and grew across 860+ commits into 17 live switches around the house (4 ESP8266 blinds and 13 BK7231N Bseed 1G/2G light switches). Later iterations moved the web UI into TPCloud's shared design system, added bulk OTA rollouts, ISR capacitive touch and 2 s scenes, built alongside Claude and Antigravity.

## How to run

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/run-server-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/run-server-light.svg" />
  <img alt="01 Backend: enable TPHome inside TPCloud." src="./assets/run-server-light.svg" width="840" />
</picture>

```bash
sudo tpcloud module enable home
```

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./assets/run-firmware-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="./assets/run-firmware-light.svg" />
  <img alt="02 Firmware: build and flash ESP8266 or BK7231N firmware over 3.3 V serial." src="./assets/run-firmware-light.svg" width="840" />
</picture>

```bash
cd firmware && pip install -r requirements.txt && ./build.sh all
```

Full project overview and hardware notes at **[migueltaibo.com/tphome](https://www.migueltaibo.com/tphome)**.

---

<sub>Part of <a href="https://www.migueltaibo.com">migueltaibo.com</a> &nbsp;·&nbsp; <a href="https://github.com/mtaibo">GitHub</a> &nbsp;·&nbsp; <a href="https://github.com/mtaibo/tpcloud">TPCloud</a></sub>
