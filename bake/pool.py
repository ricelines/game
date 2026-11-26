"""Queued service boundary around one warm, isolated CAD worker."""

from __future__ import annotations

import gzip
import hashlib
import json
import queue
import re
import selectors
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import uuid
from pathlib import Path

from bake.config import ROOT, load_config
from bake.parameters import asset_hash, resolve
from bake.sandbox import SandboxUnavailable, cgroup_probe


def write_packs(assets: Path, identity: str) -> None:
    """Pack an assembly's geometry for viewers: one file per level of detail.

    A pack holds the assembly's own geometry and its parts', each geometry once,
    so a viewer fetches one file where it would fetch one per part. Layout,
    little-endian: b"AMBP", u32 count, count x (32-byte geometry hash, u32 length),
    then the GLB bodies in that order. Packs are written once, beside a gzip copy.
    """
    root = assets / identity
    manifest = json.loads((root / "manifest.json").read_text())
    members = [root] + [
        assets / child for child in dict.fromkeys(p["asset"] for p in manifest["parts"].values())
    ]
    geometries = [
        (json.loads((member / "manifest.json").read_text())["geometry_hash"], member)
        for member in members
    ]
    for lod in range(3):
        target = root / f"pack{lod}.bin"
        if target.exists():
            continue
        bodies = {}
        for geometry, member in geometries:
            if geometry not in bodies:
                bodies[geometry] = (member / f"lod{lod}.glb").read_bytes()
        index = b"".join(
            bytes.fromhex(geometry) + struct.pack("<I", len(body))
            for geometry, body in bodies.items()
        )
        data = b"AMBP" + struct.pack("<I", len(bodies)) + index + b"".join(bodies.values())
        # The compressed copy lands first, so a present pack always has one.
        for path, content in (
            (target.with_name(target.name + ".gz"), gzip.compress(data, 6, mtime=0)),
            (target, data),
        ):
            with tempfile.NamedTemporaryFile(dir=root, delete=False) as temporary:
                temporary.write(content)
            staged = Path(temporary.name)
            staged.chmod(0o644)
            staged.replace(path)


def _readline(process, timeout):
    with selectors.DefaultSelector() as selector:
        selector.register(process.stdout, selectors.EVENT_READ)
        if not selector.select(timeout):
            raise SandboxUnavailable("Warm bake worker did not answer before deadline")
    line = process.stdout.readline()
    if not line:
        raise SandboxUnavailable("Warm bake worker exited unexpectedly; see worker stderr log")
    return json.loads(line)


class BakePool:
    """One warm worker and FIFO queue; strict cgroup enforcement is the default.

    require_cgroup=False explicitly selects the documented restricted-host test mode.
    It still enforces namespaces, Landlock, seccomp and address-space/CPU limits.
    """

    def __init__(
        self,
        assets: Path,
        *,
        config: dict | None = None,
        cgroup_root: Path | None = None,
        require_cgroup: bool = True,
    ):
        self.assets = assets.resolve()
        self.assets.mkdir(parents=True, exist_ok=True)
        self.config = config or load_config()
        runtime = json.loads((ROOT / ".cache/bake-runtime.json").read_text())
        self.sandbox = {"cgroup": cgroup_probe(cgroup_root), "restricted_host": not require_cgroup}
        if require_cgroup and not self.sandbox["cgroup"]["available"]:
            raise SandboxUnavailable(self.sandbox["cgroup"]["error"])
        self.jobs_root = ROOT / ".cache/bake-jobs" / uuid.uuid4().hex
        self.jobs_root.mkdir(parents=True)
        self._log = (self.jobs_root / "worker.log").open("w")
        self.native = ROOT / ".build/bake/amb_bake_native"
        native_library = ROOT / ".build/bake/libamb_bake_geometry.so"
        if not native_library.exists():
            raise SandboxUnavailable("Build bake/native first; native geometry library missing")
        command = [
            runtime["bwrap"],
            "--die-with-parent",
            "--new-session",
            "--unshare-all",
            "--clearenv",
        ]
        read_paths = []
        for directory in [
            Path("/nix/store"),
            Path("/lib"),
            Path("/lib64"),
            Path("/usr/lib"),
            Path(sys.base_prefix).resolve(),
            Path(sys.prefix),
        ]:
            if directory.exists() and str(directory) not in read_paths:
                command += ["--ro-bind", str(directory), str(directory)]
                read_paths.append(str(directory))
        command += [
            "--ro-bind",
            str(ROOT / "bake"),
            "/app/bake",
            "--ro-bind",
            str(ROOT / "amb"),
            "/app/amb",
            "--ro-bind",
            str(native_library.parent),
            "/native",
            "--bind",
            str(self.jobs_root),
            "/jobs",
            "--proc",
            "/proc",
            "--dev",
            "/dev",
            "--tmpfs",
            "/tmp",
            "--chdir",
            "/app",
        ]
        read_paths += ["/app", "/native"]
        use_cgroup = bool(self.sandbox["cgroup"]["available"])
        if use_cgroup:
            command += ["--bind", str(cgroup_root), "/cgroup"]
        environment = {
            "PATH": "/nonexistent",
            "HOME": "/tmp",
            "LANG": "C.UTF-8",
            "PYTHONPATH": (
                f"/app:{sys.prefix}/lib/"
                f"python{sys.version_info.major}.{sys.version_info.minor}/site-packages"
            ),
            "LD_LIBRARY_PATH": ":".join(runtime["library_paths"]),
            "OPENBLAS_NUM_THREADS": "1",
            "OMP_NUM_THREADS": "1",
            "PYTHONDONTWRITEBYTECODE": "1",
        }
        for name, value in environment.items():
            command += ["--setenv", name, value]
        command += [runtime["loader"], str(Path(sys.executable).resolve()), "-m", "bake.worker"]
        self._process = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self._log,
            text=True,
            env={},
        )
        self._process.stdin.write(
            json.dumps(
                {
                    "config": self.config,
                    "read_paths": read_paths,
                    "library_paths": runtime["library_paths"],
                    "cgroup": use_cgroup,
                }
            )
            + "\n"
        )
        self._process.stdin.flush()
        try:
            self.sandbox.update(_readline(self._process, 45))
        except BaseException:
            self._process.kill()
            self._process.wait()
            self._log.close()
            raise
        self._jobs = {}
        self._cache = {}
        self._queue = queue.Queue()
        self._thread = threading.Thread(target=self._serve, name="bake-supervisor", daemon=True)
        self._thread.start()

    def submit(self, source: str, params: dict | None = None) -> str:
        identity = uuid.uuid4().hex
        self._jobs[identity] = {"job": identity, "status": "queued"}
        self._queue.put({"job": identity, "source": source, "params": params or {}})
        return identity

    def status(self, identity: str) -> dict:
        return json.loads(json.dumps(self._jobs[identity]))

    def _regular(self, path):
        if not path.resolve().is_relative_to(path.parent.resolve()):
            raise ValueError("Asset file escapes its directory")
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("Asset artifacts must be regular files, not symlinks")
        maximum = min(self.config["BAKE_MB"] * 1024 * 1024, self.config["TRIS_MAX"] * 256)
        if info.st_size > maximum:
            raise ValueError("Asset artifact exceeds configured geometry/memory limit")
        return path

    def _asset_directory(self, directory):
        resolved = directory.resolve()
        bases = (self.jobs_root.resolve(), self.assets.resolve())
        if not any(resolved.is_relative_to(base) for base in bases):
            raise ValueError("Asset directory escapes permitted roots")
        for ancestor in (directory, *directory.parents):
            if ancestor.is_symlink():
                raise ValueError("Asset directories cannot contain symlinks")
            if ancestor in (self.jobs_root, self.assets):
                break

    def _validate_interiors(self, directory, interiors):
        # interior.bin (S8.4): b"AMBINT01", then per interior float32 min[3], cell edge,
        # uint32 size[3] and one bit per cell, in manifest order.
        path = directory / "interior.bin"
        if not interiors:
            if path.exists():
                raise ValueError("Unexpected interior file")
            return
        data = self._regular(path).read_bytes()
        if data[:8] != b"AMBINT01":
            raise ValueError("Invalid interior file")
        offset = 8
        for interior in interiors:
            if offset + 28 > len(data):
                raise ValueError("Truncated interior file")
            *_, edge = struct.unpack_from("<4f", data, offset)
            size = struct.unpack_from("<3I", data, offset + 16)
            if (
                not edge > 0
                or min(size) < 1
                or size[0] * size[1] * size[2] > self.config["INTERIOR_CELLS_MAX"]
            ):
                raise ValueError("Invalid interior grid")
            offset += 28 + (size[0] * size[1] * size[2] + 7) // 8
            if any(opening["radius"] <= 0 for opening in interior["openings"]):
                raise ValueError("Invalid interior opening")
        if offset != len(data):
            raise ValueError("Interior file does not match manifest")

    def _validate(self, directory, expected_hash, validated=None):
        self._asset_directory(directory)
        if validated is None:
            validated = {}
        manifest = json.loads(self._regular(directory / "manifest.json").read_text())
        if manifest["hash"] != expected_hash:
            raise ValueError("Asset identity mismatch")
        for lod in manifest["lods"]:
            if lod["file"] not in {"lod0.glb", "lod1.glb", "lod2.glb"}:
                raise ValueError("Unexpected LOD path")
            path = self._regular(directory / lod["file"])
            key = ("glb", hashlib.sha256(path.read_bytes()).digest())
            actual = validated.get(key)
            if actual is None:
                result = subprocess.run(
                    [str(self.native), "--validate-glb", str(path)],
                    check=True,
                    capture_output=True,
                    text=True,
                    timeout=self.config["BAKE_S"],
                )
                actual = validated[key] = json.loads(result.stdout)
            if (
                actual["triangles"] != lod["triangles"]
                or actual["triangles"] > self.config["TRIS_MAX"]
            ):
                raise ValueError("LOD geometry does not match declaration")
        self._validate_interiors(directory, manifest["interiors"])
        for role in ("static", "dynamic"):
            filename = manifest["collision"][role]
            if filename is not None:
                if filename not in {"collision.bin", "convex.bin"}:
                    raise ValueError("Unexpected collision path")
                path = self._regular(directory / filename)
                key = (role, hashlib.sha256(path.read_bytes()).digest())
                if key not in validated:
                    subprocess.run(
                        [str(self.native), "--inspect", str(path)],
                        check=True,
                        capture_output=True,
                        timeout=self.config["BAKE_S"],
                    )
                    validated[key] = True
        return manifest

    def _publish(self, request, result):
        job_directory = self.jobs_root / request["job"]
        directory = job_directory / "asset"
        self._asset_directory(directory)
        manifest = json.loads(self._regular(directory / "manifest.json").read_text())
        expected = asset_hash(request["source"], manifest["params"], self.config["BAKE_VERSION"])
        # Repeated parts can contain exactly the same compiled artifacts.
        # Validate bytes once in this publication, never trust an authored ID.
        validated = {}
        self._validate(directory, expected, validated)
        # Identical parts share the asset named after the first of them.
        names = {}
        for name in manifest["parts"]:
            if not re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]*", name):
                raise ValueError("Invalid child path")
            names[hashlib.sha256(f"{expected}\0part\0{name}".encode()).hexdigest()] = name
        for child_hash in dict.fromkeys(part["asset"] for part in manifest["parts"].values()):
            if child_hash not in names:
                raise ValueError("Invalid child identity")
            child_dir = directory / "parts" / names[child_hash]
            self._validate(child_dir, child_hash, validated)
            self._install(child_dir, child_hash, request["source"])
        shutil.rmtree(directory / "parts", ignore_errors=True)
        for filename in ("result.json", "job.log"):
            (directory / filename).unlink(missing_ok=True)
        self._install(directory, expected, request["source"])
        write_packs(self.assets, expected)
        shutil.rmtree(job_directory)
        return {
            "job": request["job"],
            "status": "done",
            "hash": expected,
            "measured": manifest,
            "cache_hit": False,
            "sandbox": self.sandbox,
        }

    def _install(self, directory, identity, source):
        target = self.assets / identity
        if target.exists():
            self._validate(target, identity)
            return
        pending = Path(tempfile.mkdtemp(prefix=".pending-", dir=self.assets))
        try:
            for filename in (
                "manifest.json",
                "lod0.glb",
                "lod1.glb",
                "lod2.glb",
                "collision.bin",
                "convex.bin",
                "mesh.bin",
                "interior.bin",
            ):
                path = directory / filename
                if path.exists():
                    self._regular(path)
                    shutil.copyfile(path, pending / filename)
            (pending / "source.py").write_text(source)
            pending.rename(target)
        finally:
            shutil.rmtree(pending, ignore_errors=True)

    def _serve(self):
        while (request := self._queue.get()) is not None:
            identity = request["job"]
            try:
                key = asset_hash(request["source"], request["params"], self.config["BAKE_VERSION"])
                if key not in self._cache:
                    try:
                        resolved, _ = resolve(request["source"], request["params"])
                    except (ValueError, TypeError, SyntaxError):
                        pass  # Computed declarations are evaluated only inside the job.
                    else:
                        candidate = asset_hash(
                            request["source"], resolved, self.config["BAKE_VERSION"]
                        )
                        if (self.assets / candidate).exists():
                            manifest = self._validate(self.assets / candidate, candidate)
                            write_packs(self.assets, candidate)
                            self._cache[key] = {
                                "status": "done",
                                "hash": candidate,
                                "measured": manifest,
                                "sandbox": self.sandbox,
                            }
                if key in self._cache:
                    cached = self._cache[key]
                    self._jobs[identity] = {
                        **cached,
                        "job": identity,
                        "cache_hit": True,
                    }
                    continue
                self._jobs[identity] = {"job": identity, "status": "baking"}
                self._process.stdin.write(json.dumps(request, allow_nan=False) + "\n")
                self._process.stdin.flush()
                result = _readline(self._process, self.config["BAKE_S"] + 5)
                if result["status"] == "done":
                    result = self._publish(request, result)
                    self._cache[key] = result
                self._jobs[identity] = result
            except Exception as error:
                self._jobs[identity] = {
                    "job": identity,
                    "status": "failed",
                    "errors": [
                        {"stage": "supervisor", "message": f"{type(error).__name__}: {error}"}
                    ],
                }

    def close(self):
        self._queue.put(None)
        self._thread.join(timeout=self.config["BAKE_S"] + 10)
        self._process.stdin.close()
        try:
            self._process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self._process.kill()
            self._process.wait()
        self._log.close()
        shutil.rmtree(self.jobs_root, ignore_errors=True)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
