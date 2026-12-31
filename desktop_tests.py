"""Exercise the desktop's save lifecycle with original ARM fixture cartridges."""
import fcntl
import os
import re
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time


def cartridge(path, byte, stop):
    words = (0xE3A0140E, 0xE3A00000 | byte, 0xE5C10000, stop)
    rom = bytearray(192)
    struct.pack_into("<4I", rom, 0, *words)
    rom[0xA0:0xA7] = b"SRAM_V\0"
    path.write_bytes(rom)


def main(executable):
    with tempfile.TemporaryDirectory() as directory:
        rom = Path(directory) / "fixture.gba"
        save = rom.with_suffix(".sav")
        lock_path = rom.with_suffix(".sav.lock")
        previous = bytes([0x11]) * 0x8000
        save.write_bytes(previous)
        cartridge(rom, 0x29, 0xEFFE0000)  # Unimplemented BIOS SWI after the write.
        headless = [executable, "--headless", "--frames", "1", str(rom)]
        run = subprocess.run(headless, capture_output=True, timeout=5)
        assert run.returncode != 0 and b"unknown BIOS SWI" in run.stderr, run.stderr
        assert save.read_bytes() == previous

        cartridge(rom, 0x29, 0xEAFFFFFE)  # Remain in a valid loop after the write.
        lock_inode = lock_path.stat().st_ino
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
        with subprocess.Popen(
            [executable, "--frames", "120", str(rom)], env=env, stderr=subprocess.PIPE
        ) as owner:
            try:
                deadline = time.monotonic() + 3
                with lock_path.open("r+b") as lock:
                    while True:
                        assert owner.poll() is None, owner.stderr.read()
                        assert time.monotonic() < deadline, "desktop did not acquire save lock"
                        try:
                            fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        except BlockingIOError:
                            break
                        fcntl.lockf(lock, fcntl.LOCK_UN)
                        time.sleep(0.01)
                blocked = subprocess.run(headless, capture_output=True, timeout=2)
                assert blocked.returncode != 0 and b"another instance" in blocked.stderr
                assert save.read_bytes() == previous
                assert owner.wait(timeout=5) == 0, owner.stderr.read()
            finally:
                if owner.poll() is None:
                    owner.terminate()
        assert save.read_bytes() == bytes([0x29]) + previous[1:]
        assert lock_path.stat().st_ino == lock_inode

        cartridge(rom, 0x37, 0xEAFFFFFE)
        assert subprocess.run(headless, capture_output=True, timeout=5).returncode == 0
        assert save.read_bytes() == bytes([0x37]) + previous[1:]
        assert lock_path.stat().st_ino == lock_inode


def stats_fixture(executable):
    with tempfile.TemporaryDirectory() as directory:
        rom = Path(directory) / "stats.gba"
        cartridge(rom, 0, 0xEAFFFFFE)
        command = [executable, "--save-type", "none", "--stats", "--frames", "8", str(rom)]
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
        headless = subprocess.check_output(command + ["--headless"], env=env, timeout=5)
        assert b"audio queue-empty events unavailable" in headless, headless
        startup = subprocess.check_output(command[:5] + ["1", str(rom)], env=env, timeout=5)
        assert b"audio queue-empty events unavailable" in startup, startup
        desktop = subprocess.check_output(command, env=env, timeout=5)
        assert re.search(rb"\b\d+ audio queue-empty events", desktop), desktop
        env["SDL_AUDIODRIVER"] = "no-such-driver"
        no_audio = subprocess.run(command, env=env, timeout=5, capture_output=True, check=True)
        assert b"SDL audio unavailable" in no_audio.stderr, no_audio.stderr
        assert b"audio queue-empty events unavailable" in no_audio.stdout, no_audio.stdout


if __name__ == "__main__":
    main(sys.argv[1])
    stats_fixture(sys.argv[1])
    print("Desktop save lifecycle and stats tests passed")
