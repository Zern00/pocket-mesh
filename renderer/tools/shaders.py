"""Build the portable shader bundle on the host, including for Android builds."""
import argparse
import json
import math
from pathlib import Path
import re
import struct
import subprocess


def run(*args):
    return subprocess.check_output(args, text=True)


def push_range(meta):
    if not meta.get("push_constants"):
        return "", 0
    block = meta["types"][meta["push_constants"][0]["type"]]
    size = 0
    for member in block["members"]:
        typename = member["type"]
        if typename == "mat4":
            length = 64
        elif typename in ("vec4", "ivec4", "uvec4"):
            length = 16
        elif typename in ("float", "int", "uint"):
            length = 4
        else:
            raise ValueError(f"Unhandled portable push constant type {typename}")
        if member.get("array"):
            if member["array_stride"] % 16:
                raise ValueError("Push array stride differs from std140")
            length = member["array_stride"] * math.prod(member["array"])
        size = max(size, member["offset"] + length)
    if size > 128:
        raise ValueError("Push constants exceed 128 bytes")
    return block["name"], size


def compile_shader(args, source, suffix="", defines=()):
    tag = source.name.replace(".", "_") + suffix
    spv = args.output.parent / (source.name + suffix + ".spv")
    run(args.compiler, "--target-env=vulkan1.1", *("-D" + flag for flag in defines), source, "-o", spv)
    run(args.validator, "--target-env", "vulkan1.1", spv)
    reflection = run(args.cross, spv, "--reflect")
    spv.with_suffix(".json").write_text(reflection)
    meta = json.loads(reflection)
    mode = meta["entryPoints"][0]["mode"]
    stage = "ShaderStage::" + {"vert": "Vertex", "frag": "Fragment", "comp": "Compute"}[mode]
    version = "310" if mode == "comp" or meta.get("ssbos") or meta.get("images") else "300"
    flags = ["--fixup-clipspace"] if mode == "vert" else []
    es = run(args.cross, spv, "--es", "--version", version, "--glsl-emit-push-constant-as-ubo", *flags)
    push_name, push_size = push_range(meta)
    entries = []
    slot_defines = []
    seen = set()
    for kind, descriptor in [("ubos", "UniformBuffer"), ("textures", "CombinedImageSampler"),
                             ("ssbos", "StorageBuffer"), ("images", "StorageImage")]:
        slot = 0
        for item in meta.get(kind, []):
            key = item["set"], item["binding"]
            if key in seen:
                raise ValueError(f"Conflicting descriptors at {key}")
            seen.add(key)
            count = math.prod(item.get("array", []))
            name = item["name"]
            if not count or not re.search(r"\b" + re.escape(name) + r"\b", es):
                raise ValueError(f"Unsupported binding {name} in {source}")
            if kind in ("ssbos", "images"):
                # Standalone ES validation uses local defaults. The backend
                # specializes these definitions for the shared PipelineLayout.
                macro = f"PS_BINDING_{key[0]}_{key[1]}"
                slot_defines.append(f"#define {macro} {slot}")
                pattern = r"(layout\([^)]*?binding\s*=\s*)\d+([^)]*\)[^;{]*\b" + re.escape(name) + r"\b)"
                es, n = re.subn(pattern, lambda m: m[1] + macro + m[2], es)
                if n != 1:
                    raise ValueError(f"Cannot remap {name} in {source}")
            entries.append(f'{{{key[0]}, {{{key[1]}, DescriptorType::{descriptor}, {stage}, {count}}}, '
                           f'"{name}", {item.get("block_size", 0)}, {slot}}}')
            slot += count
    if slot_defines:
        version_line, body = es.split("\n", 1)
        es = "\n".join([version_line, *slot_defines, body])
    # SwiftShader 4 on Android can return zero for fragment UBO members.
    # Generate a plain-uniform alternative only for homogeneous float blocks.
    flat = ""
    blocks = meta.get("push_constants", []) + meta.get("ubos", [])
    if version == "300" and blocks and all(
        m["type"] in ("vec4", "mat4") for block in blocks for m in meta["types"][block["type"]]["members"]
    ):
        flat = run(args.cross, spv, "--es", "--version", version, "--glsl-emit-push-constant-as-ubo",
                   "--flatten-ubo", *flags)
    es_path = spv.with_suffix(".gles")
    es_path.write_text(es)
    if args.glsl_validator:
        subprocess.run([args.glsl_validator, "-S", mode, es_path], check=True)
    blob = spv.read_bytes()
    words = struct.unpack(f"<{len(blob)//4}I", blob)
    rows = [", ".join(f"0x{x:08x}" for x in words[i:i+8]) for i in range(0, len(words), 8)]
    joined = ",\n    ".join(rows)
    bindings = ",\n    ".join(entries)
    return f'''inline constexpr std::uint32_t {tag}_code[] = {{
    {joined}
}};
inline constexpr std::array<ShaderBinding, {len(entries)}> {tag}_bindings{{{{
    {bindings}
}}}};
inline constexpr ShaderAsset {tag}{{{stage}, {tag}_code, R"GLSL({es})GLSL",
    {{{tag}_bindings, {push_size}, "{push_name}"}}, R"GLSL({flat})GLSL"}};
'''


def family(args, source):
    spec = json.loads(source.read_text())
    flags = spec["variants"]
    name = spec["name"]
    vertex = source.parent / spec["vertex"]
    tags = []
    for mask in range(1 << len(flags)):
        defines = [flag for bit, flag in enumerate(flags) if mask & (1 << bit)]
        suffix = f"_{mask}"
        yield compile_shader(args, vertex, suffix, defines)
        tags.append(vertex.name.replace(".", "_") + suffix)
    yield f'inline constexpr ShaderAsset {name}_variants[] = {{{", ".join(tags)}}};'
    for i, flag in enumerate(flags):
        yield f'inline constexpr unsigned {name}_{flag} = {1 << i};'

    params = None
    for fragment in spec["fragments"]:
        yield compile_shader(args, source.parent / fragment)
        meta = json.loads((args.output.parent / (fragment + ".json")).read_text())
        block = next(u for u in meta["ubos"] if u["name"] == spec["materialBlock"])
        layout = meta["types"][block["type"]]["members"]
        if params is not None and params != layout:
            raise ValueError("Inconsistent material layout across passes")
        params = layout
    yield f'inline constexpr unsigned {name}_size = {block["block_size"]};'
    yield "struct Parameter { std::string_view name; unsigned offset; std::array<float,4> value; };"
    yield f'inline constexpr Parameter {name}_parameters[] = {{'
    for member in params:
        key = member["name"]
        values = spec["defaults"][key]
        if member["type"] != "vec4" or len(values) != 4:
            raise ValueError("Portable material parameters use vec4")
        value = ", ".join(str(float(x)) + "f" for x in values)
        yield f'    {{"{key}", {member["offset"]}, {{{value}}}}},'
    yield "};"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default="glslc")
    parser.add_argument("--validator", default="spirv-val")
    parser.add_argument("--glsl-validator")
    parser.add_argument("--cross", default="spirv-cross")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("sources", type=Path, nargs="+")
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    code = ['// Generated by renderer/tools/shaders.py', '// clang-format off', '#pragma once',
            '#include "pocketscene/rhi/resources.hpp"', 'namespace pocketscene::rhi::assets {']
    for source in args.sources:
        if source.suffix == ".json":
            code.extend(family(args, source))
        else:
            code.append(compile_shader(args, source).rstrip())
    code.extend(["} // namespace pocketscene::rhi::assets", "// clang-format on"])
    args.output.write_text("".join(line.rstrip() + "\n" for line in "\n".join(code).splitlines()))


if __name__ == "__main__":
    main()
