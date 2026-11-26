"""Exercise actual Godot HTTP import with a delayed real baked pack."""

import argparse
import http.server
import json
import subprocess
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("asset", type=Path)
    parser.add_argument("--peer", type=Path)
    options = parser.parse_args()
    store = ROOT / "assets"
    asset = options.asset.resolve()
    assert asset.is_relative_to(store)
    manifest = json.loads((asset / "manifest.json").read_text())
    # Geometry is served from each asset's assembly pack; descriptions come from the test.
    packs = {manifest.get("parent_asset", asset.name)}
    texture = manifest.get("bindings", {}).get("surface", {}).get("albedo")
    if options.peer:
        peer = options.peer.resolve()
        assert peer.is_relative_to(store)
        packs.add(json.loads((peer / "manifest.json").read_text()).get("parent_asset", peer.name))
    served = {name: store / name for name in packs | ({texture} if texture else set())}
    requests = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            name = self.path.rsplit("/", 1)[-1]
            identity = self.path.split("/")[1]
            if identity not in served or name not in {
                "pack0.bin",
                "pack1.bin",
                "pack2.bin",
                "albedo-256.ktx2",
                "albedo-1024.ktx2",
                "albedo.ktx2",
            }:
                self.send_error(404)
                return
            # The render proxy must persist until the delayed pack is imported.
            time.sleep(1)
            body = (served[identity] / name).read_bytes()
            requests.append({"asset": identity, "file": name, "bytes": len(body)})
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_arguments):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    try:
        result = subprocess.run(
            [
                str(ROOT / ".tools/bin/godot"),
                "--headless",
                "--path",
                str(ROOT / "client"),
                "--script",
                "res://tests/proxy_test.gd",
                "--",
                f"http://127.0.0.1:{server.server_port}",
                str(store),
                asset.name,
                *([peer.name] if options.peer else []),
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
        print(result.stdout)
        print(result.stderr)
        print(json.dumps({"actual_http_requests": requests}))
        fetched = [(row["asset"], row["file"]) for row in requests]
        if result.returncode == 0:
            assert len(fetched) == len(set(fetched)), "each pack and texture is fetched once"
            assert sum(file == "pack2.bin" for _, file in fetched) == len(packs)
        if texture and result.returncode == 0:
            # The phone-limited test client stops at the copy that covers 512 pixels.
            images = [file for identity, file in fetched if identity == texture]
            assert images == ["albedo-256.ktx2", "albedo-1024.ktx2"], images
        raise SystemExit(result.returncode)
    finally:
        server.shutdown()
        thread.join()
        server.server_close()


if __name__ == "__main__":
    main()
