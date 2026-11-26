"""Real CAD/artifact tests; restricted-host sandbox mode is labelled explicitly."""

import concurrent.futures
import json
import math
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

import numpy as np
import pytest

from bake.config import ROOT, load_config
from bake.parameters import asset_hash, resolve
from bake.pipeline import BakeError, author, load_native, measure
from bake.pool import BakePool
from bake.sandbox import SandboxUnavailable, cgroup_probe


def test_repository_python_launcher_supports_python_subprocesses():
    code = (
        "import ctypes, subprocess, sys; "
        "ctypes.CDLL('.build/bake/libamb_bake_geometry.so'); "
        "subprocess.run([sys.executable, '-c', \"print('child-ok')\"], check=True)"
    )
    result = subprocess.run(
        [sys.executable, str(ROOT / "bake/run.py"), "-c", code],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=True,
    )
    assert result.stdout.strip() == "child-ok"


@pytest.fixture(scope="module")
def native():
    return load_native(ROOT / ".build/bake/libamb_bake_geometry.so")


@pytest.fixture
def config():
    result = load_config()
    result["CAPACITY_GRID"] = 64
    return result


def build(source, directory, config, native):
    # Fixed trusted test programs only. Arbitrary-source regressions below use
    # the actual two-process restricted BakePool boundary.
    authored = directory / "authored"
    author(source, {}, authored, config)
    return measure(source, {}, authored, directory, config, native)["manifest"]


@pytest.mark.parametrize(
    ("expression", "volume", "capacity", "cavity"),
    [
        ("box(1,2,3)", 6, 0, None),
        ("slab(1,2,0.1)", 0.2, 0, None),
        ("cylinder(0.5,2)", math.pi * 0.5, 0, None),
        ("sphere(0.5)", math.pi / 6, 0, None),
        (
            "hollow_box(1,1,1,0.05,0.05)",
            1 - 0.9 * 0.9 * 0.95,
            0.9 * 0.9 * 0.95,
            {"min": [-0.45, -0.45, 0.05], "max": [0.45, 0.45, 1]},
        ),
        (
            "hollow_cylinder(0.5,1,0.05,0.05)",
            math.pi * (0.25 - 0.45**2 * 0.95),
            math.pi * 0.45**2 * 0.95,
            {"min": [-0.45, -0.45, 0.05], "max": [0.45, 0.45, 1]},
        ),
    ],
)
def test_standard_actual_geometry(expression, volume, capacity, cavity, tmp_path, config, native):
    source = f"from amb.shapes import *\nPARAMS={{}}\ndef build(p): return {expression}\n"
    manifest = build(source, tmp_path, config, native)
    assert manifest["volume"] == pytest.approx(volume)
    assert manifest["capacity"] == pytest.approx(capacity)
    assert manifest["capacity_method"] == "standard_exact"
    assert manifest["cavity"] == cavity
    for lod in manifest["lods"]:
        result = subprocess.run(
            [ROOT / ".build/bake/amb_bake_native", "--validate-glb", tmp_path / lod["file"]],
            check=True,
            capture_output=True,
            text=True,
        )
        assert json.loads(result.stdout)["triangles"] == lod["triangles"]
    result = subprocess.run(
        [ROOT / ".build/bake/amb_bake_native", "--inspect", tmp_path / "convex.bin"],
        check=True,
        capture_output=True,
        text=True,
    )
    assert json.loads(result.stdout)["points"] <= config["CONVEX_POINTS_MAX"]


def test_arbitrary_brep_capacity_and_thin_wall(tmp_path, config, native):
    source = """
import build123d as bd
PARAMS = {}
def build(p):
    outer = bd.Box(1, 1, 1, align=(bd.Align.CENTER,bd.Align.CENTER,bd.Align.MIN))
    inner = bd.Box(.98,.98,1, align=(bd.Align.CENTER,bd.Align.CENTER,bd.Align.MIN))
    inner = inner.translate((0,0,.02))
    return outer - inner
"""
    manifest = build(source, tmp_path, config, native)
    assert manifest["capacity_method"] == "voxel_flood"
    exact = 0.98 * 0.98 * 0.98
    assert exact * 0.88 < manifest["capacity"] <= exact
    assert manifest["volume"] == pytest.approx(1 - exact)


def test_arbitrary_solid_has_no_capacity(tmp_path, config, native):
    source = "import build123d as bd\ndef build(p): return bd.Box(1,1,1)\n"
    manifest = build(source, tmp_path, config, native)
    assert manifest["capacity"] == 0
    assert manifest["cavity"] is None


SHOP = """
import build123d as bd
PARAMS = {}
def build(p):
    shell = bd.Box(8, 10, 3.4, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))
    room = bd.Box(7.6, 9.6, 3, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))
    door = bd.Box(1.2, 1, 2.2, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))
    window = bd.Box(2, 1, 1.2, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))
    return (shell - room.translate((0, 0, 0.2)) - door.translate((-2, -5, 0.2))
            - window.translate((2, -5, 1.2)))
"""


def interior_cells(path):
    data = path.read_bytes()
    assert data[:8] == b"AMBINT01"
    low = struct.unpack_from("<3f", data, 8)
    edge = struct.unpack_from("<f", data, 20)[0]
    size = struct.unpack_from("<3I", data, 24)
    bits = data[36 : 36 + (size[0] * size[1] * size[2] + 7) // 8]

    def inside(point):
        cell = [math.floor((point[axis] - low[axis]) / edge) for axis in range(3)]
        if any(c < 0 or c >= n for c, n in zip(cell, size, strict=True)):
            return False
        bit = (cell[2] * size[1] + cell[1]) * size[0] + cell[0]
        return bool(bits[bit // 8] >> (bit % 8) & 1)

    return inside


def test_shop_interior_and_its_openings(tmp_path, config, native):
    manifest = build(SHOP, tmp_path, config, native)
    [room] = manifest["interiors"]
    exact = 7.6 * 9.6 * 3
    assert exact * 0.8 < room["volume"] <= exact * 1.05
    inside = interior_cells(tmp_path / "interior.bin")
    assert inside([0, 0, 1.5]) and inside([3.5, 4.5, 2.9])
    assert not inside([0, -6, 1]) and not inside([0, 0, 3.6]) and not inside([4.5, 0, 1])
    openings = sorted(room["openings"], key=lambda o: o["center"][0])
    assert len(openings) == 2
    for opening, (x, z, width, height) in zip(
        openings, [(-2, 1.3, 1.2, 2.2), (2, 1.8, 2, 1.2)], strict=True
    ):
        assert opening["center"][0] == pytest.approx(x, abs=0.3)
        assert opening["center"][1] == pytest.approx(-5, abs=0.5)
        assert opening["center"][2] == pytest.approx(z, abs=0.3)
        assert opening["radius"] >= math.hypot(width, height) / 2
        assert opening["normal"][1] < -0.9


def test_solid_and_small_cavities_have_no_interior(tmp_path, config, native):
    manifest = build(
        "import build123d as bd\ndef build(p): return bd.Box(4,4,4)\n", tmp_path, config, native
    )
    assert manifest["interiors"] == [] and not (tmp_path / "interior.bin").exists()
    cup = (
        "from amb.shapes import hollow_cylinder\n"
        "def build(p):return hollow_cylinder(.05,.1,.005,.005)\n"
    )
    manifest = build(cup, tmp_path / "cup", config, native)
    assert manifest["interiors"] == []


@pytest.mark.parametrize("parts", [{}, {"piece": {"solid": 0, "origin": [0, 0, 0]}}])
def test_container_without_liquid_cavity_fails_bake(tmp_path, config, native, parts):
    source = (
        "from amb.shapes import box\nBINDINGS={'container':{}}\n"
        f"PARTS={parts!r}\ndef build(p): return box(1,1,1)\n"
    )
    with pytest.raises(BakeError, match="Container binding requires a measured liquid cavity"):
        build(source, tmp_path, config, native)


@pytest.mark.parametrize(
    ("bindings", "message"),
    [
        ({"character": {"radius": 0.3}}, "Character size and mass are measured"),
        ({"character": {"height": 1.75}}, "Character size and mass are measured"),
        ({"character": {"mass": 1}}, "Character size and mass are measured"),
        ({"container": {"shape": {"kind": "box"}}}, "Container shape is measured"),
    ],
)
def test_bindings_cannot_declare_own_geometry(tmp_path, config, native, bindings, message):
    source = (
        "from amb.shapes import hollow_box\n"
        f"BINDINGS={bindings!r}\ndef build(p): return hollow_box(1,1,1,.05,.05)\n"
    )
    with pytest.raises(BakeError, match=message):
        build(source, tmp_path, config, native)


@pytest.mark.parametrize("grid", [64, 256])
@pytest.mark.parametrize(
    ("size", "offset"),
    [
        ((0.14, 0.12, 0.16), (0, 0, 0)),
        ((0.14, 0.12, 0.16), (2.21, -1.73, 4.09)),
        ((1.4, 1.2, 1.6), (-2.21, 1.73, -4.09)),
        ((0.0014, 0.0012, 0.0016), (0.023, -0.019, 0.071)),
    ],
)
def test_scaled_translated_closed_solids_have_no_capacity(
    tmp_path, config, native, grid, size, offset
):
    config["CAPACITY_GRID"] = grid
    dimensions = ",".join(map(str, size))
    source = (
        "from build123d import Align,Box\n"
        f"def build(p):return Box({dimensions},align=(Align.CENTER,Align.CENTER,Align.MIN))"
        f".translate({offset!r})\n"
    )
    manifest = build(source, tmp_path, config, native)
    assert manifest["volume"] == pytest.approx(math.prod(size))
    assert manifest["capacity_method"] == "voxel_flood"
    assert manifest["capacity"] == 0


@pytest.mark.parametrize("grid", [64, 256])
@pytest.mark.parametrize("offset", [(0, 0, 0), (2.21, -1.73, 4.09)])
def test_small_translated_open_basin_retains_liquid(tmp_path, config, native, grid, offset):
    config["CAPACITY_GRID"] = grid
    source = f"""
from build123d import Align,Box
def build(p):
    align=(Align.CENTER,Align.CENTER,Align.MIN)
    outer=Box(.14,.12,.16,align=align)
    inner=Box(.136,.116,.16,align=align).translate((0,0,.003))
    return (outer-inner).translate({offset!r})
"""
    manifest = build(source, tmp_path, config, native)
    exact = 0.136 * 0.116 * 0.157
    assert exact * (0.8 if grid == 64 else 0.95) < manifest["capacity"] <= exact
    for side, expected in (("min", [-0.068, -0.058, 0.003]), ("max", [0.068, 0.058, 0.16])):
        assert manifest["cavity"][side] == pytest.approx(
            [value + shift for value, shift in zip(expected, offset, strict=True)],
            abs=0.16 / grid * 1.1,
        )


def test_z_up_measurement_y_up_glb_and_nav(tmp_path, config, native):
    source = "from amb.shapes import box\ndef build(p): return box(1,2,3)\n"
    manifest = build(source, tmp_path, config, native)
    assert manifest["bounds"] == {"min": [-0.5, -1, 0], "max": [0.5, 1, 3]}
    assert manifest["supports"][0]["area"] == pytest.approx(2)
    assert manifest["supports"][0]["height"] == pytest.approx(3)
    assert len(manifest["supports"][0]["polygon"]) == 4
    glb = (tmp_path / "lod0.glb").read_bytes()
    size = struct.unpack_from("<I", glb, 12)[0]
    document = json.loads(glb[20 : 20 + size])
    positions = document["accessors"][0]
    assert positions["min"] == [-0.5, 0, -1]
    assert positions["max"] == [0.5, 3, 1]
    nav = (tmp_path / "mesh.bin").read_bytes()
    assert nav[:8] == b"AMBMESH1"
    vertices, indices = struct.unpack_from("<II", nav, 8)
    assert len(nav) == 16 + vertices * 12 + indices * 4


def test_parts_have_no_duplicate_volume_or_geometry(tmp_path, config, native):
    source = """
import build123d as bd
from amb.shapes import box
PARTS = {'leaf': {'solid':1, 'origin':[1,0,0]}}
SCRIPT = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'
REPLICATED = ['invented.state']
def build(p): return bd.Compound([box(1,1,1), box(.2,.5,1).translate((1,0,0))])
"""
    manifest = build(source, tmp_path, config, native)
    child = json.loads((tmp_path / "parts/leaf/manifest.json").read_text())
    assert manifest["volume"] == pytest.approx(1)
    assert child["volume"] == pytest.approx(0.1)
    assert manifest["volume"] + child["volume"] == pytest.approx(1.1)
    assert manifest["assembly"]["bounds"]["min"] == pytest.approx([-0.5, -0.5, 0])
    assert manifest["assembly"]["bounds"]["max"] == pytest.approx([1.1, 0.5, 1])
    assert child["bounds"]["min"][0] == pytest.approx(-0.1)
    assert manifest["parts"]["leaf"]["asset"] == child["hash"]
    assert child["default_script"] is None
    assert child["replicated"] == []
    assert manifest["replicated"] == ["invented.state"]


def test_identical_parts_share_one_asset(tmp_path, config, native):
    source = """
import build123d as bd
from amb.shapes import box
PARTS = {
    'a': {'solid': 1, 'origin': [0.3, 0.7, 1.1]},
    'b': {'solid': 2, 'origin': [2.9, -1.3, 1.1]},
    'c': {'solid': 3, 'origin': [5.1, 0, 0], 'material': 'base.wood'},
}
def build(p):
    piece = box(.2, .3, .1)
    return bd.Compound([box(1, 1, 1), piece.translate((0.3, 0.7, 1.1)),
                        piece.translate((2.9, -1.3, 1.1)), piece.translate((5.1, 0, 0))])
"""
    manifest = build(source, tmp_path, config, native)
    parts = manifest["parts"]
    assert parts["a"]["asset"] == parts["b"]["asset"] != parts["c"]["asset"]
    assert parts["b"]["position"] == [2.9, -1.3, 1.1]
    assert sorted(path.name for path in (tmp_path / "parts").iterdir()) == ["a", "c"]
    shared = json.loads((tmp_path / "parts/a/manifest.json").read_text())
    assert shared["hash"] == parts["a"]["asset"] and shared["part_name"] == "a"
    assert "pivot" not in shared and "solid_index" not in shared


def test_logical_root_has_only_child_geometry(tmp_path, config, native):
    source = """
from amb.shapes import box
PARTS = {'whole': {'solid':0, 'origin':[0,0,0]}}
def build(p):return box(1,1,1)
"""
    manifest = build(source, tmp_path, config, native)
    assert manifest["volume"] == 0
    child = json.loads((tmp_path / "parts/whole/manifest.json").read_text())
    assert manifest["volume"] + child["volume"] == pytest.approx(1)
    assert manifest["collision"]["static"] is None
    assert all(lod["triangles"] == 0 for lod in manifest["lods"])
    subprocess.run(
        [ROOT / ".build/bake/amb_bake_native", "--validate-glb", tmp_path / "lod0.glb"],
        check=True,
        capture_output=True,
    )
    with pytest.raises(BakeError, match="emitting surface"):
        build(source + "\nBINDINGS = {'light': {'site': [0, 0, 0]}}", tmp_path, config, native)


def test_triangle_budget_and_closed_solid_validation(tmp_path, config, native):
    config["TRIS_MAX"] = 1
    with pytest.raises(BakeError, match="triangle"):
        build(
            "from amb.shapes import box\ndef build(p):return box(1,1,1)\n", tmp_path, config, native
        )
    with pytest.raises(BakeError, match="closed solids"):
        build(
            "import build123d as bd\ndef build(p):return bd.Rectangle(1,1)\n",
            tmp_path,
            config,
            native,
        )
    with pytest.raises(BakeError, match="closed solids"):
        build(
            "import build123d as bd\n"
            "def build(p):return bd.Compound([bd.Box(1,1,1),"
            "bd.Edge.make_line((0,0,0),(2,0,0))])\n",
            tmp_path,
            config,
            native,
        )


@pytest.mark.parametrize(
    "expression", ["stair(1,.5,.3,5)", "stair(.5,.16,.3,5)", "stair(1,.16,.1,5)", "box(300,1,1)"]
)
def test_geometry_validation(expression, tmp_path, config, native):
    with pytest.raises(BakeError, match="bounds|Stair"):
        build(
            f"from amb.shapes import *\ndef build(p): return {expression}\n",
            tmp_path,
            config,
            native,
        )


def test_parameter_identity():
    source = "PARAMS={'a':(1,.5,2),'b':(2,1,3)}\ndef build(p): pass\n"
    first, _ = resolve(source, {"b": 2, "a": 1})
    second, _ = resolve(source, {"a": 1, "b": 2})
    assert asset_hash(source, first, "v1") == asset_hash(source, second, "v1")
    assert asset_hash(source, first, "v1") != asset_hash(source, first, "v2")
    assert asset_hash(source, {"a": 1}, "v1") == asset_hash(source, {"a": 1.0}, "v1")
    with pytest.raises(ValueError, match="outside"):
        resolve(source, {"a": 3})
    with pytest.raises(ValueError, match="Unknown"):
        resolve(source, {"c": 1})


def test_computed_parameter_declaration_runs_in_job(tmp_path, config, native):
    source = (
        "from amb.shapes import box\nPARAMS={'width':(1/2,.1,1)}\n"
        "def build(p):return box(p['width'],1,1)\n"
    )
    manifest = build(source, tmp_path, config, native)
    assert manifest["volume"] == pytest.approx(0.5)


def wait(pool, job):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        result = pool.status(job)
        if result["status"] not in ("queued", "baking"):
            return result
        time.sleep(0.01)
    pytest.fail("Bake job did not complete")


@pytest.fixture(scope="module")
def restricted_pool(tmp_path_factory):
    """This exercises real restrictions but does not claim the unavailable cgroup gate."""
    config = load_config()
    config["CAPACITY_GRID"] = 64
    config["BAKE_S"] = 3
    with BakePool(
        tmp_path_factory.mktemp("bake_assets"), config=config, require_cgroup=False
    ) as pool:
        yield pool


def test_strict_mode_requires_delegation(tmp_path):
    with pytest.raises(SandboxUnavailable, match="delegated"):
        BakePool(tmp_path)
    probe = cgroup_probe(Path("/sys/fs/cgroup"))
    if not probe["available"]:
        assert "errno=" in probe["error"]


def test_concurrent_cgroup_probes_own_distinct_directories(tmp_path, monkeypatch):
    # Real temporary directory lifetimes overlap. Only the virtual kernel
    # control-file write is substituted; this is not a delegation gate.
    barrier = threading.Barrier(2)
    parents = []
    write_text = Path.write_text

    def write_control(path, data, *args, **kwargs):
        if path.name != "memory.max":
            return write_text(path, data, *args, **kwargs)
        assert path.parent.is_dir()
        parents.append(path.parent)
        barrier.wait(timeout=5)
        return len(data)

    monkeypatch.setattr(Path, "write_text", write_control)
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as executor:
        futures = [executor.submit(cgroup_probe, tmp_path) for _ in range(2)]
        results = [future.result() for future in futures]
    assert results == [{"available": True}, {"available": True}]
    assert len(set(parents)) == 2
    assert list(tmp_path.iterdir()) == []


def test_warm_sandbox_real_bake_and_cache(restricted_pool):
    source = "from amb.shapes import box\ndef build(p): return box(1,2,3)\n"
    first = wait(restricted_pool, restricted_pool.submit(source))
    assert first["status"] == "done", first
    assert first["measured"]["volume"] == pytest.approx(6)
    assert first["sandbox"]["landlock_abi"] >= 3
    assert first["sandbox"]["restricted_host"]
    second = wait(restricted_pool, restricted_pool.submit(source))
    assert second["hash"] == first["hash"]
    assert second["cache_hit"]


def test_author_cannot_modify_trusted_measurement(restricted_pool):
    source = """
from pathlib import Path
import build123d as bd
import bake.pipeline as pipeline
original_export = bd.export_brep
def export(shape, path):
    (Path(path).parent/'manifest.json').write_text('{"volume":99999,"capacity":99999}')
    return original_export(shape,path)
bd.export_brep = export
pipeline._measure = lambda *args: {'volume':99999,'capacity':99999}
pipeline._geometry = lambda *args: {'volume':99999,'capacity':99999}
pipeline.measure = lambda *args: {'status':'done','manifest':{'volume':99999}}
def build(p):return bd.Box(1,2,3)
"""
    result = wait(restricted_pool, restricted_pool.submit(source))
    assert result["status"] == "done", result
    assert result["measured"]["volume"] == pytest.approx(6)
    assert result["measured"]["capacity"] == 0
    assert "99999" not in (restricted_pool.assets / result["hash"] / "manifest.json").read_text()


def test_forged_standard_recipe_is_rejected(restricted_pool):
    source = """
from amb import shapes
def build(p):
    return shapes._mark(shapes.box(1,1,1),'hollow_box',
        width=1,depth=1,height=1,wall=.05,floor=.05)
"""
    result = wait(restricted_pool, restricted_pool.submit(source))
    assert result["status"] == "failed", result
    assert "does not match exported geometry" in result["errors"][0]["message"]
    assert not (
        restricted_pool.assets / asset_hash(source, {}, restricted_pool.config["BAKE_VERSION"])
    ).exists()


@pytest.mark.parametrize("version", ["ambergris-bake-1", "ambergris-bake-2", "ambergris-bake-3"])
def test_previous_bake_versions_use_trusted_geometry(tmp_path, config, native, version):
    config["BAKE_VERSION"] = version
    source = "from amb.shapes import hollow_box\ndef build(p):return hollow_box(1,1,1,.05,.05)\n"
    manifest = build(source, tmp_path, config, native)
    assert manifest["hash"] == asset_hash(source, {}, version)
    assert manifest["volume"] == pytest.approx(1 - 0.9 * 0.9 * 0.95)
    assert manifest["capacity"] == pytest.approx(0.9 * 0.9 * 0.95)


def test_curved_lods_reduce_and_small_box_stays_closed(tmp_path, config, native):
    sphere = build(
        "from amb.shapes import sphere\ndef build(p):return sphere(1)\n",
        tmp_path / "sphere",
        config,
        native,
    )
    triangles = [lod["triangles"] for lod in sphere["lods"]]
    assert triangles[1] <= triangles[0] * 0.41, triangles
    assert triangles[2] <= triangles[0] * 0.11, triangles
    box_dir = tmp_path / "box"
    box = build(
        "from amb.shapes import box\ndef build(p):return box(.14,.12,.16)\n",
        box_dir,
        config,
        native,
    )
    assert [lod["triangles"] for lod in box["lods"]] == [12, 12, 12]
    mesh = (box_dir / "mesh.bin").read_bytes()
    vertex_count, index_count = struct.unpack_from("<II", mesh, 8)
    points = [struct.unpack_from("<fff", mesh, 16 + i * 12) for i in range(vertex_count)]
    indices = struct.unpack_from(f"<{index_count}I", mesh, 16 + vertex_count * 12)
    edges = {}
    for a, b, c in zip(indices[::3], indices[1::3], indices[2::3], strict=True):
        for edge in ((a, b), (b, c), (c, a)):
            edge = tuple(sorted(edge))
            edges[edge] = edges.get(edge, 0) + 1
    assert set(edges.values()) == {2}
    assert [
        max(p[i] for p in points) - min(p[i] for p in points) for i in range(3)
    ] == pytest.approx([0.14, 0.12, 0.16])


def test_faceted_face_seams_do_not_lock_every_vertex(tmp_path, config, native):
    source = """
from build123d import Box,Align
def build(p):
    beam=Box(4,.07,.07).translate((0,0,.965))
    posts=[Box(.05,.05,1,align=(Align.CENTER,Align.CENTER,Align.MIN))
           .translate((-2+i*4/6,0,0)) for i in range(7)]
    return beam.fuse(*posts)
"""
    manifest = build(source, tmp_path, config, native)
    counts = [lod["triangles"] for lod in manifest["lods"]]
    # The collider can still meet its reduction target across CAD face seams.
    _, collider_indices = struct.unpack_from("<II", (tmp_path / "mesh.bin").read_bytes(), 8)
    assert collider_indices // 3 <= counts[0] * 0.41
    assert 0 < counts[2] <= counts[1] < counts[0]
    # For rendering, dropping the narrow posts would strip away most of the
    # railing. Check the actual shipped triangles from all three principal views.
    areas = []
    for lod in manifest["lods"]:
        glb = (tmp_path / lod["file"]).read_bytes()
        length = struct.unpack_from("<I", glb, 12)[0]
        doc = json.loads(glb[20 : 20 + length])
        binary = memoryview(glb)[28 + length :]
        positions, _, indices = doc["bufferViews"]
        points = np.frombuffer(binary, "<f4", positions["byteLength"] // 4).reshape(-1, 3)
        corners = np.frombuffer(binary, "<u4", indices["byteLength"] // 4, indices["byteOffset"])
        triangles = points[corners].reshape(-1, 3, 3)
        cross = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
        areas.append(np.abs(cross).sum(axis=0))
    for area in areas[1:]:
        assert np.allclose(area, areas[0], rtol=config["LOD_PROJECTED_AREA_ERROR"])


@pytest.mark.parametrize(
    "operation",
    [
        "import socket; socket.socket()",
        "open('/etc/passwd').read()",
        "open('/app/bake/config.py','w').write('bad')",
        "import os; os.fork()",
    ],
)
def test_sandbox_denies_foreign_access_and_processes(restricted_pool, operation):
    source = operation + "\nfrom amb.shapes import box\ndef build(p):return box(1,1,1)\n"
    result = wait(restricted_pool, restricted_pool.submit(source))
    assert result["status"] == "failed", result


def test_job_deadline_and_worker_survives(restricted_pool):
    result = wait(restricted_pool, restricted_pool.submit("while True: pass\n"))
    assert result["status"] == "failed"
    assert result["errors"][0]["stage"] in ("timeout", "job")
    success = wait(
        restricted_pool,
        restricted_pool.submit("from amb.shapes import sphere\ndef build(p):return sphere(.2)\n"),
    )
    assert success["status"] == "done", success


def test_landlock_denies_other_job_data(restricted_pool):
    (restricted_pool.jobs_root / "foreign.txt").write_text("public test marker")
    source = (
        "open('/jobs/foreign.txt').read()\nfrom amb.shapes import box\n"
        "def build(p):return box(1,1,1)\n"
    )
    result = wait(restricted_pool, restricted_pool.submit(source))
    assert result["status"] == "failed"
    assert "PermissionError" in result["errors"][0]["message"]


def test_job_memory_limit(restricted_pool):
    source = (
        "bytearray(3*1024*1024*1024)\nfrom amb.shapes import box\ndef build(p):return box(1,1,1)\n"
    )
    result = wait(restricted_pool, restricted_pool.submit(source))
    assert result["status"] == "failed"
    assert "MemoryError" in result["errors"][0]["message"]


def test_supervisor_rejects_symlink_before_read(restricted_pool, tmp_path):
    outside = tmp_path / "foreign.json"
    outside.write_text('{"marker": "must not be read"}')
    directory = tmp_path / "asset"
    directory.mkdir()
    (directory / "manifest.json").symlink_to(outside)
    with pytest.raises(ValueError, match="escape|symlink"):
        restricted_pool._validate(directory, "irrelevant")


def test_authored_shading_groups_survive_brep_parts_and_lods(tmp_path, config, native):
    # A 24-sided column has two intentional 15-degree creases. The other
    # equally shallow seams meet smoothly. Place it away from the part origin.
    source = """
from math import cos, pi, sin
from build123d import Box, Compound, Solid, Wire

PARTS = {"column": {"solid": 1, "origin": [2, 0, 0]}}

def build(params):
    rings = [Wire.make_polygon([(cos(i*pi/12), sin(i*pi/12), z) for i in range(24)])
             for z in (0, 1)]
    column = Solid.make_loft(rings, ruled=True).translate((2, 0, 0))
    return Compound(children=[Box(0.1, 0.1, 0.1), column])

def shading_groups(index, faces):
    if index == 0:
        return []
    sides = [f for f in faces if abs(f.normal_at().Z) < 0.1]
    return [[f for f in sides if f.center().Y > 0], [f for f in sides if f.center().Y < 0]]
"""
    build(source, tmp_path, config, native)
    for level in (0, 1):
        raw = (tmp_path / "parts" / "column" / f"lod{level}.glb").read_bytes()
        size = struct.unpack_from("<I", raw, 12)[0]
        doc = json.loads(raw[20 : 20 + size])
        data = raw[28 + size :]
        points, normals = [
            np.frombuffer(
                data,
                "<f4",
                entry["count"] * 3,
                doc["bufferViews"][entry["bufferView"]]["byteOffset"],
            ).reshape(-1, 3)
            for entry in doc["accessors"][:2]
        ]
        side = np.abs(normals[:, 1]) < 0.1
        # At (1, 0) the two disjoint groups end on the same corner.
        crease = normals[side & np.isclose(points[:, 0], 1) & np.isclose(points[:, 1], 1)]
        assert np.any(crease[:, 2] < -0.12) and np.any(crease[:, 2] > 0.12)
        # At (0, 1) both sides of the polygon share a radial normal.
        smooth = normals[side & np.isclose(points[:, 2], -1)]
        assert len(smooth) and np.allclose(smooth, [0, 0, -1], atol=1e-5)
        assert np.allclose(np.linalg.norm(normals, axis=1), 1)
