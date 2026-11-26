"""Small embedded-buffer glTF writer for already measured triangle geometry."""

import json
import struct
from pathlib import Path

import numpy as np


def smooth_group_normals(vertices, surface_normals, indices, groups):
    """Blend CAD normals only at coincident vertices in the same authored face group."""
    points = np.asarray(vertices, dtype=np.float32)
    normals = np.asarray(surface_normals, dtype=np.float64).copy()
    labels = np.asarray(groups)
    selected = np.flatnonzero(labels)
    if not len(selected):
        return normals
    # A corner's angle weights its CAD normal independently of how the face
    # was triangulated. Unshared vertices retain the analytic CAD normal.
    triangles = np.asarray(indices).reshape(-1, 3)
    coords = points[triangles].astype(np.float64)
    weights = np.zeros(len(points))
    for i in range(3):
        a = coords[:, (i + 1) % 3] - coords[:, i]
        b = coords[:, (i + 2) % 3] - coords[:, i]
        angle = np.arctan2(np.linalg.norm(np.cross(a, b), axis=1), np.einsum("ij,ij->i", a, b))
        np.add.at(weights, triangles[:, i], angle)
    keys = np.column_stack((labels[selected], points[selected]))
    _, inverse, counts = np.unique(keys, axis=0, return_inverse=True, return_counts=True)
    sums = np.zeros((len(counts), 3))
    np.add.at(sums, inverse, weights[selected, None] * normals[selected])
    lengths = np.linalg.norm(sums, axis=1)
    shared = (counts[inverse] > 1) & (lengths[inverse] > 1e-12)
    normals[selected[shared]] = sums[inverse[shared]] / lengths[inverse[shared], None]
    return normals


def _restore_normal_seams(positions, normals, indices):
    # Simplification welded coincident positions. At a crease the original CAD
    # faces have different normals. Pick the side facing each resulting triangle.
    triangles = indices.reshape(-1, 3)
    faces = np.cross(
        positions[triangles[:, 1]] - positions[triangles[:, 0]],
        positions[triangles[:, 2]] - positions[triangles[:, 0]],
    )
    _, groups, counts = np.unique(positions, axis=0, return_inverse=True, return_counts=True)
    order = np.argsort(groups, kind="stable")
    starts = counts.cumsum() - counts
    corner_groups = groups[indices]
    chosen = indices.copy()
    score = np.einsum("ij,ij->i", normals[indices], np.repeat(faces, 3, axis=0))
    corners = np.flatnonzero(counts[corner_groups] > 1)
    for offset in range(int(counts.max())):
        corners = corners[counts[corner_groups[corners]] > offset]
        if not len(corners):
            break
        candidates = order[starts[corner_groups[corners]] + offset]
        dots = np.einsum("ij,ij->i", normals[candidates], faces[corners // 3])
        better = dots > score[corners]
        chosen[corners[better]] = candidates[better]
        score[corners[better]] = dots[better]
    return chosen


def write_glb(
    path: Path, vertices: list, surface_normals: list, indices: list, *, welded: bool = False
) -> int:
    if not indices:
        document = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": []}]}
        binary = b""
    else:
        raw = np.asarray(vertices, dtype=np.float32)
        normals = np.asarray(surface_normals, dtype=np.float32)
        corners = np.asarray(indices, dtype=np.uint32)
        if welded:
            corners = _restore_normal_seams(raw, normals, corners)
        used, compact = np.unique(corners, return_inverse=True)
        points = raw[used][:, [0, 2, 1]].copy()
        normals = normals[used][:, [0, 2, 1]].copy()
        points[:, 2] *= -1
        normals[:, 2] *= -1
        position_bytes = points.astype("<f4").tobytes()
        normal_bytes = normals.astype("<f4").tobytes()
        index_bytes = compact.astype("<u4").tobytes()
        binary = position_bytes + normal_bytes + index_bytes
        document = {
            "asset": {"version": "2.0", "generator": "Ambergris bake"},
            "scene": 0,
            "scenes": [{"nodes": [0]}],
            "nodes": [{"name": "geometry", "mesh": 0}],
            "meshes": [
                {
                    "primitives": [
                        {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0}
                    ]
                }
            ],
            "materials": [
                {
                    "name": "surface",
                    "pbrMetallicRoughness": {
                        "baseColorFactor": [1, 1, 1, 1],
                        "metallicFactor": 0,
                        "roughnessFactor": 0.65,
                    },
                }
            ],
            "buffers": [{"byteLength": len(binary)}],
            "bufferViews": [
                {"buffer": 0, "byteOffset": 0, "byteLength": len(position_bytes), "target": 34962},
                {
                    "buffer": 0,
                    "byteOffset": len(position_bytes),
                    "byteLength": len(normal_bytes),
                    "target": 34962,
                },
                {
                    "buffer": 0,
                    "byteOffset": len(position_bytes) + len(normal_bytes),
                    "byteLength": len(index_bytes),
                    "target": 34963,
                },
            ],
            "accessors": [
                {
                    "bufferView": 0,
                    "componentType": 5126,
                    "count": len(points),
                    "type": "VEC3",
                    "min": points.min(axis=0).tolist(),
                    "max": points.max(axis=0).tolist(),
                },
                {"bufferView": 1, "componentType": 5126, "count": len(points), "type": "VEC3"},
                {"bufferView": 2, "componentType": 5125, "count": len(compact), "type": "SCALAR"},
            ],
        }
    encoded = json.dumps(document, separators=(",", ":"), allow_nan=False).encode()
    encoded += b" " * (-len(encoded) % 4)
    chunks = struct.pack("<I4s", len(encoded), b"JSON") + encoded
    if binary:
        chunks += struct.pack("<I4s", len(binary), b"BIN\0") + binary
    path.write_bytes(struct.pack("<4sII", b"glTF", 2, 12 + len(chunks)) + chunks)
    return len(indices) // 3
