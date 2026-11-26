"""Publish Godot's threaded and single-threaded web exports behind one entry page.

The page points at immutable engine and game files and chooses an engine at load."""

import gzip
import hashlib
import json
import re
from pathlib import Path
from tempfile import NamedTemporaryFile

EXPORT = Path(".cache/client/export")
DIST = Path("client/dist")


def put(path, data):
    if path.exists() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        temp.write(data)
    staged = Path(temp.name)
    staged.chmod(0o644)
    staged.replace(path)


def publish(files):
    # Godot resolves JS worklets and the WASM relative to the same executable.
    # Keep that engine family together, independently of game-pack changes.
    digest = hashlib.sha256()
    for name, data in sorted(files.items()):
        digest.update(name.encode() + b"\0" + hashlib.sha256(data).digest())
    directory = Path("build") / digest.hexdigest()
    for name, data in files.items():
        target = DIST / directory / name
        put(target, data)
        compressed = target.with_suffix(target.suffix + ".gz")
        if not compressed.exists():
            put(compressed, gzip.compress(data, compresslevel=6, mtime=0))
    return directory


def replace_once(text, old, new):
    # The page is Godot's own template; fail the build if a release moves what we adapt.
    if text.count(old) != 1:
        raise SystemExit(f"Godot's web page changed: expected one {old!r}")
    return text.replace(old, new)


def engine_config(export):
    """Publish one exported engine and return its page configuration."""
    engine = publish(
        {p.name: p.read_bytes() for p in export.iterdir() if p.suffix in {".js", ".wasm"}}
    )
    pack = publish({"index.pck": (export / "index.pck").read_bytes()}) / "index.pck"
    config_line = (export / "index.html").read_text().split("const GODOT_CONFIG = ")[1]
    config = json.loads(config_line.split(";\n", 1)[0])
    config["executable"] = str(engine / "index")
    config["mainPack"] = str(pack)
    config["fileSizes"] = {
        str(pack if name == "index.pck" else engine / name): size
        for name, size in config["fileSizes"].items()
    }
    return config


def main():
    # The page asks for the threaded engine's shared memory before downloading it.
    loader = (EXPORT / "threads" / "index.js").read_text()
    memory = re.findall(r"maximum:(\d+),shared:true", loader)
    if len(memory) != 1:
        raise SystemExit("Godot's threaded loader changed: expected one shared memory")
    engines = {
        "threads": {"config": engine_config(EXPORT / "threads"), "memory_pages": int(memory[0])},
        "single": {"config": engine_config(EXPORT / "single")},
    }
    for image in (EXPORT / "threads").glob("*.png"):
        put(DIST / image.name, image.read_bytes())
    bundles = [path for engine in engines.values() for path in engine["config"]["fileSizes"]]
    worker = (
        Path("client/bundle-cache.js").read_text().replace("AMBERGRIS_BUNDLES", json.dumps(bundles))
    )
    put(DIST / "bundle-cache.js", worker.encode())

    html = (EXPORT / "threads" / "index.html").read_text()
    html = replace_once(html, '<script src="index.js"></script>', "")
    html = replace_once(
        html,
        '<script src="web-recovery.js"></script>',
        "<script>" + Path("client/web-recovery.js").read_text() + "</script>",
    )
    prefix, config_text = html.split("const GODOT_CONFIG = ")
    tail = config_text.split(";\n", 1)[1]
    # The page script runs once the chosen engine's loader has arrived.
    tail = replace_once(
        tail,
        "const GODOT_THREADS_ENABLED = true;\nconst engine = new Engine(GODOT_CONFIG);\n",
        "chooseEngine(AMBERGRIS_ENGINES).then((chosen) => {\n"
        "const GODOT_CONFIG = chosen.config;\n"
        "const GODOT_THREADS_ENABLED = chosen.threads;\n"
        "const engine = new Engine(GODOT_CONFIG);\n",
    )
    tail = replace_once(tail, "}());\n\t\t</script>", "}());\n});\n\t\t</script>")
    tail = replace_once(
        tail, "engine.startGame({", "startCachedGame(engine, GODOT_THREADS_ENABLED, {"
    )
    # Publish the entry last so both new and already-open pages can load their files.
    put(
        DIST / "index.html",
        (prefix + "const AMBERGRIS_ENGINES = " + json.dumps(engines) + ";\n" + tail).encode(),
    )


if __name__ == "__main__":
    main()
