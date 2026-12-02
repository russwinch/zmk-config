#!/usr/bin/env python3
"""
Estimate the dongle's frame times without flashing: build the animations
for its Cortex-M4 (arm-none-eabi-gcc, the firmware's flags), run them in the
Unicorn emulator and count cycles with the M4's costs (its Technical
Reference Manual's: 1 for most, 2 for a load, 14 for a float divide or
square root, more for a taken branch). Prints Board's stages (or the frame
for other screens) in ms at 64 MHz, averaged over the frames.

    tools/fx_m4.py [--fx 3] [--board urchin] [--frames 100] [--from 20]
                   [--compare <git ref>...] [--refs-only] [--profile [lines]]
                   [--fight [--knockout FRAME]]

Needs: arm-none-eabi-gcc with newlib (apt: gcc-arm-none-eabi
libnewlib-arm-none-eabi), and `pip install unicorn capstone`.

It sees what the PC's instruction counts can't (float divides, loads,
branches, Thumb code), but not flash wait states, the sending thread taking
the CPU or interrupts. Against build 432 on Urchin's wide shot it reads
EDG and FLR about right and CAS and KEY at about half (the sending
thread's ~9 ms lands in those first stages, and they are the most code):
the dongle's DRAW is about 1.45 times its frame. Read it for which of two
builds is quicker, and by roughly how much, and check on the dongle.
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

from capstone import CS_ARCH_ARM, CS_MODE_MCLASS, CS_MODE_THUMB, Cs
from unicorn import UC_ARCH_ARM, UC_HOOK_BLOCK, UC_HOOK_MEM_READ, UC_MODE_MCLASS, UC_MODE_THUMB, Uc
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_SP, UC_ARM_REG_PC

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOARDS = {"forager": 0, "urchin": 1, "waterfowl": 2, "corne": 3}
CFLAGS = ["-g", "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=hard", "-mfpu=fpv4-sp-d16", "-O2", "-std=gnu11",
          "-fno-strict-aliasing", "-ffunction-sections", "-fdata-sections", "-fno-common"]
MHZ = 64
SHORTCUTS = [0]  # --shortcuts
FIGHT = [0, 0]  # --fight, --knockout
# fx.h's FX_TR_*
TRANSITIONS = {"hyperspace": 1, "infect": 2, "melt": 3, "collapse": 4, "detune": 5, "tune": 6, "crt_off": 7,
               "static": 8}
CLOCK = 0x50000000
STACK_TOP = 0x20100000
DONE = 0x30000000


DEFINES = []  # --define


def build(src_root, out):
    """Build tools/fx_m4/m4.c against src_root's fx.c into the ELF `out`."""
    fx_dir = os.path.join(src_root, "src", "screen_fx")
    cmd = ["arm-none-eabi-gcc", *CFLAGS, *[f"-D{d}" for d in DEFINES], "-I", fx_dir, "--specs=nano.specs", "--specs=nosys.specs",
           "-nostartfiles", "-Wl,--entry=m4_run", "-Wl,--gc-sections",
           os.path.join(ROOT, "tools", "fx_m4", "m4.c"), "-lm", "-o", out]
    subprocess.run(cmd, check=True)


def elf_symbols(path):
    out = subprocess.run(["arm-none-eabi-nm", path], capture_output=True, text=True, check=True).stdout
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    return syms


def elf_loads(path):
    """(address, bytes, size in memory) for each loaded segment."""
    data = open(path, "rb").read()
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    loads = []
    for i in range(phnum):
        p_type, offset, vaddr, _, filesz, memsz, _, _ = struct.unpack_from("<8I", data, phoff + i * phentsize)
        if p_type == 1:
            loads.append((vaddr, data[offset:offset + filesz], memsz))
    return loads


# Cortex-M4 cycles (TRM, "Processor instruction timings"), by mnemonic.
LOADS = ("ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "ldrex")
STORES = ("str", "strb", "strh", "strex")


def base(mnemonic):
    m = mnemonic.split(".")[0]
    # drop the condition of an instruction in an IT block, and the S of flag setting
    for cond in ("eq", "ne", "cs", "hs", "cc", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"):
        if m.endswith(cond) and len(m) > len(cond) + 1 and m[:-len(cond)] in KNOWN:
            m = m[:-len(cond)]
            break
    return m


KNOWN = set()


def cost(insn, after_load):
    """Cycles for one instruction, not counting a taken branch's refill.
    Returns (cycles, is a load or store)."""
    m = base(insn.mnemonic)
    ops = insn.op_str
    if m in LOADS or m.rstrip("t") in LOADS:
        return (1 if after_load else 2), True
    if m in STORES:
        return 1, True
    if m in ("ldrd", "strd"):
        return 3, True
    if m in ("ldm", "ldmia", "ldmdb", "stm", "stmia", "stmdb", "push", "pop", "vpush", "vpop", "vldmia", "vstmia",
             "vldmdb", "vstmdb", "vldm", "vstm"):
        n = ops.count(",") + 1 if "{" in ops else 1
        if "-" in ops:  # a range, d8-d15
            try:
                a, b = ops[ops.index("{") + 1:ops.index("}")].split("-")
                n = int(b.strip()[1:]) - int(a.strip()[1:]) + 1
                if a.strip().startswith("d"):
                    n *= 2
            except ValueError:
                pass
        elif ops.strip().startswith("{") or "{" in ops:
            regs = ops[ops.index("{") + 1:ops.index("}")].split(",")
            n = sum(2 if r.strip().startswith("d") else 1 for r in regs)
        return 1 + n, True
    if m in ("vldr", "vstr"):
        return 2, True
    if m in ("sdiv", "udiv"):
        return 7, False
    if m in ("mla", "mls", "smlal", "umlal"):
        return 2 if m in ("mla", "mls") else 1, False
    if m in ("vdiv", "vsqrt"):
        return 14, False
    if m in ("vmla", "vmls", "vnmla", "vnmls", "vfma", "vfms", "vfnma", "vfnms"):
        return 3, False
    if m == "it" or m.startswith("it"):
        return 0, False  # folded
    if m in ("bl", "blx"):
        return 4, False
    return 1, False


def functions(path):
    """(start, end, name) of each function, by address."""
    out = subprocess.run(["arm-none-eabi-nm", "-S", "--defined-only", path], capture_output=True, text=True,
                         check=True).stdout
    funcs = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[2] in "tT":
            start = int(parts[0], 16) & ~1
            funcs.append((start, start + int(parts[1], 16), parts[3]))
    return sorted(funcs)


def print_profile(elf, profile, by_line, frames):
    """The cycles each function (or source line) took itself, top 25."""
    totals = {}
    if by_line:
        addrs = sorted(profile)
        out = subprocess.run(["arm-none-eabi-addr2line", "-e", elf, *[hex(a) for a in addrs]], capture_output=True,
                             text=True, check=True).stdout.split("\n")
        for a, where in zip(addrs, out):
            where = os.path.basename(where.split(" ")[0])
            totals[where] = totals.get(where, 0) + profile[a]
    else:
        funcs = functions(elf)
        for a, c in profile.items():
            name = next((f[2] for f in funcs if f[0] <= a < f[1]), "?")
            totals[name] = totals.get(name, 0) + c
    total = sum(totals.values())
    for name, c in sorted(totals.items(), key=lambda kv: -kv[1])[:25]:
        print(f"    {c / total * 100:5.1f}%  {c / MHZ / 1000 / frames:5.2f} ms  {name}")


def run(elf, fx, board, frames, fps, theme, profile=None, kind=0, from_fx=2):
    syms = elf_symbols(elf)
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
    md.detail = False
    uc.mem_map(0, 0x100000)  # code and data
    uc.mem_map(STACK_TOP - 0x10000, 0x10000)
    uc.mem_map(CLOCK, 0x1000)
    uc.mem_map(DONE, 0x1000)
    for addr, data, _ in elf_loads(elf):
        uc.mem_write(addr, data)
    uc.mem_write(syms["m4_args"], struct.pack("<iiiifiiiii", fx, frames, board, theme, fps, kind, from_fx, SHORTCUTS[0], *FIGHT))

    cycles = [0]
    block_cost = {}
    last = [0, 0, False]  # the last block's fall-through address, whether it ends in a branch

    def on_block(uc_, address, size, _):
        # a taken branch at the end of the block before: the pipeline refills
        if last[1] and address != last[0]:
            cycles[0] += 2
        entry = block_cost.get(address)
        if entry is None:
            code = bytes(uc_.mem_read(address, size))
            c, after_load, ends_branch = 0, False, False
            for insn in md.disasm(code, address):
                KNOWN.add(insn.mnemonic.split(".")[0])
            for insn in md.disasm(code, address):
                n, is_mem = cost(insn, after_load)
                c += n
                after_load = is_mem
                m = base(insn.mnemonic)
                ends_branch = m.startswith("b") and m not in ("bic", "bfi", "bfc") or m in ("cbz", "cbnz", "tbb", "tbh") or \
                    (m in ("pop", "ldm") and "pc" in insn.op_str) or ("pc" in insn.op_str.split(",")[0] and m in ("mov", "ldr"))
            entry = (c, address + size, ends_branch)
            block_cost[address] = entry
        cycles[0] += entry[0]
        if profile is not None:
            profile[address] = profile.get(address, 0) + entry[0]
        last[0], last[1] = entry[1], entry[2]

    def on_clock(uc_, access, address, size, value, _):
        uc_.mem_write(CLOCK, struct.pack("<I", cycles[0] // MHZ))

    uc.hook_add(UC_HOOK_BLOCK, on_block)
    uc.hook_add(UC_HOOK_MEM_READ, on_clock, begin=CLOCK, end=CLOCK + 3)
    uc.reg_write(UC_ARM_REG_SP, STACK_TOP - 16)
    uc.reg_write(UC_ARM_REG_LR, DONE | 1)
    uc.emu_start(syms["m4_run"] | 1, DONE)

    frame_us = struct.unpack_from(f"<{frames}I", uc.mem_read(syms["m4_frame_us"], 4 * frames))
    n_stages, = struct.unpack("<i", uc.mem_read(syms["m4_n_stages"], 4))
    stages_max = 8
    names = []
    for i in range(n_stages):
        p, = struct.unpack("<I", uc.mem_read(syms["m4_stage_name"] + 4 * i, 4))
        names.append(bytes(uc.mem_read(p, 8)).split(b"\0")[0].decode())
    raw = uc.mem_read(syms["m4_stage_us"], 4 * stages_max * frames)
    stage_us = [struct.unpack_from(f"<{stages_max}I", raw, 4 * stages_max * f)[:n_stages] for f in range(frames)]
    rows_us = struct.unpack_from(f"<{frames}I", uc.mem_read(syms["m4_rows_us"], 4 * frames))
    close = bytes(uc.mem_read(syms["m4_close"], frames))
    double_us = struct.unpack_from(f"<{frames}I", uc.mem_read(syms["m4_double_us"], 4 * frames))
    return frame_us, names, stage_us, rows_us, close, double_us


def report(label, result, skip, stages):
    frame_us, names, stage_us, rows_us, close, double_us = result
    names = names if stages else []  # other screens share some of Board's code, and its stage marks
    used = list(range(skip, len(frame_us)))
    print(summary(label, used, frame_us, names, stage_us, rows_us, double_us))
    # Board and Showroom: the wide shots and close-ups apart (close ups are smoothed, which costs the sending thread)
    wide, near = [f for f in used if not close[f]], [f for f in used if close[f]]
    if wide and near and not any(rows_us):
        print(summary("wide", wide, frame_us, names, stage_us, rows_us, double_us))
        print(summary("close", near, frame_us, names, stage_us, rows_us, double_us))


def summary(label, used, frame_us, names, stage_us, rows_us, double_us):
    n = len(used)
    avg = sum(frame_us[f] for f in used) / n / 1000
    worst = max(frame_us[f] for f in used) / 1000
    line = f"{label:>10}: frame {avg:5.1f} ms (worst {worst:5.1f})"
    if any(rows_us):
        # a transition: its rows (and doubling) apart, and both together
        rows = sum(rows_us[f] for f in used) / n / 1000
        both = max(frame_us[f] + rows_us[f] for f in used) / 1000
        line += f"  rows {rows:5.1f} (worst {max(rows_us[f] for f in used) / 1000:5.1f})"
        line += f"  both {avg + rows:5.1f} (worst {both:5.1f})"
    else:
        line += f"  doubling {sum(double_us[f] for f in used) / n / 1000:4.1f}"
    for i, name in enumerate(names):
        line += f"  {name} {sum(stage_us[f][i] for f in used) / n / 1000:4.1f}"
    return line


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--fx", type=int, default=3, help="screen number as in fx_preview (3 Board, 7 Showroom)")
    ap.add_argument("--board", default="urchin", choices=BOARDS)
    ap.add_argument("--frames", type=int, default=100)
    ap.add_argument("--from", dest="skip", type=int, default=20, help="frames to leave out of the average first")
    ap.add_argument("--fps", type=float, default=15, help="the frame rate the script steps at")
    ap.add_argument("--theme", type=int, default=0)
    ap.add_argument("--shortcuts", type=int, default=0,
                    help="this many shortcuts in a row from the third frame (Board: each strikes its key)")
    ap.add_argument("--fight", action="store_true",
                    help="Board: the halves stand up to fight at once, typing kept at 90 wpm")
    ap.add_argument("--knockout", type=int, default=0, metavar="FRAME",
                    help="with --fight: the left mech knocked out at this frame, for the end")
    ap.add_argument("--define", "-D", action="append", default=[], metavar="NAME[=VALUE]",
                    help="build with this defined, e.g. FIGHT_HIT_HP=0.15f")
    ap.add_argument("--transition", choices=TRANSITIONS,
                    help="time a transition over the whole run instead: a way in (from --base into --fx), "
                         "detune (--fx losing its signal) or tune (--base coming back through the snow); --from 0 to see all of it")
    ap.add_argument("--base", type=int, default=2, help="the screen a transition starts from or goes back to (2 Typist)")
    ap.add_argument("--compare", metavar="REF", nargs="+", default=[],
                    help="also run fx.c as it is at these git refs first, e.g. origin/main")
    ap.add_argument("--profile", nargs="?", const="functions", choices=("functions", "lines"),
                    help="also the cycles each function (or line of fx.c) took itself, top 25")
    ap.add_argument("--refs-only", action="store_true", help="only the --compare refs, not the working tree")
    args = ap.parse_args()
    SHORTCUTS[0] = args.shortcuts
    FIGHT[:] = [int(args.fight), args.knockout]
    DEFINES[:] = args.define

    with tempfile.TemporaryDirectory() as tmp:
        runs = []
        for i, ref in enumerate(args.compare):
            old = os.path.join(tmp, f"ref{i}")
            os.makedirs(os.path.join(old, "src", "screen_fx"))
            for name in ("fx.c", "fx.h", "colors.h", "boards.h"):
                with open(os.path.join(old, "src", "screen_fx", name), "wb") as f:
                    f.write(subprocess.run(["git", "-C", ROOT, "show", f"{ref}:src/screen_fx/{name}"],
                                           capture_output=True, check=True).stdout)
            build(old, old + ".elf")
            runs.append((ref, old + ".elf"))
        if not args.refs_only:
            build(ROOT, os.path.join(tmp, "now.elf"))
            runs.append(("now", os.path.join(tmp, "now.elf")))
        for label, elf in runs:
            profile = {} if args.profile else None
            kind = TRANSITIONS[args.transition] if args.transition else 0
            report(label, run(elf, args.fx, BOARDS[args.board], args.frames, args.fps, args.theme, profile, kind,
                              args.base),
                   args.skip, args.fx == 3)
            if profile:
                print_profile(elf, profile, args.profile == "lines", args.frames)


if __name__ == "__main__":
    sys.exit(main())
