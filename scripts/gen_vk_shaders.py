#!/usr/bin/env python3
"""Generate src/present/present_vk_shaders.h from compiled SPIR-V files.

Usage:
    glslangValidator -V --target-env vulkan1.1 -o /tmp/scene.vert.spv scene.vert
    ...
    scripts/gen_vk_shaders.py /tmp <output header>
"""
import os
import struct
import sys

SHADERS = [
    ("post.vert", "present_vk_spv_ui_vert"),
    ("composite.frag", "present_vk_spv_ui_frag"),
]


def main() -> int:
    spv_dir = sys.argv[1] if len(sys.argv) > 1 else "/tmp"
    out_path = sys.argv[2] if len(sys.argv) > 2 else "src/present/present_vk_shaders.h"
    out = [
        "/* Generated from src/present/shaders/*.glsl with glslangValidator -V. */",
        "#ifndef PRESENT_VK_SHADERS_H",
        "#define PRESENT_VK_SHADERS_H",
        "#include <stdint.h>",
        "",
    ]
    for src, sym in SHADERS:
        path = os.path.join(spv_dir, src + ".spv")
        with open(path, "rb") as f:
            data = f.read()
        words = struct.unpack("<%dI" % (len(data) // 4), data)
        out.append("static const uint32_t %s[] = {" % sym)
        for i in range(0, len(words), 8):
            out.append("    " + ", ".join("0x%08xu" % w for w in words[i:i + 8]) + ",")
        out.append("};")
        out.append("static const size_t %s_size = sizeof(%s);" % (sym, sym))
        out.append("")
    out.append("#endif")
    with open(out_path, "w") as f:
        f.write("\n".join(out) + "\n")
    print("wrote", out_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
