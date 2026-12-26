#!/usr/bin/env python3
"""cast.py NAME STATE ID[,ID..] [FROM] [TO] [N]: casts attacks (hex ids) from a battle save state
and puts N frames of each, one attack per row, in $OUT/NAME.png. Needs Pillow.

ROM= the ROM (required)  BIN= another build  OUT= output folder  J=4 at a time  CW=320 width of a picture
MORE='Spells3D = off' more qol.ini lines  FF6_VOXEL_LIGHT=1 the Switch's drawing path

The state must be in a battle, with the first menu open for a character whose second command is
a tool or a spell list: the script pokes the attack into the four command slots ($205A + $14C * n).
Good windows: most attacks 345-520, sword and blitz techniques 285-400, summons 420-860."""
import os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from PIL import Image, ImageDraw

here = Path(__file__).resolve().parent
name, state = sys.argv[1], os.path.abspath(sys.argv[2])
ids = [int(x, 16) for x in sys.argv[3].split(",")]
first, last, count = [int(v) for v in sys.argv[4:7]] + [330, 700, 8][len(sys.argv[4:7]):]
rom = Path(os.environ["ROM"]).read_bytes()[-0x400000:]
out = Path(os.environ.get("OUT", here.parents[1] / "build/visual")).resolve()
out.mkdir(parents=True, exist_ok=True)


def one(i):
    target = rom[0x46AC0 + i * 14]
    s = "wait 3\nloadstate 1\nwait 4\n"
    s += "".join("poke %04x %02x7f%02x01\n" % (0x205A + 0x14C * k, i, target) for k in range(4))
    s += "wait 16\npress down 4\nwait 10\npress a 4\nwait 30\npress a 4\nwait 30\npress a 4\nwait %d\nquit\n" % max(last - 120, 60)
    n = "%s_%02x" % (name, i)
    script = out / (n + ".txt")
    script.write_text(s)
    ini = "Voxel = on\\nField3D = on\\nBattle3D = on\\n" + os.environ.get("MORE", "") + "\\n"
    subprocess.run(["bash", str(here / "cap.sh"), n, str(script), str(first), str(last), state],
                   env={**os.environ, "INI": ini, "OUT": str(out)}, capture_output=True)
    return n


with ThreadPoolExecutor(int(os.environ.get("J", "4"))) as pool:
    names = list(pool.map(one, ids))
w = int(os.environ.get("CW", "320")); h = w * 9 // 16
sheet = Image.new("RGB", (count * w, len(names) * h)); pen = ImageDraw.Draw(sheet)
for r, n in enumerate(names):
    frames = sorted((out / n / "out").glob("*.png"))
    if not frames:
        print(n, "drew nothing: see", out / n / "log.txt")
    for k in range(count if frames else 0):
        sheet.paste(Image.open(frames[k * len(frames) // count]).convert("RGB").resize((w, h)), (k * w, r * h))
    pen.text((3, r * h + 2), n, fill=(255, 255, 0))
sheet.save(out / (name + ".png")); print(out / (name + ".png"))
