"""Assemble an original ARM/Thumb Mode 3 cartridge using only the stdlib."""

import struct
import sys
from pathlib import Path


class Thumb:
    def __init__(self, rom):
        self.rom = rom
        self.labels = {}
        self.fixups = []

    def emit(self, value):
        self.rom.extend(struct.pack("<H", value))

    def label(self, name):
        self.labels[name] = len(self.rom)

    def reference(self, kind, opcode, label):
        self.fixups.append((len(self.rom), kind, opcode, label))
        self.emit(opcode)

    def branch(self, label, condition=None):
        if condition is None:
            self.reference("branch11", 0xE000, label)
        else:
            self.reference("branch8", 0xD000 | condition << 8, label)

    def call(self, label):
        self.reference("call", 0xF000, label)
        self.emit(0xF800)

    def literal(self, rd, label):
        self.reference("literal", 0x4800 | rd << 8, label)

    def immediate(self, opcode, rd, value):
        self.emit(opcode | rd << 8 | value)

    def mov(self, rd, value):
        self.immediate(0x2000, rd, value)

    def cmp(self, rd, value):
        self.immediate(0x2800, rd, value)

    def add(self, rd, value):
        self.immediate(0x3000, rd, value)

    def sub(self, rd, value):
        self.immediate(0x3800, rd, value)

    def lsl(self, rd, rs, bits):
        self.emit(bits << 6 | rs << 3 | rd)

    def add_reg(self, rd, lhs, rhs):
        self.emit(0x1800 | rhs << 6 | lhs << 3 | rd)

    def sub_reg(self, rd, lhs, rhs):
        self.emit(0x1A00 | rhs << 6 | lhs << 3 | rd)

    def tst(self, lhs, rhs):
        self.emit(0x4200 | rhs << 3 | lhs)

    def halfword(self, load, rd, base, offset=0):
        self.emit((0x8800 if load else 0x8000) | offset // 2 << 6 | base << 3 | rd)

    def resolve(self):
        for pos, kind, opcode, label in self.fixups:
            target = self.labels[label]
            offset = target - (pos + 4)
            if kind == "literal":
                offset = target - ((pos + 4) & ~3)
                assert offset % 4 == 0 and 0 <= offset <= 1020
                value = opcode | offset // 4
            elif kind == "call":
                assert offset % 2 == 0 and -(1 << 22) <= offset < (1 << 22)
                value = opcode | ((offset >> 12) & 0x7FF)
                struct.pack_into("<H", self.rom, pos + 2, 0xF800 | ((offset >> 1) & 0x7FF))
            else:
                bits = 8 if kind == "branch8" else 11
                assert offset % 2 == 0 and -(1 << bits) <= offset < (1 << bits)
                value = opcode | ((offset >> 1) & ((1 << bits) - 1))
            struct.pack_into("<H", self.rom, pos, value)


def cartridge():
    rom = bytearray(192)
    # Header entry branches over the header. BIOS logo verification is outside this demo.
    struct.pack_into("<I", rom, 0, 0xEA00002E)
    rom[0xA0:0xAC] = b"SQUARECHASE "
    rom[0xAC:0xB0] = b"G469"
    rom[0xB2] = 0x96
    rom[0xBD] = (-sum(rom[0xA0:0xBD]) - 0x19) & 255
    # ARM startup: load the Thumb entry address and exchange instruction state.
    rom.extend(struct.pack("<III", 0xE59F0000, 0xE12FFF10, 0x080000CD))
    t = Thumb(rom)
    eq, ne, hs, ls = 0, 1, 2, 9
    # Persistent registers: r4=x, r5=y, r6=DISPSTAT base, r7=latched win.
    t.literal(6, "io")
    t.literal(0, "mode3")
    t.halfword(False, 0, 6)
    t.mov(4, 16)
    t.mov(5, 32)
    t.mov(7, 0)
    t.branch("draw")

    t.label("wait_visible")
    t.halfword(True, 0, 6, 4)
    t.mov(1, 1)
    t.tst(0, 1)
    t.branch("wait_visible", ne)
    t.label("wait_vblank")
    t.halfword(True, 0, 6, 4)
    t.tst(0, 1)
    t.branch("wait_vblank", eq)

    # Erase the previous player square before changing its coordinates.
    t.lsl(0, 4, 0)
    t.lsl(1, 5, 0)
    t.mov(2, 0)
    t.call("square")
    t.literal(0, "keys")
    t.halfword(True, 0, 0)
    t.mov(1, 8)
    t.tst(0, 1)
    t.branch("move", ne)
    t.mov(4, 16)
    t.mov(5, 32)
    t.mov(7, 0)
    t.branch("draw")
    t.label("move")
    t.cmp(7, 0)
    t.branch("draw", ne)
    for mask, reg, bound, increment, name in (
        (16, 4, 232, True, "right"),
        (32, 4, 0, False, "left"),
        (64, 5, 0, False, "up"),
        (128, 5, 152, True, "down"),
    ):
        skip = "skip_" + name
        t.mov(1, mask)
        t.tst(0, 1)
        t.branch(skip, ne)
        t.cmp(reg, bound)
        t.branch(skip, hs if increment else ls)
        (t.add if increment else t.sub)(reg, 4)
        t.label(skip)

    t.cmp(4, 40)
    t.branch("draw", ne)
    t.cmp(5, 32)
    t.branch("draw", ne)
    t.mov(7, 1)

    t.label("draw")
    t.mov(0, 40)
    t.mov(1, 32)
    t.literal(2, "target_color")
    t.call("square")
    t.lsl(0, 4, 0)
    t.lsl(1, 5, 0)
    t.literal(2, "player_color")
    t.cmp(7, 0)
    t.branch("draw_player", eq)
    t.literal(2, "win_color")
    t.label("draw_player")
    t.call("square")
    t.branch("wait_visible")

    # square(r0=x, r1=y, r2=BGR555). Pixel address = VRAM + 2*x + 480*y.
    t.label("square")
    t.lsl(3, 1, 9)
    t.lsl(1, 1, 5)
    t.sub_reg(3, 3, 1)
    t.lsl(0, 0, 1)
    t.add_reg(3, 3, 0)
    t.literal(0, "vram")
    t.add_reg(3, 3, 0)
    t.mov(1, 8)
    t.label("row")
    for pixel in range(8):
        t.halfword(False, 2, 3, pixel * 2)
    t.add(3, 240)
    t.add(3, 240)
    t.sub(1, 1)
    t.branch("row", ne)
    t.emit(0x4770)  # BX LR

    while len(rom) % 4:
        t.emit(0)
    for name, value in {
        "io": 0x04000000, "mode3": 0x0403, "keys": 0x04000130,
        "vram": 0x06000000, "target_color": 0x001F,
        "player_color": 0x7C00, "win_color": 0x03E0,
    }.items():
        t.label(name)
        rom.extend(struct.pack("<I", value))
    t.resolve()
    return rom


if __name__ == "__main__":
    Path(sys.argv[1]).write_bytes(cartridge())
