"""Generate a minimal GLB plus textured glTF and GLB equivalents for offline tests."""
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from contract_samples import preview_png, triangle_glb

root = Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
(root / "triangle.glb").write_bytes(triangle_glb())
data = bytearray()
views = []
accessors = []


def view(raw):
    data.extend(bytes(-len(data) % 4))
    views.append(dict(buffer=0, byteOffset=len(data), byteLength=len(raw)))
    data.extend(raw)
    return len(views) - 1


def attr(kind, size, values, **kwargs):
    fmt = "H" if size == 1 else "f"
    raw = struct.pack("<" + fmt * len(values), *values)
    accessors.append(dict(bufferView=view(raw), componentType=5123 if fmt == "H" else 5126,
                          type=kind, count=len(values) // size, **kwargs))
    return len(accessors) - 1


positions = attr("VEC3", 3, [-1,-1,0, 1,-1,0, 0,1,0], min=[-1,-1,0], max=[1,1,0])
normals = attr("VEC3", 3, [0,0,1] * 3)
uv = attr("VEC2", 2, [0,0, 1,0, 0.5,1])
indices = attr("SCALAR", 1, [0,0,1, 0,1,2])
attrs = dict(POSITION=positions, NORMAL=normals, TEXCOORD_0=uv, TEXCOORD_1=uv)
mesh = dict(primitives=[dict(attributes=attrs, indices=indices, material=0),
                        dict(attributes=attrs, indices=indices, material=1)])
base = dict(baseColorTexture=dict(index=0), metallicFactor=0)
doc = dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=[0])],
           nodes=[dict(children=[1,2]), dict(mesh=0, scale=[-1,0.8,1]), dict(mesh=0, translation=[2,0,0])],
           meshes=[mesh], bufferViews=views, accessors=accessors,
           materials=[dict(pbrMetallicRoughness=base, alphaMode="MASK"),
                      dict(pbrMetallicRoughness=base, normalTexture=dict(index=1, texCoord=1), alphaMode="BLEND")],
           images=[dict(uri="color.png")], textures=[dict(source=0), dict(source=0)],
           buffers=[dict(uri="mesh.bin", byteLength=len(data))])
png = preview_png(0)
(root / "color.png").write_bytes(png)
(root / "mesh.bin").write_bytes(data)
(root / "sample.gltf").write_text(json.dumps(doc))
(root / "required.gltf").write_text(json.dumps(dict(doc, extensionsUsed=["TEST_unsupported"],
                                                   extensionsRequired=["TEST_unsupported"])))
(root / "missing.gltf").write_text(json.dumps(dict(doc, images=[dict(uri="absent.png")])))
bad_data = bytearray(data)
struct.pack_into("<H", bad_data, views[-1]["byteOffset"] + 10, 3)
(root / "invalid.bin").write_bytes(bad_data)
(root / "invalid.gltf").write_text(json.dumps(dict(doc, buffers=[dict(uri="invalid.bin", byteLength=len(data))])))
doc["images"] = [dict(bufferView=view(png), mimeType="image/png")]
doc["buffers"] = [dict(byteLength=len(data))]
data.extend(bytes(-len(data) % 4))
header = json.dumps(doc).encode()
header += b" " * (-len(header) % 4)
(root / "sample.glb").write_bytes(struct.pack("<4sIIII", b"glTF", 2, 28 + len(header) + len(data),
                                            len(header), 0x4e4f534a) + header +
                                  struct.pack("<I4s", len(data), b"BIN\0") + data)
