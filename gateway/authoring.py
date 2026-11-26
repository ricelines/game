"""External sandboxed CAD jobs; completed registrations enter the world input lane."""

import asyncio
import hashlib
import json
import math
import os
import re
import struct
import subprocess
import uuid
from io import BytesIO
from pathlib import Path

from PIL import Image

from bake.config import ROOT, load_config
from bake.parameters import canonical_params, resolve

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def model_id(value):
    if not isinstance(value, str) or not re.fullmatch(r"m:[1-9][0-9]*", value):
        raise ValueError("model must be a full m:N identifier")
    return value


class RegistrationError(RuntimeError):
    def __init__(self, reply):
        self.record_id = reply.get("record_id")
        super().__init__(str(reply.get("errors", reply.get("problem", reply.get("error", reply)))))


def png_size(image: bytes) -> tuple[int, int]:
    """The width and height a whole PNG declares, or ValueError for anything else."""
    if not image.startswith(PNG_SIGNATURE) or image[12:16] != b"IHDR":
        raise ValueError("image must be a PNG")
    if not image.endswith(b"IEND\xaeB`\x82"):
        raise ValueError("PNG is truncated")
    return struct.unpack(">II", image[16:24])


# Viewers fetch an image from small to large: albedo-256.ktx2, albedo-1024.ktx2,
# then albedo.ktx2 at full size. albedo.png stays the published original.
TEXTURE_LEVELS = ((256, "albedo-256.ktx2"), (1024, "albedo-1024.ktx2"), (0, "albedo.ktx2"))


def _power_of_two(length: int) -> int:
    return 1 << max(0, round(math.log2(length)))


def write_texture_ladder(png: Path, quality: int) -> None:
    """Write beside a published PNG the GPU-ready copies viewers fetch, each once.

    Each copy is Basis ETC1S with its mipmaps, which a viewer transcodes to a format
    its GPU samples compressed. Compressed mipmaps need power-of-two sides. The data
    stays sRGB but is labelled linear: viewers convert sRGB in their shaders, and
    Godot transcodes only Basis data labelled linear to a compressed format.
    """
    directory = png.parent
    missing = [(side, name) for side, name in TEXTURE_LEVELS if not (directory / name).exists()]
    if not missing:
        return
    with Image.open(BytesIO(png.read_bytes())) as source:
        source.load()
        alpha = source.mode in ("RGBA", "LA", "PA") or "transparency" in source.info
        picture = source.convert("RGBA" if alpha else "RGB")
    encoder = json.loads((ROOT / ".cache/bake-runtime.json").read_text())["ktx"]
    for side, name in missing:
        level = picture.copy()
        if side and max(level.size) > side:
            level.thumbnail((side, side), Image.Resampling.LANCZOS)
        size = tuple(_power_of_two(length) for length in level.size)
        if size != level.size:
            level = level.resize(size, Image.Resampling.LANCZOS)
        token = uuid.uuid4().hex
        flat = directory / f".{name}.{token}.png"
        partial = directory / f".{name}.{token}.ktx2"
        try:
            level.save(flat, "PNG")
            subprocess.run(
                [
                    encoder,
                    "create",
                    "--format",
                    "R8G8B8A8_UNORM" if alpha else "R8G8B8_UNORM",
                    "--assign-tf",
                    "linear",
                    "--encode",
                    "basis-lz",
                    "--qlevel",
                    str(quality),
                    "--generate-mipmap",
                    str(flat),
                    str(partial),
                ],
                check=True,
                capture_output=True,
            )
            os.replace(partial, directory / name)
        finally:
            flat.unlink(missing_ok=True)
            partial.unlink(missing_ok=True)


class Authoring:
    def __init__(self, pool=None, unavailable="Bake service not configured", assets=None):
        self.pool = pool
        self.unavailable = unavailable
        self.assets = Path(assets) if assets else None
        self.limits = load_config()
        self.jobs = {}
        self.tasks = set()

    @property
    def image_max_bytes(self) -> int:
        return self.limits["IMAGE_MAX_BYTES"]

    async def publish_image(self, image: bytes) -> dict:
        """Publish an image beside geometry under its own content hash."""
        if self.assets is None:
            raise ValueError("Image publishing is not configured")
        if len(image) > self.image_max_bytes:
            raise ValueError(f"image exceeds {self.image_max_bytes} bytes")
        width, height = png_size(image)
        limit = self.limits["IMAGE_MAX_PX"]
        if not (0 < width <= limit and 0 < height <= limit):
            raise ValueError(f"image sides must be 1 to {limit} pixels")
        identity = hashlib.sha256(image).hexdigest()

        def write():
            target = self.assets / identity / "albedo.png"
            if target.exists():
                return
            target.parent.mkdir(parents=True, exist_ok=True)
            partial = target.with_name(f".albedo.{uuid.uuid4().hex}.png")
            partial.write_bytes(image)
            # The viewers' copies land first, so a published image always has them.
            source = target.with_name("source.png")
            os.replace(partial, source)
            write_texture_ladder(source, self.limits["IMAGE_BASIS_QUALITY"])
            os.replace(source, target)

        await asyncio.to_thread(write)
        return {"ok": True, "image": identity, "width": width, "height": height}

    def _start(self, session, operation, source, work):
        identity = uuid.uuid4().hex
        job = {"job": identity, "operation": operation, "status": "queued"}
        self.jobs[identity] = {
            "owner": (session.key, session.token),
            "public": job,
            "source_hash": hashlib.sha256(source.encode()).hexdigest(),
        }
        task = asyncio.create_task(self._run(session, work, job))
        self.tasks.add(task)
        task.add_done_callback(self.tasks.discard)
        return {"job": identity}

    async def _run(self, session, work, job):
        try:
            if self.pool is None:
                raise RuntimeError(self.unavailable)
            await work(job)
        except Exception as error:
            job["errors"] = [str(error)]
            entry = self.jobs[job["job"]]
            receipt = getattr(error, "record_id", None) or entry.get("record_id")
            if receipt:
                job.update({"status": "failed", "record_id": receipt})
                return
            job["status"] = "registering"
            try:
                async with session.mutations:
                    recorded = await session.request(
                        "authoring_failed",
                        job=job["job"],
                        operation=job["operation"],
                        source_hash=entry["source_hash"],
                        errors=job["errors"],
                    )
                if recorded.get("ok") and recorded.get("record_id"):
                    job["record_id"] = recorded["record_id"]
                else:
                    job["record_error"] = recorded
            except Exception as publication_error:
                job["record_error"] = str(publication_error)
            finally:
                job["status"] = "failed"

    async def _bake(self, source, params, job):
        job["status"] = "baking"
        identity = self.pool.submit(source, params)
        while True:
            result = self.pool.status(identity)
            if result["status"] == "done":
                return result
            if result["status"] == "failed":
                raise RuntimeError(str(result.get("errors", result.get("error", result))))
            job["status"] = result["status"]
            await asyncio.sleep(0.025)

    async def _register(self, session, kind, result, tracking, **fields):
        manifest = result["measured"]
        entry = self.jobs[tracking["job"]]
        entry.pop("record_id", None)
        tracking.pop("record_id", None)
        reply = await session.request(
            kind,
            asset=result["hash"],
            canonical_params=canonical_params(manifest["params"]),
            manifest=manifest,
            **fields,
        )
        if reply.get("record_id"):
            entry["record_id"] = tracking["record_id"] = reply["record_id"]
        if not reply.get("ok"):
            raise RegistrationError(reply)
        return reply

    async def _definition(self, session, identity):
        result = await session.request("inspect", target=model_id(identity))
        if not result.get("ok"):
            raise ValueError(str(result.get("errors", result.get("error", result))))
        source = result.get("source")
        if not isinstance(source, str):
            raise ValueError("Current verified model source is unavailable")
        if hashlib.sha256(source.encode()).hexdigest() != result.get("source_hash"):
            raise ValueError("Inspected source does not match the current model source hash")
        return result

    async def submit_model(self, session, request):
        if not isinstance(request.get("source"), str):
            raise ValueError("source must be Python text")
        if not isinstance(request.get("text"), dict) or not isinstance(
            request["text"].get("name"), str
        ):
            raise ValueError("text.name is required")
        if not isinstance(request.get("params", {}), dict):
            raise ValueError("params must be an object")

        async def work(job):
            result = await self._bake(request["source"], request.get("params", {}), job)
            job["status"] = "registering"
            async with session.mutations:
                reply = await self._register(
                    session,
                    "register_model",
                    result,
                    job,
                    job=job["job"],
                    text=request["text"],
                    material=request.get("material", result["measured"].get("default_material")),
                )
            job.update(
                {
                    "status": "done",
                    "model": reply["model"],
                    "hash": result["hash"],
                    "measured": reply.get("measured", result["measured"]),
                    "sandbox": result.get("sandbox", {}),
                }
            )

        return self._start(session, "model", request["source"], work)

    async def submit_variant(self, session, request):
        identity = model_id(request.get("model"))
        if not isinstance(request.get("params"), dict):
            raise ValueError("params must be an object")
        definition = await self._definition(session, identity)

        async def work(job):
            result = await self._bake(definition["source"], request["params"], job)
            job["status"] = "registering"
            async with session.mutations:
                reply = await self._register(
                    session,
                    "register_variant",
                    result,
                    job,
                    model=identity,
                )
            job.update(
                {
                    **reply,
                    "status": "done",
                    "hash": result["hash"],
                    "measured": reply.get("measured", result["measured"]),
                    "sandbox": result.get("sandbox", {}),
                }
            )

        return self._start(session, "variant", definition["source"], work)

    async def edit_model(self, session, request):
        identity = model_id(request.get("model"))
        source = request.get("source")
        if not isinstance(source, str):
            raise ValueError("source must be Python text")
        definition = await self._definition(session, identity)

        async def work(job):
            # Use the bake subsystem's literal PARAMS resolver: block0 adopts the new
            # defaults; explicit current blocks preserve values and gain new defaults.
            _defaults, schema = resolve(source, {})
            supplied = [
                {},
                *(
                    {
                        key: value
                        for key, value in json.loads(row["canonical_params"]).items()
                        if key in schema
                    }
                    for row in definition["variants"]
                ),
            ]
            parameters = list(
                dict.fromkeys(canonical_params(resolve(source, row)[0]) for row in supplied)
            )
            results = []
            for canonical in parameters:
                job["progress"] = {"completed": len(results), "total": len(parameters)}
                results.append(await self._bake(source, json.loads(canonical), job))
            # Every required CAD execution succeeds before staging a proposal.
            job["status"] = "registering"
            async with session.mutations:
                initial = await self._register(
                    session,
                    "register_model",
                    results[0],
                    job,
                    job=job["job"],
                    text=definition["says"],
                    material=definition["material"],
                    variants=[
                        {
                            "asset": result["hash"],
                            "canonical_params": canonical_params(result["measured"]["params"]),
                            "manifest": result["measured"],
                        }
                        for result in results[1:]
                    ],
                )
                proposal = initial["model"]
            job.update(
                {
                    "status": "done",
                    "effect": "proposal_ready",
                    "model": identity,
                    "proposal": proposal,
                    "hash": results[0]["hash"],
                    "variants": initial["variants"],
                    "progress": {"completed": len(results), "total": len(results)},
                }
            )

        return self._start(session, "edit_model", source, work)

    async def submit_script(self, session, request):
        if not isinstance(request.get("source"), str):
            raise ValueError("source must be Luau text")
        async with session.mutations:
            return await session.request("register_script", source=request["source"])

    def status(self, session, identity):
        row = self.jobs.get(identity)
        if row is None or row["owner"] != (session.key, session.token):
            raise KeyError(identity)
        return dict(row["public"])

    async def close(self):
        await asyncio.gather(*list(self.tasks), return_exceptions=True)
        if self.pool:
            await asyncio.to_thread(self.pool.close)
