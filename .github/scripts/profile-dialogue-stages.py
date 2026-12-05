"""Instrument disposable source copies for the dialogue stage breakdown."""
from pathlib import Path
import re
import sys


declarations = """\
struct DialogueScope { double start; int stage, parent; };
extern struct DialogueScope dialogue_stage_enter(int stage);
extern void dialogue_stage_finish(struct DialogueScope *);
"""
functions = {
    "ass_render.c": {
        "parse_events": 0,
        "retrieve_glyphs": 3,
        "preliminary_layout": 2,
        "wrap_lines_smart": 2,
        "compute_string_bbox": 2,
        "ass_fix_collisions": 2,
        "render_and_combine_glyphs": 3,
        "render_text": 4,
        "render_bitmap_rgba": 5,
        "materialize_deferred_rgba": 5,
    },
    "ass_shaper.c": {
        "ass_shaper_find_runs": 1,
        "ass_shaper_shape": 1,
    },
}

root = Path(sys.argv[1])
required = {"parse_events", "ass_shaper_shape", "render_and_combine_glyphs", "render_text"}
for name, stages in functions.items():
    path = root / "libass" / name
    source = path.read_text(encoding="utf-8")
    for function, stage in stages.items():
        pattern = rf"(^[^\n]*\b{function}\([^;{{}}]*?\)\n\{{\n)"
        inject = (
            "    struct DialogueScope dialogue_scope "
            "__attribute__((cleanup(dialogue_stage_finish))) = "
            f"dialogue_stage_enter({stage});\n"
        )
        source, count = re.subn(pattern, lambda match: match[0] + inject, source, flags=re.M)
        if count > 1 or (not count and function in required):
            raise ValueError(f"Unexpected definition count for {function}: {count}")
    path.write_text(declarations + source, encoding="utf-8")
