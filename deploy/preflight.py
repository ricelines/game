"""Check that a world restored under a new release holds everything it held under the old.

Both reports come from restoring the same snapshot offline (amb-server run --steps 0
--report). New objects, values and fields are allowed; anything the old restore had
that the new one lacks or places differently stops the deploy.
"""

import json
import math
import sys


def close(a, b):
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return math.isclose(a, b, rel_tol=1e-9, abs_tol=1e-9)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(close(x, y) for x, y in zip(a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return all(key in b and close(value, b[key]) for key, value in a.items())
    return a == b


def main(old_path, new_path):
    old, new = (json.load(open(path)) for path in (old_path, new_path))
    lost, changed = [], []
    objects = {row["handle"]: row for row in new["objects"]}
    for row in old["objects"]:
        other = objects.get(row["handle"])
        if other is None:
            lost.append(f"object {row['handle']} is missing")
            continue
        # A migration may renumber models; what the object is must not change.
        fields = ("asset", "material", "position") if "asset" in row else ("model", "position")
        for field in fields:
            if not close(row.get(field), other.get(field)):
                lost.append(f"object {row['handle']} {field} {row.get(field)} -> {other.get(field)}")
        for name, value in row.get("values", {}).items():
            if name not in other.get("values", {}):
                lost.append(f"object {row['handle']} lost value {name}")
            elif not close(value, other["values"][name]):
                changed.append(f"object {row['handle']} {name} {value} -> {other['values'][name]}")
    scripts = {row["script"]: row for row in new.get("world_scripts", [])}
    for row in old.get("world_scripts", []):
        if row["script"] not in scripts or not close(row, scripts[row["script"]]):
            lost.append(f"world script {row['script']} state differs")
    if not close(old.get("timers"), new.get("timers")):
        lost.append(f"timers {old.get('timers')} -> {new.get('timers')}")
    print(
        json.dumps(
            {
                "objects": [len(old["objects"]), len(new["objects"])],
                "lost": len(lost),
                "changed_values": len(changed),
            }
        )
    )
    for line in lost[:20] + changed[:20]:
        print("  " + line)
    return 1 if lost or changed else 0


if __name__ == "__main__":
    raise SystemExit(main(*sys.argv[1:3]))
