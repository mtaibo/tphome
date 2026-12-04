"""Back up or flash a BK7231N switch over a USB-TTL adapter.

    uvx --from ltchiptool python bk7231n.py backup backups/<name>.bin
    uvx --from ltchiptool python bk7231n.py flash .pio/build/light_bk7231/firmware.uf2

Wire the adapter at 3.3V to the chip's UART1 (adapter TX -> P10/RX1, RX -> P11/TX1,
GND, 3V3) with the switch off the mains. Start the script, then unplug and plug back
in the 3.3V lead: the chip only listens for the flasher right after power-up.

Unlike plain `ltchiptool`, it keeps asking for the link and reopens the port when the
adapter drops off USB (its regulator browns out when the chip powers up), and it waits
for the flash to finish before checking the status register when unprotecting it.
"""
import glob
import os
import sys
import time

import ltchiptool  # noqa: F401  (imports uf2tool in the order it needs)
from bk7231tools.serial import BK7231Serial
from bk7231tools.serial.cmd_ll_flash import BK7231SerialCmdLLFlash
from uf2tool import OTAScheme, UploadContext
from uf2tool.models import UF2

TOTAL = float(os.environ.get("TOTAL", "600"))    # seconds to keep trying to link
BAUD = int(os.environ.get("BAUD", "230400"))     # transfer speed once linked
PORTS = "/dev/cu.usbserial-*"


def log(*args):
    print(time.strftime("%H:%M:%S"), *args, flush=True)


def write_sr(self, sr, size=1, mask=0xFFFF):
    """bk7231tools reads the status register back while the flash still reports
    WIP (write in progress) and fails with 'wrote 0x0000, got 0x007F'"""
    for _ in range(5):
        (self.flash_write_reg8(0x01, sr) if size == 1 else self.flash_write_reg16(0x01, sr))
        for _ in range(100):
            sr_read = self.flash_read_sr(size)
            if not sr_read & 0x01:
                break
            time.sleep(0.01)
        if (sr & mask) == (sr_read & mask):
            return
        log(f"status register: wrote 0x{sr:04X}, got 0x{sr_read:04X}, retrying")
    raise RuntimeError(f"Writing Status Register failed: wrote 0x{sr:04X}, got 0x{sr_read:04X}")


BK7231SerialCmdLLFlash.flash_write_sr = write_sr


def link() -> BK7231Serial:
    end = time.monotonic() + TOTAL
    bk = None
    while time.monotonic() < end:
        if bk is None:
            ports = glob.glob(PORTS)
            if not ports:
                time.sleep(0.005)
                continue
            try:
                bk = BK7231Serial(ports[0], baudrate=BAUD, link_timeout=2.0)
                log("port open, asking for link: power-cycle the 3.3V now")
            except Exception:
                time.sleep(0.005)
                continue
        try:
            bk.connect()
        except TimeoutError:
            continue
        except Exception as e:
            log(f"adapter dropped ({type(e).__name__}), reopening")
            try:
                bk.close()
            except Exception:
                pass
            bk = None
            continue
        log(f"linked: chip {bk.chip_type}, flash {bk.flash_size // 1024} KiB")
        return bk
    sys.exit("time up, no link: swap RX/TX and try again")


def backup(path: str):
    bk = link()
    size = bk.flash_size or 0x200000
    with open(path, "wb") as f:
        done = 0
        for block in bk.flash_read(0, size, crc_check=True):
            f.write(block)
            done += len(block)
            if done % 0x40000 == 0:
                log(f"read {done // 1024} / {size // 1024} KiB")
    bk.close()
    log(f"saved {path} ({os.path.getsize(path)} bytes)")


def flash(path: str):
    """Writes a LibreTiny UF2 the way ltchiptool does: the app at 0x11000 and its
    RBL header, keeping the bootloader, then reboots into it"""
    with open(path, "rb") as f:
        uf2 = UF2(f)
        uf2.read(block_tags=False)
    parts = UploadContext(uf2).collect_data(OTAScheme.FLASHER_SINGLE)
    bk = link()
    for offset, data in parts.items():
        length = len(data.getvalue())
        data.seek(0)
        log(f"writing 0x{offset:06X} ({length} bytes)")
        done = 0
        for n in bk.program_flash(io=data, io_size=length, start=offset, crc_check=True, really_erase=True):
            done += n
            if done % 0x20000 < n:
                log(f"  {done // 1024} / {length // 1024} KiB")
    log("written and verified, rebooting")
    bk.reboot_chip()
    bk.close()


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("backup", "flash"):
        sys.exit(__doc__)
    (backup if sys.argv[1] == "backup" else flash)(sys.argv[2])
