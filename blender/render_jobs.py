"""Blender entry point: blender -b --factory-startup -P blender/render_jobs.py -- jobs.json

Renders every job in jobs.json (written by tools/render_art.py) and writes a
<tmp>/meta.json next to each job's frames. Do not run directly; use
`make art` or `python3 tools/render_art.py`.
"""

import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from panel_art import common, widgets, panel  # noqa: E402


def run(job):
    os.makedirs(job['tmp'], exist_ok=True)
    kind = job['kind']
    if kind in ('knob', 'fader', 'button', 'toggle'):
        common.reset_scene()
        meta = {'knob': widgets.render_knob, 'fader': widgets.render_fader,
                'button': widgets.render_button, 'toggle': widgets.render_toggle}[kind](job)
    elif kind == 'panel':
        mask = os.path.join(job['tmp'], "mask.png")
        panel.build_mask(job, mask)
        out = os.path.join(job['tmp'], "panel.png")
        panel.build_panel(job, mask, out)
        meta = {"frames": [out], "mask": mask}
    elif kind == 'glass':
        out = os.path.join(job['tmp'], "glass.png")
        panel.build_glass(job, out)
        meta = {"frames": [out]}
    else:
        raise ValueError("unknown job kind %r" % kind)
    with open(os.path.join(job['tmp'], "meta.json"), "w") as f:
        json.dump(meta, f, indent=1)


def main():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    with open(argv[0]) as f:
        jobs = json.load(f)
    failed = 0
    for job in jobs:
        t = time.time()
        print("[art] rendering %s (%s)" % (job['name'], job['kind']), flush=True)
        try:
            run(job)
            print("[art] done %s in %.1f s" % (job['name'], time.time() - t), flush=True)
        except Exception:
            failed += 1
            traceback.print_exc()
            print("[art] FAILED %s" % job['name'], flush=True)
    sys.exit(1 if failed else 0)


main()
