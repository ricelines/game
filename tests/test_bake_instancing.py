"""Real geometry compilation reuse preserves artifacts and each part's CAD facts."""

import json
import shutil
import tomllib
from pathlib import Path

import numpy as np
import pytest
from build123d import Align, Axis, Box, Cylinder, Solid

from bake.config import load_config
from bake.gltf import _restore_normal_seams
from bake.pipeline import _geometry, _mesh, load_native
from bake.pool import BakePool

ROOT = Path(__file__).resolve().parents[1]
ARTIFACTS = ("collision.bin", "convex.bin", "mesh.bin", "lod0.glb", "lod1.glb", "lod2.glb")


@pytest.mark.parametrize(
    "shape", [Box(0.6, 0.5, 0.4), Cylinder(0.4, 0.8), Solid.make_cone(0.012, 0.021, 0.76)]
)
def test_cad_normals_winding_and_simplified_seams(shape):
    shape = shape.rotate(Axis.X, 23).translate((0.3, -0.7, 1.1))
    points, normals, indices = _mesh(shape, load_config())
    points, normals = np.asarray(points, dtype=np.float32), np.asarray(normals)
    tri = np.asarray(indices).reshape(-1, 3)
    faces = np.cross(points[tri[:, 1]] - points[tri[:, 0]], points[tri[:, 2]] - points[tri[:, 0]])
    faces /= np.linalg.norm(faces, axis=1)[:, None]
    assert np.allclose(np.linalg.norm(normals, axis=1), 1)
    assert np.min(np.sum(normals[tri] * faces[:, None, :], axis=2)) > 0.95
    # Reproduce the position welding used by meshoptimizer, including the cap rim.
    _, first, inverse = np.unique(points, axis=0, return_index=True, return_inverse=True)
    restored = _restore_normal_seams(points, normals, first[inverse[tri.ravel()]]).reshape(-1, 3)
    assert np.min(np.sum(normals[restored] * faces[:, None, :], axis=2)) > 0.95


def test_taper_preserves_ends_and_has_no_intermediate_rings():
    points, _, indices = _mesh(Solid.make_cone(0.012, 0.021, 0.76), load_config())
    assert {round(z, 6) for x, y, z in points} == {0, 0.76}
    assert len(indices) // 3 < 128
    for end, radius in [(0, 0.012), (0.76, 0.021)]:
        ring = [(x, y) for x, y, z in points if abs(z - end) < 1e-6]
        assert len(ring) >= 16 and all(np.isclose(np.hypot(x, y), radius) for x, y in ring)


def test_repeated_part_compile_matches_uncached_bytes_and_keeps_fresh_facts(tmp_path):
    config = tomllib.loads((ROOT / "config.toml").read_text())["bake"]
    native = load_native(ROOT / ".build/bake/libamb_bake_geometry.so")
    shape = Box(0.14, 0.12, 0.16, align=(Align.CENTER, Align.CENTER, Align.MIN))
    repeated = shape.translate((2, 0, 0)).translate((-2, 0, 0))
    compiled = {}
    first = _geometry(shape, tmp_path / "first", {"hash": "first"}, config, native, compiled)
    metadata = {"hash": "second", "default_material": "different.material", "part_name": "second"}
    reused = _geometry(repeated, tmp_path / "reused", metadata, config, native, compiled)
    assert len(compiled) == 1
    fresh = _geometry(repeated, tmp_path / "fresh", metadata, config, native, {})
    assert reused == fresh
    assert reused["hash"] == "second" and first["hash"] == "first"
    assert reused["geometry_hash"] == first["geometry_hash"]
    assert reused["volume"] == pytest.approx(0.14 * 0.12 * 0.16)
    for filename in ARTIFACTS:
        assert (tmp_path / "reused" / filename).read_bytes() == (
            tmp_path / "fresh" / filename
        ).read_bytes()

    different = Box(0.15, 0.12, 0.16, align=(Align.CENTER, Align.CENTER, Align.MIN))
    changed = _geometry(different, tmp_path / "changed", {}, config, native, compiled)
    assert len(compiled) == 2 and changed["volume"] != reused["volume"]
    assert changed["geometry_hash"] != reused["geometry_hash"]
    assert (tmp_path / "changed/mesh.bin").read_bytes() != (
        tmp_path / "reused/mesh.bin"
    ).read_bytes()
    # The native request changes when trusted exact capacity replaces its grid.
    exact = _geometry(
        shape, tmp_path / "exact", {}, config, native, compiled, {"capacity": 0, "cavity": None}
    )
    assert len(compiled) == 3 and exact["capacity_method"] == "standard_exact"


def test_part_local_extraction_preserves_cad_and_compiled_bytes(tmp_path):
    from build123d import Axis, Compound, Location, Shape

    config = tomllib.loads((ROOT / "config.toml").read_text())["bake"]
    native = load_native(ROOT / ".build/bake/libamb_bake_geometry.so")
    offset = (1.5, -2, 0.35)
    assembly = Compound(children=[Box(0.14, 0.12, 0.16).rotate(Axis.Z, 31).translate(offset)])
    part = list(assembly.solids())[0]
    inverse = tuple(-value for value in offset)
    copied = part.translate(inverse)
    local = Shape.cast(part.wrapped.Moved(Location(inverse).wrapped))
    reference = _geometry(copied, tmp_path / "copied", {}, config, native, {})
    current = _geometry(local, tmp_path / "local", {}, config, native, {})
    assert current == reference
    for filename in ARTIFACTS:
        assert (tmp_path / "copied" / filename).read_bytes() == (
            tmp_path / "local" / filename
        ).read_bytes()


def test_publication_reuses_actual_byte_validation_but_checks_each_manifest(tmp_path, monkeypatch):
    import bake.pool as supervisor

    config = tomllib.loads((ROOT / "config.toml").read_text())["bake"]
    native = load_native(ROOT / ".build/bake/libamb_bake_geometry.so")
    with BakePool(tmp_path / "assets", require_cgroup=False) as pool:
        first = pool.jobs_root / "first"
        measured = _geometry(Box(0.14, 0.12, 0.16), first, {"hash": "first"}, config, native, {})
        (first / "manifest.json").write_text(json.dumps(measured))
        second = pool.jobs_root / "second"
        shutil.copytree(first, second)
        measured["hash"] = "second"
        (second / "manifest.json").write_text(json.dumps(measured))
        original = supervisor.subprocess.run
        calls = []

        def run(*args, **kwargs):
            calls.append(args[0])
            return original(*args, **kwargs)

        monkeypatch.setattr(supervisor.subprocess, "run", run)
        validated = {}
        pool._validate(first, "first", validated)
        count = len(calls)
        assert count > 0
        pool._validate(second, "second", validated)
        assert len(calls) == count
        measured["lods"][0]["triangles"] += 1
        (second / "manifest.json").write_text(json.dumps(measured))
        with pytest.raises(ValueError, match="does not match"):
            pool._validate(second, "second", validated)
        assert len(calls) == count


def test_viewer_packs_hold_each_assembly_geometry_once(tmp_path):
    import gzip
    import struct

    from bake.pool import write_packs

    def asset(name, geometry, parts=None):
        directory = tmp_path / name
        directory.mkdir()
        manifest = {"geometry_hash": geometry * 64, "parts": parts or {}}
        (directory / "manifest.json").write_text(json.dumps(manifest))
        for lod in range(3):
            (directory / f"lod{lod}.glb").write_bytes(f"{name}:{lod}".encode())

    # Two parts share one geometry; the assembly's own geometry comes first.
    asset("wheel", "b")
    asset("spare", "b")
    asset("frame", "c")
    parts = {name: {"asset": name} for name in ("wheel", "spare", "frame")}
    asset("cart", "a", parts)
    write_packs(tmp_path, "cart")
    for lod in range(3):
        data = (tmp_path / "cart" / f"pack{lod}.bin").read_bytes()
        assert gzip.decompress((tmp_path / "cart" / f"pack{lod}.bin.gz").read_bytes()) == data
        assert data[:4] == b"AMBP"
        (count,) = struct.unpack_from("<I", data, 4)
        offset = 8 + count * 36
        entries = []
        for index in range(count):
            geometry = data[8 + index * 36 : 40 + index * 36].hex()
            (length,) = struct.unpack_from("<I", data, 40 + index * 36)
            entries.append((geometry[0], data[offset : offset + length].decode()))
            offset += length
        assert offset == len(data)
        assert entries == [("a", f"cart:{lod}"), ("b", f"wheel:{lod}"), ("c", f"frame:{lod}")]
    # A pack is written once: a later call leaves the published file alone.
    stamp = (tmp_path / "cart" / "pack0.bin").stat().st_mtime_ns
    write_packs(tmp_path, "cart")
    assert (tmp_path / "cart" / "pack0.bin").stat().st_mtime_ns == stamp
