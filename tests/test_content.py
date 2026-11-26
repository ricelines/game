"""Checks over the authored package and real bake/validator artifacts."""

import asyncio
import io
import json
import math
import re
import runpy
import socket
import subprocess
import sys
import tomllib
from types import SimpleNamespace

import pytest
import zstandard
from game_config import refusals

from content.prepare import ROOT, prepare, publish_textures, registry, select, validate_symbols


@pytest.fixture(scope="module")
def authored():
    return json.loads((ROOT / "content/start.json").read_text())


def test_every_start_has_closed_references_and_private_connection_modes(authored):
    for mode in ("seeded", "forage"):
        plan = select(authored, mode)
        validate_symbols(plan)
        assert plan["newcomer"]["body_model"] == "body"
        assert len(plan["profiles"]) == 8
        assert next(p for p in plan["profiles"] if p["id"] == 8)["modes"] == [
            "watch",
            "debug",
        ]
        assert all("key" not in p and "key_file" in p for p in plan["profiles"])
        assert not any(o["model"] == "fish" for o in plan["objects"])
        assert not any(row["key"] == "fish" for row in plan["scripts"])
        assert sum(o["model"] == "school" for o in plan["objects"]) == (mode == "seeded")


def test_registry_preserves_sources_dimensions_and_shared_pairs():
    data = registry(ROOT / "content/registry")
    terms = {t["name"]: t for t in data["terms"]}
    by_id = {t["id"]: t for t in data["terms"]}
    assert len(terms) == len(data["terms"])
    # Mass is conserved state whose default is measured (S1.3).
    assert terms["base.mass"]["source"] == "state" and terms["base.mass"]["conserved"]
    assert terms["base.mass"]["measurement"] == "mass"
    assert terms["base.liquid"]["conserved"]
    assert terms["base.liquid"]["combine"] == "none"
    assert terms["base.charge"]["dimensions"] == [2, 1, -2, 0, 0, 0, 0, 0]
    demand = terms["base.power_demand"]
    supply = by_id[demand["paired"]]
    assert supply["name"] == "base.power_supply" and supply["paired"] == demand["id"]
    assert by_id[data["mechanical"]["physics"]["transmission"]]["source"] == "intrinsic"
    for row in data["materials"]:
        values = {v["term"]: v["value"]["value"] for v in row["values"]}
        assert values[terms["base.density"]["id"]] > 0
        assert values[terms["base.embodied_energy"]["id"]] > 0


def test_school_uses_declared_parts_with_one_script(authored):
    plan = select(authored, "seeded")
    model = next(row for row in plan["models"] if row["key"] == "school")
    assert model["file"] == "models/jq_marine.py" and model["script"] == "school"
    assert not any(
        row.get("holder") == {"script": "school", "on": "cafe.school"} for row in plan["grants"]
    )
    assert not any(row["term"] == "aq.school" for row in plan["relations"])
    assert all(g["expires_s"] > 0 for g in plan["grants"])


def test_root_owned_and_starting_body_grants_have_real_scopes(authored):
    for mode in ("seeded", "forage"):
        plan = select(authored, mode)
        validate_symbols(plan)
        assert plan["groups"] == [{"id": 1, "controller": 0, "name": "architects", "members": [1]}]
        assert plan["land"]["way_group"] == 1
        assert {lot["owner"] for lot in plan["land"]["lots"]} == (
            {0, 2} if mode == "seeded" else {0}
        )
        sandbox_lots = [lot for lot in plan["land"]["lots"] if lot["owner"] == 0]
        assert len(sandbox_lots) == 2
        assert all(lot["preset"] == ["build", "enter", "run_scripts"] for lot in sandbox_lots)
        sandbox_grants = [
            row for row in plan["grants"] if row["holder"] == {"script": "sandbox", "on": "world"}
        ]
        assert sorted(row["scope"]["plot_at"] for row in sandbox_grants) == sorted(
            lot["at"] for lot in sandbox_lots
        )
        assert all(row["issuer"] == 0 and row["rights"] == ["return"] for row in sandbox_grants)
        assert not any("caller" in row or "owned_on_plot" in row["scope"] for row in plan["grants"])
        newcomer = plan["newcomer"]["body_installs"]
        for profile in plan["profiles"]:
            if "body" not in profile:
                continue
            normalized = json.loads(json.dumps(profile["body_installs"]))
            for group in normalized:
                for choice in group:
                    scope = choice["scope"]
                    if "avatar" in scope:
                        scope["avatar"] = "$body"
                    if "owned" in scope:
                        scope["owned"] = "$player"
            assert normalized == newcomer
            choices = [choice for group in profile["body_installs"] for choice in group]
            owner_scope = {"owned": f"p:{profile['id']}"}
            assert {row["slot"] for row in choices if row["scope"] == owner_scope} == {
                "use",
                "take",
                "move",
            }
            assert {
                row["slot"] for row in choices if row["scope"] == {"avatar": profile["body"]}
            } == {"animate", "camera"}
            assert all(row["rights"] == [row["slot"]] and row["expires_s"] > 0 for row in choices)
            build = [
                r
                for r in plan["grants"]
                if isinstance(r["holder"], dict)
                and r["holder"]["on"] == profile["body"]
                and r["rights"] == ["build"]
            ]
            own_plots = [row["at"] for row in plan["land"]["lots"] if row["owner"] == profile["id"]]
            assert sorted(row["scope"]["plot_at"] for row in build) == sorted(own_plots)
            assert all(row["holder"]["script"] == "body" for row in build)


def test_root_architect_allowance_and_balance_holders(authored):
    plan = select(authored, "seeded")
    allowance = next(r for r in plan["grants"] if r["holder"] == "p:1")
    assert allowance["issuer"] == 0 and allowance["scope"] == {"account": "p:0"}
    assert allowance["cap"] == 1000000 and allowance["period_s"] == 604800
    plan["balances"].append({"holder": "public.circuit", "amount": 100})
    plan["balances"].append({"holder": "group:1", "amount": 25})
    validate_symbols(plan)
    plan["balances"].append({"holder": "group:999", "amount": 25})
    with pytest.raises(ValueError, match="Unknown group"):
        validate_symbols(plan)


@pytest.fixture(scope="module")
def baked_plan():
    # These are actual sandboxed CAD completions; an existing asset only skips
    # author execution after its GLB/Jolt/source/hash validation passes again.
    return prepare(
        ROOT / "content/start.json",
        ROOT / "assets",
        mode="seeded",
        stakes=True,
        restricted=True,
    )


def test_preparation_cli_probes_configured_cgroup_before_any_bake(tmp_path):
    output = tmp_path / "plan.json"
    result = subprocess.run(
        [
            sys.executable,
            "-m",
            "content.prepare",
            "--cgroup-root",
            str(tmp_path / "not-delegated"),
            "--workers",
            "1",
            "--output",
            str(output),
        ],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode != 0
    assert "errno=2" in result.stderr
    assert "No delegated cgroup directory configured" not in result.stderr
    assert not output.exists()


def test_actual_plan_artifacts_and_measured_water(baked_plan):
    assert baked_plan["sandbox"]["restricted_host"] is True
    models = {m["key"]: m for m in baked_plan["models"]}
    objects = {o["key"]: o for o in baked_plan["objects"]}
    for row in models.values():
        directory = ROOT / "assets" / row["asset"]
        manifest = json.loads((directory / "manifest.json").read_text())
        assert manifest["hash"] == row["asset"]
        assert (directory / "lod0.glb").read_bytes()[:4] == b"glTF"
        assert (directory / "collision.bin").stat().st_size > 0
        assert row["canonical_params"] == json.dumps(
            manifest["params"], sort_keys=True, separators=(",", ":")
        )
    for key, emitter in (
        ("lamp", "diffuser"),
        ("wash", "lens"),
        ("garden_entry", "diffuser"),
        ("bar_light", "diffuser"),
    ):
        fixture = json.loads((ROOT / "assets" / models[key]["asset"] / "manifest.json").read_text())
        assert fixture["bindings"]["light"]["intensity"] in fixture["replicated"]
        part = json.loads(
            (ROOT / "assets" / fixture["parts"][emitter]["asset"] / "manifest.json").read_text()
        )
        glow = next(
            binding for binding in part["bindings"]["render"] if binding["property"] == "emission"
        )
        assert glow["term"] in part["replicated"]
    tank = json.loads((ROOT / "assets" / models["tank"]["asset"] / "manifest.json").read_text())
    assert tank["capacity"] == pytest.approx(2 * math.pi * 13.94**2 * (13.94 * 0.72) / 3, rel=0.08)
    assert objects["cafe.tank"]["state"]["base.liquid"] == pytest.approx(tank["capacity"] * 0.96)
    assert tank["cavity"]["max"][2] - tank["cavity"]["min"][2] > 9.5
    assert tank["bindings"]["container"] == {}


def test_steppe_swards_grow_directly_on_the_soil_and_stay_lightweight(baked_plan):
    models = {m["key"]: m for m in baked_plan["models"]}

    def manifest(model):
        return json.loads((ROOT / "assets" / model["asset"] / "manifest.json").read_bytes())

    lawn = models["lawn"]
    assert lawn["material"] == manifest(lawn)["default_material"] == "base.soil"
    stands = [m for key, m in models.items() if key.startswith("steppe_sward")]
    broad_forms = {False: set(), True: set()}
    for model in stands:
        grass = manifest(model)
        assert grass["default_material"] == model["material"] == "base.plant"
        assert not grass["parts"] and grass["volume"] > 0
        assert grass["bindings"]["physics"]["collision_solid"] is False
        assert grass["bindings"]["motion"]["mode"] == "static"
        assert grass["default_script"] is None
        assert grass["bounds"]["min"][2] == pytest.approx(0, abs=1e-6)
        assert 0.45 < grass["bounds"]["max"][2] < 0.56
        width, length = grass["params"]["width"], grass["params"]["length"]
        assert grass["lods"][0]["triangles"] <= 360 * width * length
        if width == length == 8:
            broad_forms[bool(grass["params"]["openness"])].add(grass["geometry_hash"])
    assert [len(broad_forms[opened]) for opened in (False, True)] == [4, 2]
    plants = [o for o in baked_plan["objects"] if o["model"].startswith("steppe_sward")]
    lot = next(
        r for r in baked_plan["land"]["survey"] if r["kind"] == "lot" and r["bounds"][1] == 24
    )
    west, south, east, north = lot["bounds"]
    assert all(o["owner"] == 2 and o["at"][2] == 0 for o in plants)
    planted = set()
    for patch in plants:
        params = json.loads(models[patch["model"]]["canonical_params"])
        width, depth = params["width"], params["length"]
        if abs(patch["rotation"][2]) == pytest.approx(2**-0.5):
            width, depth = depth, width
        x, y, _ = patch["at"]
        for i in range(round(x - width / 2), round(x + width / 2)):
            for j in range(round(y - depth / 2), round(y + depth / 2)):
                planted.add((i, j))

    # An onion or sage crown can grow among shorter grass shoots. Cutting a
    # full opening around every colony makes the pasture look like flower beds.
    for species in ("wild_onion", "fringed_sage", "feather_grass"):
        crowns = [o["at"] for o in baked_plan["objects"] if o["model"].startswith(species)]
        within_sward = sum((math.floor(x), math.floor(y)) in planted for x, y, _ in crowns)
        assert within_sward >= len(crowns) * 0.9

    # Some shoots reach the curb on each lawn. The planting thickens inland.
    for xs in (range(-72, -22), range(22, 72)):
        street = [sum((i, south + inset) in planted for i in xs) for inset in (0, 4, 10)]
        assert 0 < street[0] < street[1] < street[2]

    # Sample matching strips of open turf along each adjoining parcel.
    for edge in ("west", "east", "north"):
        covers = []
        for inset in (0, 4, 10):
            if edge == "north":
                strip = ((i, north - 1 - inset) for i in range(west + 20, east - 20))
            else:
                x = west + inset if edge == "west" else east - 1 - inset
                strip = ((x, j) for j in range(south + 20, north - 20))
            covers.append(sum(cell in planted for cell in strip))
        assert covers[0] < covers[1] < covers[2]


def test_steppe_species_have_distinct_forms_and_grow_on_both_front_lawns(baked_plan):
    models = {m["key"]: m for m in baked_plan["models"]}
    plants = baked_plan["objects"]
    for species in ("feather_grass", "fringed_sage", "wild_onion"):
        variants = {species, species + "_1", species + "_2"}
        geometry = set()
        for key in variants:
            model = models[key]
            mesh = json.loads((ROOT / "assets" / model["asset"] / "manifest.json").read_bytes())
            assert mesh["default_material"] == "base.plant"
            geometry.add(mesh["geometry_hash"])
        assert len(geometry) == len(variants)
        assert variants <= {p["model"] for p in plants}
        for side in (-1, 1):
            assert any(
                p["model"] in variants and 20 < side * p["at"][0] < 65 and 24 < p["at"][1] < 40
                for p in plants
            )
    for species, crowns in (("feather_grass", 9), ("fringed_sage", 13)):
        for form in range(3):
            key = f"{species}_colony_{form}"
            mesh = json.loads(
                (ROOT / "assets" / models[key]["asset"] / "manifest.json").read_bytes()
            )
            assert mesh["default_material"] == "base.plant" and mesh["volume"] > 0
            assert not mesh["bindings"]["physics"]["collision_solid"]
            assert mesh["bounds"]["min"][2] == pytest.approx(0, abs=1e-6)
            assert mesh["lods"][0]["triangles"] < crowns * 750
            assert any(p["model"] == key for p in plants)

    for width in ("small", "wide"):
        for form in range(3):
            key = f"cleistogenes_{width}_{form}"
            mesh = json.loads(
                (ROOT / "assets" / models[key]["asset"] / "manifest.json").read_bytes()
            )
            assert mesh["volume"] > 0 and mesh["default_material"] == "base.plant"
            assert 0.08 < mesh["bounds"]["max"][2] <= 0.15
            assert mesh["lods"][0]["triangles"] == 320
            assert any(p["model"] == key for p in plants)


def test_solar_cycle_powers_the_seeded_grid_across_restart(tmp_path, baked_plan):
    # Compress only the solar day so the real grid passes through sunset and sunrise.
    config = tmp_path / "solar.toml"
    config.write_text(
        (ROOT / "config.toml").read_text().replace("DAY_SECONDS = 14400", "DAY_SECONDS = 80")
    )
    plan = json.loads(json.dumps(baked_plan))
    for profile in plan["profiles"]:
        profile["key_file"] = str(tmp_path / "keys" / f"{profile['id']}.key")
    plan_file = tmp_path / "plan.json"
    plan_file.write_text(json.dumps(plan))
    report = tmp_path / "report.json"

    def advance(steps):
        subprocess.run(
            [
                str(ROOT / ".build/release/amb-server"),
                "--profile",
                "development",
                "--plan",
                str(plan_file),
                "--config",
                str(config),
                "--assets",
                str(ROOT / "assets"),
                "--data",
                str(tmp_path / "world"),
                "--no-network",
                "--unpaced",
                "--snapshot-at-end",
                "--steps",
                str(steps),
                "--report",
                str(report),
            ],
            cwd=tmp_path,
            check=True,
            capture_output=True,
            timeout=240,
        )
        state = json.loads(report.read_text())
        assert state["script_errors"] == 0

        def at(key, term):
            point = next(row["at"] for row in plan["objects"] if row["key"] == key)
            return next(
                row["values"]
                for row in state["objects"]
                if term in row["values"] and row["position"] == pytest.approx(point)
            )

        circuit = at("public.circuit", "base.daylight")
        assert circuit["base.day_seconds"] == 86400
        daylight = circuit["base.daylight"]
        for sign in ("cafe.sign.0", "cafe.bar_sign.0"):
            glow = at(sign, "base.intensity")["base.intensity"]
            assert glow == pytest.approx(0.9 * max(0, 1 - daylight / 0.12), abs=1e-4)
        for fixture, night_cd in (
            ("street.light.north.12", 850),
            ("cafe.planter.light.west", 125),
            ("sandbox.light.gate-west", 28),
            ("sandbox.parasol.back-centre", 700),
        ):
            cd = at(fixture, "base.intensity")["base.intensity"]
            assert cd == pytest.approx(night_cd * max(0, 1 - daylight / 0.12))
        cove_center = next(o["at"] for o in plan["objects"] if o["key"] == "cafe.cove")
        wings = [
            o["values"]["base.ambient_lux"]
            for o in state["objects"]
            if o["position"] == pytest.approx(cove_center)
            and "base.ambient_lux" in o["values"]
            and "base.intensity" in o["values"]
        ]
        # Script reactions can trail the solar sample in this accelerated day.
        # Each wing has the same fill, and at night it comes entirely from the cove.
        assert len(wings) == 4 and len(set(wings)) == 1
        if daylight == 0:
            assert wings[0] == 8
        else:
            assert 8 < wings[0] <= 8 + plan["world_settings"]["base.outdoor_lux"]
        for obj in plan["objects"]:
            if obj["model"] in {"lamp", "wash", "garden_entry", "bar_light"}:
                watts = obj["settings"].get(
                    "base.rated_power", plan["world_settings"]["base.rated_power"]
                )
                assert (
                    at(obj["key"], "base.intensity")["base.intensity"]
                    == watts * plan["world_settings"]["base.candela_per_watt"]
                )
        return (
            state["step"],
            circuit["base.daylight"],
            circuit.get("base.power_supply", 0),
            at("cafe.tank", "aq.oxygen").get("aq.aeration", 0),
        )

    # Let the starter town finish wiring its breakers and pump over its first day.
    step, light, supply, aeration = advance(1652)
    assert step == 1652 and min(light, supply, aeration) > 0
    midnight = advance(800)
    assert midnight == (2452, 0, 0, 0)
    assert advance(0) == midnight
    step, light, supply, aeration = advance(800)
    assert step == 3252 and min(light, supply, aeration) > 0


def test_architect_solar_clock_updates_viewers_and_daylight(tmp_path, baked_plan):
    from websockets.asyncio.client import connect

    from gateway.credentials import read_key_file

    def architect(plan):
        next(profile for profile in plan["profiles"] if profile["id"] == 2)["roles"] = ["architect"]

    async def exercise(owner, tenant):
        action = "engine.solar_clock"
        denied = await tenant.act(action, hour=12)
        assert denied["denied"]["need"] == "architect"
        async with connect(owner.url, max_size=None) as viewer:
            await viewer.send(
                json.dumps(
                    {
                        "t": "hello",
                        "version": 1,
                        "key": read_key_file(tmp_path / "keys/8.key"),
                        "mode": "watch",
                        "binary": False,
                    }
                )
            )

            async def sunlight(predicate):
                async with asyncio.timeout(5):
                    async for payload in viewer:
                        message = json.loads(payload)
                        world = message.get("world", {})
                        if "sun_direction" in world and predicate(world["sun_direction"]):
                            return world

            assert (await owner.act(action, hour=0, paused=True, day_seconds=24))["ok"]
            assert (await sunlight(lambda d: d[2] < -0.8))["ambient_lux"] == 0
            assert (await owner.act(action, hour=12))["paused"]
            assert (await sunlight(lambda d: d[2] > 0.8))["ambient_lux"] > 0
            assert (await owner.act(action, day_seconds=12))["hour"] == 12
            assert (await owner.act(action, paused=False))["hour"] == 12
            await sunlight(lambda d: d[0] < -0.2)
            status = await owner.act(action)
            assert 12 < status["hour"] < 24 and status["day_seconds"] == 12
            assert (await owner.act(action, hour=0, paused=True))["ok"]
            await sunlight(lambda d: d[2] < -0.8)
            observed = await owner.request("look", limit=1)
            await owner.wait_until_step(observed["step"] + 10)

    state = asyncio.run(
        live_land_world(tmp_path, baked_plan, exercise, edit=architect, ordinary=False)
    )
    point = next(obj["at"] for obj in baked_plan["objects"] if obj["key"] == "public.circuit")
    circuit = next(
        row["values"]
        for row in state["objects"]
        if "base.daylight" in row["values"] and row["position"] == pytest.approx(point)
    )
    assert circuit["base.daylight"] == circuit.get("base.power_supply", 0) == 0


def test_actual_stair_deck_and_moving_part_ownership(baked_plan):
    models = {m["key"]: m for m in baked_plan["models"]}

    def manifest(model):
        return json.loads((ROOT / "assets" / models[model]["asset"] / "manifest.json").read_text())

    stair, deck = manifest("stair"), manifest("mezzanine")
    assert stair["bounds"]["max"][2] == pytest.approx(5.225)
    assert deck["bounds"]["max"][2] == pytest.approx(stair["bounds"]["max"][2])
    body = manifest("body")
    assert "mass" not in body["bindings"]["character"]
    assert body["size"] == pytest.approx([0.70, 0.35, 1.75])
    assert "radius" not in body["bindings"]["character"]
    assert "height" not in body["bindings"]["character"]
    school = manifest("school")
    assert len(school["parts"]) == 30
    assert {name[:2] for name in school["parts"]} == {"a0", "a1", "b0", "c0", "d0"}
    for animal in ["a0", "a1", "b0", "c0", "d0"]:
        assert f"{animal}_body" in school["parts"] and f"{animal}_tail" in school["parts"]
    for part in school["parts"].values():
        child = json.loads((ROOT / "assets" / part["asset"] / "manifest.json").read_text())
        assert child["volume"] > 0 and child["default_script"] is None
        assert child["replicated"] == ["aq.health", "aq.alive"]
        assert child["bindings"]["motion"]["mode"] == "kinematic"
        assert child["bindings"]["physics"]["collision_solid"] is False


def test_street_paving_covers_its_surveyed_block_without_steps():
    street = runpy.run_path(str(ROOT / "content/models/street.py"))
    shape = street["build"]({})
    assert shape.is_valid
    solids = list(shape.solids())
    pavement = solids[0]
    assert pavement.volume == pytest.approx(72 * 48 * 0.1)
    assert pavement.bounding_box().max.Z == pytest.approx(0.1)
    assert street["BINDINGS"]["physics"]["collision_solid"] is False
    bounds = pavement.bounding_box()
    assert (bounds.min.X, bounds.max.X) == pytest.approx((-36, 36))
    assert (bounds.min.Y, bounds.max.Y) == pytest.approx((-24, 24))
    beam = solids[street["PARTS"]["monorail_beam"]["solid"]].bounding_box()
    assert (beam.min.Y, beam.max.Y) == pytest.approx((-0.325, 0.325))
    assert (beam.min.X, beam.max.X) == pytest.approx((-36, 36))


def test_surface_images_are_shared_content_addressed_assets(tmp_path):
    import hashlib

    published = publish_textures(ROOT / "content/textures", tmp_path)
    assert {"paving", "port_terrazzo", "grass", "grass_normal", "sand"} <= set(published)
    for name, identity in published.items():
        image = (tmp_path / identity / "albedo.png").read_bytes()
        assert image == (ROOT / "content/textures" / f"{name}.png").read_bytes()
        assert hashlib.sha256(image).hexdigest() == identity
    finishes = {}
    for name in ("street", "port", "lawn"):
        model = runpy.run_path(str(ROOT / "content/models" / f"{name}.py"))
        model["build"]({})
        finishes[name] = model["BINDINGS"]["surface"]["albedo"]
        parts = model.get("PARTS", {}).values()
        for binding in [model["BINDINGS"], *(p.get("bindings", {}) for p in parts)]:
            for image in ("albedo", "normal", "patches"):
                if image in binding.get("surface", {}):
                    assert binding["surface"][image] in published.values()
    assert len(set(finishes.values())) == 3


def test_port_approach_and_concourse_clear_a_walking_body():
    from build123d import Align, Box

    port = runpy.run_path(str(ROOT / "content/models/port.py"))
    shape = port["build"]({})
    assert shape.is_valid
    solids = list(shape.solids())
    assert len(solids) == 1 + len(port["PARTS"])
    # A body-height corridor runs from the spawn-facing ramp onto the platform.
    corridor = Box(1.2, 13, 2.0, align=(Align.CENTER, Align.MIN, Align.MIN))
    corridor = corridor.translate((4, -10, 0.92))
    assert sum(s.volume for s in (shape & corridor).solids()) == pytest.approx(0, abs=1e-9)
    ramp = solids[port["PARTS"]["approach_ramp"]["solid"]]
    bounds = ramp.bounding_box()
    assert bounds.max.Z == pytest.approx(0.9)
    assert (bounds.max.Z - 0.025) / bounds.size.Y < 1 / 8
    # The approach begins behind the station, away from the guideway.
    arrival = Box(1.2, 1.2, 2, align=(Align.CENTER, Align.CENTER, Align.MIN))
    arrival = arrival.translate((4, -11, 0))
    assert sum(s.volume for s in (shape & arrival).solids()) == pytest.approx(0, abs=1e-9)
    # Roof supports and edge trim must meet the canopy without piercing its skin.
    above_roof = port["prism"](
        [
            (-12, -3.1, 4.65),
            (-12, 2.75, 4.95),
            (-12, 3.3, 4.82),
            (-12, 3.3, 9),
            (-12, -3.1, 9),
        ],
        (24, 0, 0),
    )
    above_roof = above_roof.translate((0, 0, 0.6))
    roofs = [solids[p["solid"]] for name, p in port["PARTS"].items() if name.startswith("roof_")]
    for name, part in port["PARTS"].items():
        if name.startswith(("pylon_", "rib_")) or name in ("rear_spine", "front_fascia"):
            pylon = solids[part["solid"]]
            penetration = pylon & above_roof
            assert penetration is None or penetration.volume == pytest.approx(0, abs=1e-9)
            joints = [pylon & roof for roof in roofs]
            assert sum(joint.volume for joint in joints if joint is not None) > 0


def test_port_zero_platforms_and_cafe_align(authored):
    plan = select(authored, "seeded")
    objects = {item["key"]: item for item in plan["objects"]}
    north = objects["street.port_zero"]
    south = objects["street.port_zero_south"]
    assert north["model"] == south["model"] == "port"
    assert north["at"] == [0, 6, 0] and north["rotation"] == [0, 0, 1, 0]
    assert south["at"] == [0, -6, 0] and south["rotation"] == [0, 0, 0, 1]
    # The 180° turn takes the baked ramp centre at x=4 to x=-4.
    door_x, door_y, _ = objects["cafe.entry"]["at"]
    assert door_x == 0 and door_y == 48
    site = next(lot for lot in plan["land"]["lots"] if lot["owner"] == 2)
    landmark = next(p for p in plan["land"]["survey"] if p["bounds"][:2] == site["at"])
    x0, y0, x1, y1 = landmark["bounds"]
    assert y0 == 24 and x0 <= door_x - 79 and x1 >= door_x + 79 and y1 - y0 >= 102
    assert "enter" in site["preset"]


def test_cafe_entrance_has_clear_walking_space():
    from build123d import Box

    entry = runpy.run_path(str(ROOT / "content/models/jq_entry.py"))
    shape = entry["build"]({})
    route = Box(4, 4, 2).translate((0, 0, 1.16))
    assert all((solid & route) is None for solid in shape.solids())


@pytest.mark.parametrize("band", range(4))
def test_roof_skylights_pass_through_planting_and_concrete(band):
    from build123d import Plane, Solid

    model = runpy.run_path(str(ROOT / "content/models/jq_roof_panel.py"))
    shape = model["build"]({"band": band})
    assert shape.is_valid
    solids = list(shape.solids())
    glass = solids[model["PARTS"]["glazing"]["solid"]]
    disk = max(glass.faces(), key=lambda f: f.area)
    normal = disk.normal_at()
    if normal.Z < 0:
        normal = -normal
    probe = Solid.make_cylinder(0.3, 2, Plane(origin=glass.center() - normal, z_dir=normal))
    for solid in [solids[0], solids[model["PARTS"]["lining"]["solid"]]]:
        assert (solid & probe) is None
    assert "bindings" not in model["PARTS"]["lining"]


def test_all_sources_pass_actual_luau_declaration_worker(tmp_path, baked_plan):
    worker = ROOT / ".build/release/server/react/amb_script_validate"
    assert worker.exists(), "Build the Release targets before the content gate"
    # Get reserved engine declarations from the real composition, rather than
    # maintaining a second copy of native signatures in this Python test.
    plan = json.loads(json.dumps(baked_plan))
    for profile in plan["profiles"]:
        profile["key_file"] = str(tmp_path / "keys" / f"{profile['id']}.key")
    plan_file = tmp_path / "plan.json"
    plan_file.write_text(json.dumps(plan))
    data_dir = tmp_path / "world"
    report = tmp_path / "report.json"
    native = subprocess.run(
        [
            str(ROOT / ".build/release/amb-server"),
            "--profile",
            "development",
            "--plan",
            str(plan_file),
            "--config",
            str(ROOT / "config.toml"),
            "--assets",
            str(ROOT / "assets"),
            "--data",
            str(data_dir),
            "--no-network",
            "--unpaced",
            "--steps",
            "40",
            "--report",
            str(report),
        ],
        cwd=tmp_path,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert native.returncode == 0, (native.stdout, native.stderr)
    state = json.loads(report.read_text())
    assert state["script_errors"] == 0
    assert "land tax:" in land_report(state)["writing"]
    assert sum("aq.health" in row["values"] for row in state["objects"]) >= 31
    registries = list((data_dir / "registry").glob("*.json"))
    final = max(registries, key=lambda path: path.stat().st_mtime_ns)
    data = json.loads(final.read_text())
    pin = final.stem
    start = subprocess.run(
        [
            str(ROOT / ".build/release/tests/start_test"),
            str(plan_file),
            str(ROOT / "assets"),
            str(final),
        ],
        cwd=tmp_path,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert start.returncode == 0, (start.stdout, start.stderr)
    assert {row["name"] for row in data["terms"]} >= {
        "engine.create",
        "engine.grasp",
        "engine.grant",
    }
    config = tomllib.loads((ROOT / "config.toml").read_text())
    limits = config["scripts"]
    for source in sorted((ROOT / "content/scripts").glob("*.luau")):
        request = {
            "source": source.read_text(),
            "registry": data,
            "registry_pin": pin,
            "pins": {
                "luau": "0.747",
                "host_abi": "ambergris-host-1",
                "bake": config["bake"]["BAKE_VERSION"],
                "jolt": "5.6.0",
            },
            "limits": {
                "script_kb": limits["SCRIPT_KB"],
                "declaration_ms": limits["DECLARATION_MS"],
                "handler_ms": limits["HANDLER_MS"],
                "event_fields_max": limits["EVENT_FIELDS_MAX"],
            },
        }
        path = tmp_path / f"{source.stem}.json"
        path.write_text(json.dumps(request))
        result = subprocess.run(
            [str(worker), "--request", str(path), "--output", str(tmp_path / source.stem)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert result.returncode == 0, (source.name, result.stdout, result.stderr)


def run_content_plan(tmp_path, plan):
    for profile in plan["profiles"]:
        profile["key_file"] = str(tmp_path / "keys" / f"{profile['id']}.key")
    plan_path, report = tmp_path / "plan.json", tmp_path / "report.json"
    plan_path.write_text(json.dumps(plan))
    result = subprocess.run(
        [
            str(ROOT / ".build/release/amb-server"),
            "--profile",
            "development",
            "--plan",
            str(plan_path),
            "--config",
            str(ROOT / "config.toml"),
            "--assets",
            str(ROOT / "assets"),
            "--data",
            str(tmp_path / "world"),
            "--no-network",
            "--unpaced",
            "--steps",
            "4",
            "--report",
            str(report),
        ],
        cwd=tmp_path,
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    state = json.loads(report.read_text())
    assert state["script_errors"] == 0
    return state


def liquids_at(state, position):
    return [
        row["values"]["base.liquid"]
        for row in state["objects"]
        if math.dist(row["position"], position) < 0.03 and "base.liquid" in row["values"]
    ]


def test_body_pours_into_a_model_without_container_bindings(tmp_path, baked_plan):
    plan = json.loads(json.dumps(baked_plan))
    cup_model = next(row for row in plan["models"] if row["key"] == "cup")
    receiver_model = {**cup_model, "key": "test.unbound_receiver"}
    plan["models"].append(receiver_model)
    manifest = json.loads((ROOT / "assets" / cup_model["asset"] / "manifest.json").read_text())
    assert not manifest["bindings"]
    body = next(row for row in plan["objects"] if row["key"] == "resident.mira")
    cup = next(row for row in plan["objects"] if row["model"] == "cup")
    for key, model, dx, quantity in (
        ("test.pour_source", "cup", 0.4, 0.0001),
        ("test.pour_receiver", receiver_model["key"], -0.4, 0),
    ):
        plan["objects"].append(
            {
                **cup,
                "key": key,
                "model": model,
                "owner": 2,
                "at": [body["at"][0] + dx, body["at"][1] + 0.5, 0],
                "flags": ["dynamic"],
                "state": {"base.liquid": quantity},
            }
        )
    source = (ROOT / "content/scripts/body.luau").read_text()
    source = (
        "local body=(function()\n"
        + source
        + "\nend)()\n"
        + """
local start=body.on['base.start']
body.on['base.start']=function(self,sender,args)
    start(self,sender,args)
    if args and args.source then
        assert(self:measure_instance(args.receiver).capacity_m3>0)
        assert(next(self:asset(args.receiver).bindings)==nil)
        body.on['base.hold'](self,args.source)
        body.on['base.pour'](self,args.receiver,{amount=0.00002})
    end
end
return body
"""
    )
    next(row for row in plan["scripts"] if row["key"] == "body")["source"] = source
    plan["bootstrap"].append(
        {
            "target": body["key"],
            "event": "base.start",
            "payload": {
                "source": {"object": "test.pour_source"},
                "receiver": {"object": "test.pour_receiver"},
            },
        }
    )
    state = run_content_plan(tmp_path, plan)
    receiver = next(row for row in plan["objects"] if row["key"] == "test.pour_receiver")
    assert liquids_at(state, receiver["at"]) == pytest.approx([0.00002])


def run_ewe_sensing(tmp_path, plan, checks, positions):
    source = (ROOT / "content/scripts/jq_ewe.luau").read_text()
    helpers, declaration = source.rsplit("\nreturn {", 1)
    assert 'kind = "model"' in declaration
    script = (
        helpers
        + """
return {kind="model", on={["base.start"]=function(self)
    local p = self:object().position
    local now = self:now()
    self.state.sampleTime = now
    self.state.model = self:object().model
    self = perception(self)
    local _, _, scene = observe(self, p, now)
"""
        + checks
        + """
    self:set("base.liquid", 0.00001)
end}}
"""
    )
    model = "test.ewe_sensing"
    plan["scripts"].append({"key": model, "author": 1, "source": script, "world_rule": False})
    cup = next(row for row in plan["models"] if row["key"] == "cup")
    plan["models"].append({**cup, "key": model, "script": model})
    probe = next(row for row in plan["objects"] if row["model"] == "cup")
    for i, position in enumerate(positions):
        key = f"test.sensing.{i}"
        plan["objects"].append(
            {**probe, "key": key, "model": model, "owner": 2, "at": position, "flags": ["static"]}
        )
        plan["bootstrap"].append({"target": key, "event": "base.start", "payload": None})
    state = run_content_plan(tmp_path, plan)
    for position in positions:
        assert liquids_at(state, position) == pytest.approx([0.00001])


def test_perimeter_walk_collision_parts_follow_the_visible_paving():
    from scipy.spatial import ConvexHull

    model = runpy.run_path(str(ROOT / "content/models/jq_perimeter_walk.py"))
    shape = model["build"]({})
    assert model["PARTS"]
    # Attached parts collide as convex hulls. A bent course made as one part
    # can fill the lawn even though the visible mesh follows the sidewalk.
    for part in model["PARTS"].values():
        solid = shape.children[part["solid"]]
        hull = ConvexHull([tuple(vertex.center()) for vertex in solid.vertices()])
        assert hull.volume == pytest.approx(solid.volume, rel=1e-6)


def test_ewe_body_clearance_at_terrace_seat_and_between_columns(tmp_path, baked_plan):
    plan = json.loads(json.dumps(baked_plan))
    seat = next(row for row in plan["objects"] if row["key"] == "cafe.terrace_bed.0")
    x, y, z = seat["at"]
    column = next(row for row in plan["objects"] if row["model"] == "column")
    for side in (-1, 1):
        plan["objects"].append(
            {**column, "key": f"test.column.{side}", "at": [x + 4, y + 4.8 + side * 1.2, z]}
        )
    checks = """
    local rim = p + vector.create(0, -1.05, 0)
    assert(bodyBlocked(rim.X, rim.Y, math.pi/2, scene))
    assert(not bodyBlocked(p.X, p.Y + 1.5, math.pi/2, scene))
    assert(not bodyPathClear(p + vector.create(-4, -1.3, 0), 1, 0, 8, 0, scene))
    assert(occupied(p.X + 4, p.Y + 1.2, scene))
    local footX,footY=p.X+4,p.Y+1.2
    local stance=vector.create(footX-.38,footY,p.Z)
    assert(retractFoot(self,stance,footX,footY,-1,0,.10,now,scene),
           "a caught foot can withdraw inside its existing contact")
    assert(not retractFoot(self,stance,footX,footY,1,0,.10,now,scene),
           "a caught foot cannot push farther into a solid")
    assert(not retractFoot(self,stance,footX-.6,footY,1,0,.8,now,scene),
           "a planted foot cannot use recovery to enter a fresh obstruction")
    assert(not bodyPathClear(p + vector.create(2.5, -1.2, 0), 1, 0, 3, 0, scene))
    assert(bodyPathClear(p + vector.create(2.5, 0, 0), 1, 0, 3, 0, scene))
"""
    run_ewe_sensing(tmp_path, plan, checks, [[x, y + 4.8, z]])


def test_ewe_recovers_footing_on_raised_paving(tmp_path, baked_plan):
    plan = json.loads(json.dumps(baked_plan))
    forecourt = next(row for row in plan["objects"] if row["key"] == "cafe.forecourt")
    x, y, z = forecourt["at"]
    plan["objects"].append({**forecourt, "key": "test.low_shelf", "at": [80, 190, -0.09]})
    checks = """
    self.state.size = 1
    if p.X==80 then
        local x,y=89.75,184
        local _,high=surface(self,x,y,0,now,false)
        assert(high>0.05 and high<0.075)
        assert(not hoofTrack(self,x,y,0,1,0,0.65,now), "ordinary stride rejects a riser")
        assert(hoofTrack(self,x,y,0,1,0,0.65,now,true), "unload one raised hoof onto the floor")
        assert(not hoofTrack(self,x,y,high,1,0,0.65,now,true), "recovery cannot drop off the shelf")
        assert(not hoofTrack(self,x+0.5,y,0,-1,0,0.65,now,true), "recovery cannot climb a riser")
    else
    local _, top = surface(self,p.X,p.Y,p.Z,now,false)
    assert(top and top-p.Z > 0.10, "paving is above the stranded animal")
    if p.X == 0 then
        assert(roof(self,0,54,0.16,now), "recognize the covered cafe interior beyond the doorway")
        assert(not roof(self,p.X,p.Y,top,now), "the outdoor approach remains open")
        local trail = {grass=false,yaw=0,turnSide=1}
        local choices = {0, math.pi}
        for step = 0, 5 do
            crossingOffsets(trail, p+vector.create(15-3*step,0,0), 0, choices, now+3*step)
        end
        assert(choices[1]==math.pi, "choose an unvisited exit after retracing the same paving")
        trail.seeking=true
        assert(crossingOffsets(trail,p,0,choices,now+16), "a lone searcher can also try a new exit")
        trail.sightingX,trail.lastGain=p.X+14,now+16
        assert(not crossingOffsets(trail,p,0,choices,now+17), "keep closing on visible company")
        trail.grass=true
        assert(not crossingOffsets(trail,p,0,choices,now+17), "ordinary flocking resumes on grass")
        assert(standingHeight(self,p,0,top,now) == top, "raise feet onto continuous support")
        local restored = vector.create(p.X,p.Y,top)
        assert(traversable(self,true,restored,0,1,0.6,now,0), "walk sideways on the paving")
    else
        assert(not standingHeight(self,p,0,top,now), "a partial ledge cannot lift the animal")
        assert(not traversable(self,true,vector.create(p.X-0.6,p.Y,top),1,0,1.4,now),
               "reject a stride over the abrupt drop")
    end
    end
"""
    run_ewe_sensing(tmp_path, plan, checks, [[x, y - 6, z], [x + 9.8, y - 6, z], [80, 184, 0]])


def test_ewe_prefers_open_feeding_space(tmp_path, baked_plan):
    plan = json.loads(json.dumps(baked_plan))
    column = next(row for row in plan["objects"] if row["model"] == "column")
    for cx, side in ((75, 1), (95, -1)):
        for i in range(-5, 6):
            plan["objects"].append(
                {**column, "key": f"test.row.{cx}.{i}", "at": [cx + 2 * side, 185 + i * 0.5, 0]}
            )
    checks = """
    self.state.offset, self.state.gradeX, self.state.gradeY = 0, 0, 0
    local bounds = {p.X-50, p.Y-50, p.X+50, p.Y+50}
    local towardWall = if p.X == 75 then 1 else -1
    local heading = if towardWall == 1 then 0 else math.pi
    local tx, ty = alternatePasture(self, p, bounds, now)
    assert(tx and (tx-p.X)^2+(ty-p.Y)^2 >= 16^2-0.01, "find pasture beyond the nearby bites")
    assert(inside(tx,ty,bounds) and surface(self,tx,ty,p.Z,now,true), "choose grass on the plot")
    local touch = p + vector.create(1.4*towardWall,0,0)
    local previous = {x=touch.X,y=touch.Y,c=math.cos(heading),d=math.sin(heading)}
    assert(bodyBlocked(touch.X, touch.Y, heading, scene))
    assert(bodyPathClear(touch, -towardWall, 0, 0.75, heading, scene, previous),
           "an overlapping muzzle can withdraw straight along its own body")
    assert(not bodyPathClear(touch, towardWall, 0, 0.5, heading, scene, previous),
           "withdrawal cannot introduce new contact")
    local gx, gy = grazingPatch(self, p, bounds, scene, {}, heading, now)
    assert(gx and (gx-p.X)*towardWall < -2, "choose grass away from the columns")
    local neighbors = {}
    for i=1,4 do
        neighbors[i] = {p=vector.create(gx+math.cos(i*math.pi/2), gy+math.sin(i*math.pi/2), p.Z)}
    end
    local otherX, otherY = grazingPatch(self, p, bounds, scene, neighbors, heading, now)
    assert((otherX-gx)^2 + (otherY-gy)^2 > 4, "leave space for sheep already feeding there")
    local x = p.X + 2 * towardWall
    local post = world.raycast(vector.create(x,p.Y,30), vector.create(x,p.Y,0.1)).object
    assert(post and scene.blockers[tostring(post)])
    scene.blockers[tostring(post)] = nil
    scene.samples = {}
    assert(not occupied(x, p.Y, scene), "a visible nonblocking body cannot establish wall contact")
    assert(occupied(x, p.Y+1, scene), "the adjacent solid post still blocks")
    local field = p + vector.create(0, 20, 0)
    assert(not grazingPatch(self, field, bounds, scene, {}, heading, now), "open meadow")
    bounds[3] = field.X + 2.5
    local west = grazingPatch(self, field, bounds, scene, {}, 0, now)
    assert(west and west < field.X - 2, "seek room inside the east boundary")
    bounds[3], bounds[1] = field.X + 50, field.X - 2.5
    local east = grazingPatch(self, field, bounds, scene, {}, math.pi, now)
    assert(east and east > field.X + 2, "respond to a changed boundary")
    local memory = {}
    local a = {h=1,d=3,dx=3,dy=0,vx=1,vy=0}
    local b = {h=2,d=3,dx=0,dy=3,vx=0,vy=1}
    for t=1,80 do socialMemory(memory,{a},t,1) end
    socialMemory(memory,{b,a},81,1)
    assert(a.familiarity > 0.5 and b.familiarity < 0.05)
    assert(departingPeer({b,a},nil)==a, "prefer a familiar ewe on equally strong departures")
    a.vx=0
    assert(departingPeer({a,b},a.h)==b, "a newcomer can take the lead when a companion stops")
    assert(not departingPeer({a},b.h), "a separated ewe cannot track a former leader")
    local first=a.familiarity
    for t=82,300 do socialMemory(memory,{b},t,1) end
    socialMemory(memory,{a,b},301,1)
    assert(a.familiarity < first/2 and b.familiarity > a.familiarity)
    a.vx=1
    assert(departingPeer({a,b},nil)==b, "new companions become preferred with shared time")
"""
    run_ewe_sensing(tmp_path, plan, checks, [[75, 185, 0], [95, 185, 0]])


def test_isolated_ewe_seeks_visible_company(tmp_path, baked_plan):
    plan = json.loads(json.dumps(baked_plan))
    checks = """
    if p.X == 70 and p.Y == 185 then
        local s = self.state
        s.lastCompany, s.yaw, s.offset = now, 0, 0
        local bounds = {55, 166, 110, 215}
        assert(not seekCompany(self,p,{},bounds,now+10,false), "allow a pause alone")
        assert(seekCompany(self,p,{},bounds,now+22,false))
        scanCompany(self,p,bounds,now+22)
        assert(s.searchX >= 87, "seek the visible group ahead of a closer singleton")
        for _, elapsed in {27, 32, 37, 43} do
            assert(seekCompany(self,p,{},bounds,now+elapsed,false))
            scanCompany(self,p,bounds,now+elapsed)
        end
        assert(s.searchX == 70 and s.searchY == 198, "switch company after a stalled approach")
        local peer = {p=p+vector.create(7,0,0),d=7}
        assert(seekCompany(self,p,{peer},bounds,now+44,false), "close the last few metres")
        peer.d = 4
        assert(not seekCompany(self,p,{peer},bounds,now+45,false), "resume local flocking")
        assert(not seekCompany(self,p,{},bounds,now+60,true), "flight takes precedence")
        local small = {64,179,78,194}
        assert(not sightCompany(self,p,small,now+60), "ignore sheep outside the allowed plot")
    end
"""
    run_ewe_sensing(
        tmp_path,
        plan,
        checks,
        [[70, 185, 0], [70, 198, 0], [87, 185, 0], [89, 186, 0], [87, 188, 0]],
    )


def ordinary_land_fixture(plan):
    # Settlement and custody tests need small parcels with predictable values
    # and shared edges independently of the authored town plan.
    if not plan["land"].pop("survey", None):
        return
    next(row for row in plan["balances"] if row["holder"] == "p:2")["amount"] = 1000
    plan["land"]["lots"] = [
        {"owner": owner, "at": [x, 24]}
        for owner, x in ((2, 8), (2, 24), (3, 40), (4, 56), (5, -16), (6, -32), (7, -48))
    ] + [{"owner": 0, "at": [x, 56], "preset": ["build", "enter", "run_scripts"]} for x in (8, 24)]
    sandbox_grant = next(
        row for row in plan["grants"] if row["holder"] == {"script": "sandbox", "on": "world"}
    )
    plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]] + [
        {**sandbox_grant, "scope": {"plot_at": [x, 56]}} for x in (8, 24)
    ]


def land_world(tmp_path, baked_plan, *, probe="", steps=40, settings=None, edit=None, timeout=40):
    """Exercise the authored settlement against the actual native permission/store path."""
    plan = json.loads(json.dumps(baked_plan))
    ordinary_land_fixture(plan)
    for profile in plan["profiles"]:
        profile["key_file"] = str(tmp_path / "keys" / f"{profile['id']}.key")
    plan["world_settings"].update({"base.settlement_seconds": 0.1, "base.day_seconds": 1})
    plan["world_settings"].update(settings or {})
    script = next(row for row in plan["scripts"] if row["key"] == "land")
    ending = "\nreturn {kind='world',actions="
    assert ending in script["source"]
    script["source"] = script["source"].replace(ending, "\n" + probe + ending)
    if edit:
        edit(plan)
    path, report = tmp_path / "plan.json", tmp_path / "report.json"
    path.write_text(json.dumps(plan))
    native = subprocess.run(
        [
            str(ROOT / ".build/release/amb-server"),
            "--profile",
            "development",
            "--plan",
            str(path),
            "--config",
            str(ROOT / "config.toml"),
            "--assets",
            str(ROOT / "assets"),
            "--data",
            str(tmp_path / "world"),
            "--no-network",
            "--unpaced",
            "--steps",
            str(steps),
            "--report",
            str(report),
        ],
        cwd=tmp_path,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )
    assert native.returncode == 0, (native.stdout, native.stderr)
    state = json.loads(report.read_text())
    assert state["script_errors"] == 0, (state["script_errors"], tmp_path / "world", native.stderr)
    return state


def lease_fixture(plan, *, cap=1000, rights=None):
    model = next(row for row in plan["models"] if row["key"] == "breaker").copy()
    model.update(key="test_lease", script="lease", author=2)
    plan["models"].append(model)
    obj = next(row for row in plan["objects"] if row["model"] == "breaker").copy()
    obj.update(key="test.lease", model="test_lease", owner=2, at=[30, 52, 0], state={}, settings={})
    plan["objects"].append(obj)
    goods = obj.copy()
    goods.update(key="test.tenant_goods", model="chair", owner=3, at=[32, 52, 0])
    plan["objects"].append(goods)
    for key, at in (("resident.mira", [30, 51, 0]), ("resident.sol", [31, 51, 0])):
        next(row for row in plan["objects"] if row["key"] == key)["at"] = at
    holder = {"script": "lease", "on": "test.lease"}
    plan["grants"].extend(
        [
            {
                "issuer": 2,
                "holder": holder,
                "scope": {"plot_at": [24, 24]},
                "rights": rights or ["build", "enter", "run_scripts", "return"],
                "cap": 0,
                "period_s": 0,
                "expires_s": 31536000,
            },
            {
                "issuer": 3,
                "holder": holder,
                "scope": {"account": "p:3"},
                "rights": ["spend"],
                "cap": cap,
                "period_s": 86400,
                "expires_s": 31536000,
            },
        ]
    )
    plan["bootstrap"].append({"target": "test.lease", "event": "base.start", "payload": None})


async def live_land_world(
    tmp_path, baked_plan, exercise, *, edit=None, settings=None, ordinary=True
):
    from game_elaboration import Evidence, Player
    from game_restart_live import Native

    plan = json.loads(json.dumps(baked_plan))
    if ordinary:
        ordinary_land_fixture(plan)
    for profile in plan["profiles"]:
        profile["key_file"] = str(tmp_path / "keys" / f"{profile['id']}.key")
    plan["world_settings"].update({"base.settlement_seconds": 0.1, "base.day_seconds": 1})
    plan["world_settings"].update(settings or {})
    if edit:
        edit(plan)
    path = tmp_path / "plan.json"
    path.write_text(json.dumps(plan))
    with socket.socket() as port:
        port.bind(("127.0.0.1", 0))
        number = port.getsockname()[1]
    args = SimpleNamespace(
        server=ROOT / ".build/release/amb-server",
        plan=path,
        config=ROOT / "config.toml",
        profile="development",
        port=number,
    )
    evidence = Evidence(tmp_path / "evidence")
    native = Native(args, tmp_path / "world", tmp_path, "native")
    await native.start()
    try:
        async with (
            Player(
                "Owner", f"ws://127.0.0.1:{number}/ws", tmp_path / "keys/2.key", evidence
            ) as owner,
            Player(
                "Tenant", f"ws://127.0.0.1:{number}/ws", tmp_path / "keys/3.key", evidence
            ) as tenant,
        ):
            await exercise(owner, tenant)
    finally:
        # Deliberate caller/signature refusals are retained as real script error records.
        if native.process and native.process.poll() is None:
            native.process.terminate()
            await asyncio.to_thread(native.process.wait, 30)
        for log in native.logs:
            log.close()
        evidence.save("completed")
    assert native.process.returncode == 0
    state = json.loads(native.report.read_text())
    return state


def test_walk_from_north_platform_to_cafe(tmp_path, baked_plan):
    from game_restart_live import wait_arrival

    def edit(plan):
        next(row for row in plan["objects"] if row["key"] == "resident.mira")["at"] = [-4, 8, 0.9]

    async def exercise(owner, _):
        approach = [-4, 24.3, 0]
        assert (await owner.act("base.move_to", point=approach))["ok"]
        await wait_arrival(owner, approach)
        approach = [0, 46, 0]
        assert (await owner.act("base.move_to", point=approach))["ok"]
        await wait_arrival(owner, approach)
        inside = [0, 60, 0.16]
        assert (await owner.act("base.move_to", point=inside))["ok"]
        await wait_arrival(owner, inside)

    asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            ordinary=False,
            settings={"base.land_notice_days": 1000},
        )
    )


def test_garden_exit_has_a_clear_opening():
    from build123d import Box

    model = runpy.run_path(str(ROOT / "content/models/jq_garden_entry.py"))
    opening = Box(8, 3, 2.3).translate((0, 0, 1.36))
    for solid in model["build"]({}).solids():
        assert (solid & opening) is None


async def recreate_visible(player, name):
    view = await player.request("look", limit=1000)
    visible = next(
        row for row in view["things"] + view["far"] if row.get("says", {}).get("name") == name
    )
    original = await player.request("inspect", target=visible["h"])
    created = await player.act(
        "engine.create",
        model=original["model"],
        position=original["position"],
        rotation=original["rotation"],
    )
    assert created["ok"], created
    assert (await player.act("engine.destroy", visible["h"]))["ok"]


def test_walk_from_cafe_garden_to_public_sandboxes(tmp_path, baked_plan):
    from game_restart_live import wait_arrival

    def edit(plan):
        next(row for row in plan["objects"] if row["key"] == "resident.mira")["at"] = [
            -2,
            125,
            0.16,
        ]
        next(row for row in plan["objects"] if row["key"] == "resident.sol")["at"] = [0, 125, 0.16]

    async def exercise(owner, visitor):
        await recreate_visible(owner, "JQ Cafe garden entrance")
        await recreate_visible(owner, "JQ Cafe garden terrace")
        for point in [[0, 140, 0.136]] + [
            [0, y, 0.1 * (248 - y) / 96] for y in (160, 180, 200, 220, 240)
        ]:
            assert (await visitor.act("base.move_to", point=point))["ok"]
            await wait_arrival(visitor, point)
        cafe = await visitor.request("inspect", target="plot")
        assert cafe["owner"] == "p:2" and cafe["bounds"] == [-136, 24, 144, 248]
        for x, x0, x1 in [(-1, -16, 0), (1, 0, 16)]:
            point = [x, 250, 0]
            assert (await visitor.act("base.move_to", point=point))["ok"]
            await wait_arrival(visitor, point)
            sandbox = await visitor.request("inspect", target="plot")
            assert sandbox["owner"] == "p:0" and sandbox["open"] and sandbox["build_open"]
            assert sandbox["bounds"] == [x0, 248, x1, 280]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            ordinary=False,
            settings={"base.land_notice_days": 1000},
        )
    )
    assert state["script_errors"] == 0


def test_live_created_gallery_has_walkable_space_between_its_guards(tmp_path, baked_plan):
    from game_restart_live import wait_arrival

    def edit(plan):
        next(row for row in plan["objects"] if row["key"] == "resident.mira")["at"] = [
            17.45,
            91,
            5.225,
        ]

    async def exercise(owner, _):
        await recreate_visible(owner, "Aquarium viewing gallery")
        for degrees in [15, 30, 45, 60, 75, 90]:
            angle = math.radians(degrees)
            point = [17.5 * math.cos(angle), 90 + 17.5 * math.sin(angle), 5.225]
            assert (await owner.act("base.move_to", point=point))["ok"]
            await wait_arrival(owner, point)

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            ordinary=False,
            settings={"base.land_notice_days": 1000},
        )
    )
    assert state["script_errors"] == 0


def test_architect_surveys_large_site_that_can_be_bought_taxed_and_leased(tmp_path, baked_plan):
    parcels = [
        {"kind": "alley", "bounds": [0, 168, 8, 184]},
        {"kind": "alley", "bounds": [0, 184, 320, 192]},
        {"kind": "lot", "bounds": [0, 192, 320, 512]},
    ]

    def edit(plan):
        land_player_fixture(plan, architect=True)
        model = next(row for row in plan["models"] if row["key"] == "breaker")
        plan["models"].append({**model, "key": "test.inland_lease", "script": "lease", "author": 2})
        lease = next(row for row in plan["objects"] if row["key"] == "cafe.breaker")
        plan["objects"].append(
            {
                **lease,
                "key": "test.inland_lease",
                "model": "test.inland_lease",
                "owner": 2,
                "at": [10, 195, 0],
                "state": {},
                "settings": {},
            }
        )
        for key, x in (("resident.mira", 9), ("resident.sol", 11)):
            next(row for row in plan["objects"] if row["key"] == key)["at"] = [x, 194, 0]
        plan["bootstrap"].append(
            {"target": "test.inland_lease", "event": "base.start", "payload": None}
        )

    async def exercise(owner, tenant):
        lease = await lease_handle(owner)
        assert (await owner.request("inspect", target=lease))["plot"] == 0
        assert not (await tenant.act("engine.survey", plots=parcels))["ok"]
        assert not (await owner.act("engine.survey", plots=parcels[1:]))["ok"]
        result = await owner.act("engine.survey", plots=parcels)
        assert result["ok"], result
        site = result["plots"][-1]
        assert (await owner.request("inspect", target=lease))["plot"] == site
        plot = await owner.request("inspect", target=f"plot:{site}")
        assert plot["area_m2"] == 320**2 and plot["owner"] == "p:0"
        assert plot["fronts"] == "back way"
        assert not (await owner.act("engine.survey", plots=parcels))["ok"]
        async with asyncio.timeout(10):
            while "for_sale" not in plot:
                await asyncio.sleep(0.05)
                plot = await owner.request("inspect", target=f"plot:{site}")
        offer = plot["for_sale"]
        assert (await owner.act("engine.accept", offer=offer["offer"], max_price=offer["price"]))[
            "ok"
        ]
        bill = (await land_quote(owner, site))["bill"]
        assert bill > 0
        balance = (await owner.act("engine.balance"))["balance"]
        paid = await owner.act("base.land_pay", plot=site, amount=bill)
        assert paid["ok"] and not paid.get("script_errors"), paid
        assert (await owner.act("engine.balance"))["balance"] == balance - bill

        script = (await owner.request("inspect", target=lease))["scripts"][0]["script"]
        holder = {"script": script, "on": lease}
        assert (
            await owner.act(
                "engine.grant",
                holder=holder,
                scope={"plot": site},
                rights=["build", "enter", "run_scripts", "return"],
                expires_s=60,
            )
        )["ok"]
        assert (
            await tenant.act(
                "engine.grant",
                holder=holder,
                scope={"account": "p:3"},
                rights=["spend"],
                cap=1000,
                period_s=1,
                expires_s=60,
            )
        )["ok"]
        terms = await owner.act("base.lease_terms", lease, tenant="p:3", rent=100, grace_days=1)
        assert terms["ok"] and not terms.get("script_errors"), terms
        signed = await tenant.act("base.lease_sign", lease)
        assert signed["ok"] and not signed.get("script_errors"), signed
        await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 10)
        assert any(
            row["scope"] == {"plot": site} and row["parent"]
            for row in (await tenant.act("engine.list_grants"))["held"]
        )
        assert (await tenant.act("engine.balance"))["balance"] < 1000
        assert (await owner.act("engine.balance"))["balance"] > balance - bill

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            ordinary=False,
            settings={"base.land_on_offer": 20, "base.land_halving_days": 1e12},
        )
    )
    assert state["script_errors"] == 0


@pytest.mark.parametrize("allowed", [False, True])
def test_script_survey_uses_its_own_grant(tmp_path, baked_plan, allowed):
    def edit(plan):
        land_player_fixture(plan, architect=True)
        if allowed:
            land_grant = next(
                row
                for row in plan["grants"]
                if row["holder"] == {"script": "land", "on": "world"}
                and row["scope"] == {"all_land": True}
            )
            land_grant["rights"].append("land_survey")
        instrument_land(
            plan,
            """
local ordinary_quote=quote
quote=function(self,sender,args,caller)
    local survey=self:act('engine.survey',nil,{plots={
        {kind='alley',bounds={0,168,8,200}},
        {kind='lot',bounds={8,168,208,200}},
    }})
    self.state.test_survey=survey.ok
    if survey.ok then
        local plot=self:plot(survey.plots[2])
        assert(plot.owner=='p:0' and plot.bounds[3]==208)
    else
        assert(survey.denied.need=='survey')
    end
    ordinary_quote(self,sender,args,caller)
end
""",
        )

    async def exercise(architect, _):
        site = (await owned_land(architect))[0]["plot"]
        await land_quote(architect, site)

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            ordinary=False,
            settings={"base.land_notice_days": 1000},
        )
    )
    assert state["script_errors"] == 0
    assert land_report(state)["state"]["test_survey"] is allowed


async def lease_handle(player):
    view = await player.request("look", limit=1000)
    for row in view["things"] + view["far"]:
        if any("base.lease_sign" in action for action in row.get("actions", [])):
            return row["h"]
    raise AssertionError("lease was not visible")


@pytest.mark.parametrize("case", ["paid", "unpaid", "missing_return", "pool"])
def test_lease_dispatch_rights_signing_and_eviction(tmp_path, baked_plan, case):
    async def exercise(owner, tenant):
        handle = await lease_handle(owner)
        # The owner has edit; the tenant has use, but has no edit authority.
        terms = {"tenant": "p:3", "rent": 100, "grace_days": 0.2}
        denied = await tenant.act("base.lease_terms", handle, **terms)
        assert not denied["ok"] and denied["denied"]["need"] == "edit"
        assert (
            await owner.act(
                "engine.grant",
                holder="p:3",
                scope={"object": handle},
                rights=["edit"],
                expires_s=60,
            )
        )["ok"]
        wrong_terms = await tenant.act("base.lease_terms", handle, **terms)
        assert any("Only the plot owner" in error for error in refusals(wrong_terms))
        set_terms = await owner.act("base.lease_terms", handle, **terms)
        assert set_terms["ok"] and not set_terms.get("script_errors")
        wrong = await owner.act("base.lease_sign", handle)
        assert any("Only the named tenant" in error for error in refusals(wrong))
        signed = await tenant.act("base.lease_sign", handle)
        if case == "missing_return":
            assert any("land rights" in error for error in refusals(signed))
            return
        assert signed["ok"] and not signed.get("script_errors")
        started = (await owner.request("look", limit=1))["step"]
        if case == "pool":
            plot = await owner.request("inspect", target="plot")
            assert (await owner.act("engine.abandon_plot", plot=plot["plot"]))["ok"]
        await owner.wait_until_step(started + 20)
        grants = (await tenant.act("engine.list_grants"))["held"]
        delegated = [
            row for row in grants if row.get("parent") and row.get("scope", {}).get("plot")
        ]
        if case in {"unpaid", "pool"}:
            assert not delegated
            if case == "pool":
                placed = await owner.act("engine.place_existing", handle, position=[20, 50, 0])
                assert placed["ok"]
                await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 2)
                again = await owner.act("base.lease_sign", handle)
            else:
                again = await tenant.act("base.lease_sign", handle)
            assert any("Only the named tenant" in error for error in refusals(again))
            if case == "unpaid":
                inventory = await tenant.act("engine.inventory")
                assert inventory["inventory"]
                plot = await owner.request("inspect", target="plot")
                assert plot["owner"] == "p:2"
        else:
            assert any(set(row["rights"]) == {"build", "enter", "run_scripts"} for row in delegated)
            assert (await tenant.act("engine.balance"))["balance"] < 1000
            assert (await owner.act("engine.balance"))["balance"] > 1000

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=lambda plan: lease_fixture(
                plan,
                cap=1 if case == "unpaid" else 1000,
                rights=["build", "enter", "run_scripts"] if case == "missing_return" else None,
            ),
        )
    )
    assert state["script_errors"] == (3 if case in {"missing_return", "unpaid", "pool"} else 2)


def land_events(tmp_path):
    with (tmp_path / "world/events.jsonl.zst").open("rb") as stream:
        with zstandard.ZstdDecompressor().stream_reader(stream) as reader:
            return [json.loads(line) for line in io.TextIOWrapper(reader)]


def land_report(state):
    return next(row for row in state["world_scripts"] if row["space"] == "land")


def land_probe_result(state):
    return land_report(state)["state"]["test_result"]


def instrument_land(plan, probe):
    script = next(row for row in plan["scripts"] if row["key"] == "land")
    ending = "\nreturn {kind='world',actions="
    assert ending in script["source"]
    script["source"] = script["source"].replace(ending, "\n" + probe + ending)


def land_player_fixture(plan, *, cap=1000000, architect=False):
    plan["bootstrap"] = [row for row in plan["bootstrap"] if row["target"] == "world"]
    next(row for row in plan["balances"] if row["holder"] == "p:2")["amount"] = 1000000
    if architect:
        next(row for row in plan["profiles"] if row["id"] == 2)["roles"] = ["architect"]
    for grant in plan["grants"]:
        if grant["holder"] == {"script": "land", "on": "world"} and grant["issuer"] == 2:
            grant["cap"] = cap


async def owned_land(player):
    lots, cursor = [], 0
    while True:
        page = await player.request("inspect", target="land", owner="self", cursor=cursor)
        lots.extend(page["land"])
        if not page["more"]:
            return lots
        cursor = page["next_cursor"]


async def wait_for_land_rules(player):
    async with asyncio.timeout(30):
        while True:
            view = await player.request("inspect", target="land", owner="self", limit=1)
            if any(rule["writing"] for rule in view["rules"]):
                return
            await asyncio.sleep(0.05)


async def land_quote(player, plot):
    start = len(player.events)
    result = await player.act("base.land_quote", plot=plot)
    assert result["ok"] and not result.get("script_errors")
    await player.wait_until_step((await player.request("look", limit=1))["step"] + 2)
    text = next(
        event["text"]
        for event in player.events[start:]
        if event.get("text", "").startswith(f"plot {plot}: tax ")
        or event.get("text") == f"plot {plot}: exempt"
    )
    if text.endswith("exempt"):
        return {"text": text, "bill": 0}
    match = re.search(r"tax ([\d.]+) a day .*bill (\d+) for ([\d.]+) days, due day ([\d.]+)", text)
    assert match, text
    return {
        "text": text,
        "tax": float(match[1]),
        "bill": int(match[2]),
        "period": float(match[3]),
        "due": float(match[4]),
    }


def land_cell_value(plot, settings):
    """Independent cell-by-cell oracle for the small land regression fixtures."""
    x0, y0, x1, y1 = map(int, plot["bounds"])
    front = plot["fronts"] == "street"
    return math.fsum(
        settings["base.land_base"]
        + math.exp(-abs(x + 0.5 - plot["port_x"]) / settings["base.land_along"])
        / (1 + settings["base.land_port_falloff"] * abs(plot["port"]))
        * (
            settings["base.land_front"]
            * math.exp(-(abs(y + 0.5) - 24.5) / settings["base.land_depth"])
            if front
            else settings["base.land_back"]
        )
        for x in range(x0, x1)
        for y in range(y0, y1)
    )


def test_dedicating_private_and_listed_land_clears_tax_and_sale(tmp_path, baked_plan):
    dedicated = []

    async def exercise(architect, resident):
        await wait_for_land_rules(architect)
        private = (await owned_land(resident))[0]["plot"]
        assert (await land_quote(resident, private))["bill"] > 0
        sales = await architect.request("inspect", target="land", for_sale=True)
        assert sales["land"][0]["auction_pool"]
        listed = sales["land"][0]["plot"]
        for plot in [private, listed]:
            changed = await architect.act("engine.dedicate_plot", f"plot:{plot}")
            assert changed["effect"] == "applied"
            parcel = await architect.request("inspect", target=f"plot:{plot}")
            assert (parcel["owner"], parcel["kind"]) == ("p:0", "lot")
            assert not parcel["auction_pool"] and "for_sale" not in parcel
            dedicated.append(plot)
        await architect.wait_until_step((await architect.request("look", limit=1))["step"] + 6)

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=lambda plan: land_player_fixture(plan, architect=True),
            settings={"base.land_notice_days": 1000},
        )
    )
    assert state["script_errors"] == 0
    accounts = land_report(state)["state"]
    for plot in dedicated:
        for key in ["tax", "due", "scheduled", "class", "v", "offer", "price", "age"]:
            assert f"{key}:{plot}" not in accounts


def test_land_reference_values_initial_date_and_writing(tmp_path, baked_plan):
    references = {(8, 24): 2440.01, (8, 56): 992.34}

    async def exercise(owner, tenant):
        lots = await owned_land(owner)
        assert len(lots) == len(references)
        for lot in lots:
            expected = references[tuple(lot["bounds"][:2])]
            quote = await land_quote(owner, lot["plot"])
            assert f"value {expected:.2f}" in quote["text"]
            assert quote["bill"] == math.ceil(expected * 0.01 * 30)
            now = (await owner.request("look", limit=1))["step"] / 20
            assert now < quote["due"] <= now + 7

    def edit(plan):
        land_player_fixture(plan)
        plan["land"]["lots"] = [{"owner": 2, "at": list(at)} for at in references]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]
        instrument_land(
            plan,
            """
local original_boot=boot
boot=function(self)
    original_boot(self)
    if not self.state.boot then
        -- The reference rectangle keeps the origin lot's offset at port 100;
        -- it is a valuation example, not a lot in the surveyed 72 m layout.
        self.state.test_result=value({bounds={100008,24,100024,56},
            port=100,port_x=100000,fronts='street'},applied(self))
    end
end
""",
        )

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=edit))
    assert state["script_errors"] == 0
    assert land_probe_result(state) == pytest.approx(1476.01, abs=0.005)
    writing = land_report(state)["writing"]
    assert "land tax:" in writing
    assert "due day" not in writing


@pytest.mark.parametrize("exempt", [False, True])
def test_land_courtesy_notice_has_no_amount_and_exempt_lots_have_no_bill(
    tmp_path, baked_plan, exempt
):
    state = land_world(
        tmp_path,
        baked_plan,
        steps=12,
        settings={"base.land_notice_days": 0.2, "base.land_exempt_value": 100000 if exempt else 0},
    )
    assert state["script_errors"] == 0
    events = land_events(tmp_path)
    notices = [row for row in events if row.get("name") == "notify"]
    abandoned = [row for row in events if row.get("name") == "engine.abandon_plot"]
    if exempt:
        assert not notices and not abandoned
    else:
        assert notices and abandoned
        for notice in notices:
            match = re.search(r"^plot (\d+): .*due on day ([\d.]+)", notice["text"])
            assert match, notice["text"]
            # The only numbers are the lot and its deadline, never a quoted amount.
            assert re.findall(r"\d+(?:\.\d+)?", notice["text"]) == list(match.groups())
            lapse = next(row for row in abandoned if row["args"]["plot"] == int(match[1]))
            deadline_step = math.ceil(float(match[2]) * 20)
            assert notice["step"] < deadline_step
            assert deadline_step <= lapse["step"] <= deadline_step + 1


@pytest.mark.parametrize("limited", [False, True])
def test_land_full_bill_burns_money_and_preserves_existing_days(tmp_path, baked_plan, limited):
    async def exercise(owner, tenant):
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        assert initial["bill"] == 733 and initial["period"] == 30
        assert "rate 0.0100 x value 2440.01" in initial["text"]
        before = (await owner.act("engine.balance"))["balance"]
        if not limited:
            partial = await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"] - 1)
            assert refusals(partial)
            assert (await land_quote(owner, lot["plot"]))["due"] == initial["due"]
        paid = await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"])
        assert paid["ok"] and not paid.get("script_errors")
        after = await land_quote(owner, lot["plot"])
        if limited:
            assert after["due"] == initial["due"]
            assert (await owner.act("engine.balance"))["balance"] == before
        else:
            assert after["due"] == pytest.approx(initial["due"] + 30)
            assert (await owner.act("engine.balance"))["balance"] == before - initial["bill"]
            early = await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"])
            assert refusals(early)
            assert (await land_quote(owner, lot["plot"]))["due"] == after["due"]
            assert (await owner.act("engine.balance"))["balance"] == before - initial["bill"]
        assert (await owner.act("engine.balance", account="p:0"))["balance"] == 0

    def edit(plan):
        land_player_fixture(plan, cap=1 if limited else 1000000)

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=edit))
    assert state["script_errors"] == (0 if limited else 2)


@pytest.mark.parametrize("limited", [False, True])
def test_land_auto_attempts_full_bills_at_due_before_abandonment(tmp_path, baked_plan, limited):
    async def exercise(owner, tenant):
        lots = await owned_land(owner)
        quotes = {lot["plot"]: await land_quote(owner, lot["plot"]) for lot in lots}
        assert len(quotes) == 2
        before = (await owner.act("engine.balance"))["balance"]
        result = await owner.act("base.land_auto", on=True)
        assert result["ok"] and not result.get("script_errors")
        due = min(quote["due"] for quote in quotes.values())
        await owner.wait_until_step(math.ceil((due - 1) * 20))
        assert (await owner.act("engine.balance"))["balance"] == before
        await owner.wait_until_step(
            math.ceil(max(quote["due"] for quote in quotes.values()) * 20) + 2
        )
        for plot, quote in quotes.items():
            record = await owner.request("inspect", target=f"plot:{plot}")
            assert record["owner"] == ("p:0" if limited else "p:2")
            if not limited:
                assert (await land_quote(owner, plot))["due"] == pytest.approx(quote["due"] + 6)
        expected = 0 if limited else sum(quote["bill"] for quote in quotes.values())
        assert (await owner.act("engine.balance"))["balance"] == before - expected

    def edit(plan):
        land_player_fixture(plan, cap=1 if limited else 1000000)

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            settings={"base.land_notice_days": 4, "base.land_period_days": 6},
        )
    )
    assert state["script_errors"] == 0


def test_land_lapse_returns_all_goods_on_only_that_lot(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        lots = await owned_land(owner)
        unpaid = next(row for row in lots if row["bounds"][:2] == [8, 24])
        saved = next(row for row in lots if row["plot"] != unpaid["plot"])
        deadline = (await land_quote(owner, unpaid["plot"]))["due"]
        bill = (await land_quote(owner, saved["plot"]))["bill"]
        assert (await owner.act("base.land_pay", plot=saved["plot"], amount=bill))["ok"]
        await owner.wait_until_step(math.ceil(deadline * 20) - 5)
        assert (await owner.request("inspect", target=f"plot:{unpaid['plot']}"))["owner"] == "p:2"
        await owner.wait_until_step(math.ceil(deadline * 20) + 2)
        assert (await owner.request("inspect", target=f"plot:{unpaid['plot']}"))["owner"] == "p:0"
        assert (await owner.request("inspect", target=f"plot:{saved['plot']}"))["owner"] == "p:2"
        for player, name in ((owner, "Owner lapse marker"), (tenant, "Third-party lapse marker")):
            returned = await player.request("inspect", target="inventory")
            assert any(
                row.get("says", {}).get("name") == name
                for row in returned["inventory"] + returned["mailbox"]
            )

    def edit(plan):
        land_player_fixture(plan)
        chair = next(row for row in plan["objects"] if row["model"] == "chair")
        model = next(row for row in plan["models"] if row["key"] == "chair")
        for owner, name, x in ((2, "Owner lapse marker", 10), (3, "Third-party lapse marker", 11)):
            key = f"test.lapse.{owner}"
            plan["models"].append({**model, "key": key, "text": {**model["text"], "name": name}})
            plan["objects"].append(
                {**chair, "key": key, "model": key, "owner": owner, "at": [x, 54, 0]}
            )

    state = asyncio.run(
        live_land_world(
            tmp_path, baked_plan, exercise, edit=edit, settings={"base.land_notice_days": 4}
        )
    )
    assert state["script_errors"] == 0
    events = land_events(tmp_path)
    assert not any(row.get("name") == "engine.destroy" for row in events)


def test_land_split_join_and_sale_preserve_bill_dates(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        assert (await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"]))["ok"]
        paid = await land_quote(owner, lot["plot"])
        split = await owner.act("engine.split_plot", plot=lot["plot"], x=lot["bounds"][0] + 8)
        assert split["ok"]
        parent, child = split["plots"]
        for plot in (parent, child):
            assert (await land_quote(owner, plot))["due"] == paid["due"]
        assert (await owner.act("engine.join_plots", plots=[parent, child]))["ok"]
        other = next(row for row in await owned_land(owner) if row["plot"] != parent)
        assert (await owner.act("engine.join_plots", plots=[parent, other["plot"]]))["ok"]
        joined = await land_quote(owner, parent)
        assert initial["due"] < joined["due"] < paid["due"]
        offer = await owner.act("engine.offer_plot", plot=parent, price=0, buyer="p:3")
        assert offer["ok"]
        assert (await tenant.act("engine.accept", offer=offer["offer"], max_price=0))["ok"]
        assert (await land_quote(tenant, parent))["due"] == joined["due"]

    def edit(plan):
        land_player_fixture(plan)
        instrument_land(
            plan,
            """
local original_changed=changed
changed=function(self,sender,event)
    local da,db=self.state['due:'..event.plot],self.state['due:'..event.other]
    local ta,tb=self.state['tax:'..event.plot],self.state['tax:'..event.other]
    original_changed(self,sender,event)
    if event.op=='join' and da and db then
        assert(math.abs(self.state['due:'..event.plot]-(ta*da+tb*db)/(ta+tb))<0.000001,
            'join did not keep the tax-weighted bill date')
    end
end
""",
        )

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=edit))
    assert state["script_errors"] == 0


def test_land_one_handler_split_then_join_preserves_both_paid_dates(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        lots = {tuple(row["bounds"][:2]): row for row in await owned_land(owner)}
        a, b = lots[8, 24], lots[24, 24]
        before_a, before_b = await land_quote(owner, a["plot"]), await land_quote(owner, b["plot"])
        balance = (await owner.act("engine.balance"))["balance"]
        result = await owner.act("base.land_pay", plot=a["plot"], amount=before_a["bill"])
        assert result["ok"] and not result.get("script_errors")
        assert (await owner.act("engine.balance"))["balance"] == balance - before_a["bill"]
        after_a, after_b = await land_quote(owner, a["plot"]), await land_quote(owner, b["plot"])
        child = {**a, "bounds": [16, 24, 24, 56]}
        child_value = land_cell_value(child, baked_plan["world_settings"])
        b_value = land_cell_value(b, baked_plan["world_settings"])
        # Both pieces have the same rate and public-entry discount, so these
        # independently summed values give their exact relative tax weights.
        paid_date = before_a["due"] + 30
        expected = (child_value * paid_date + b_value * before_b["due"]) / (child_value + b_value)
        assert after_a["due"] == pytest.approx(paid_date, rel=0, abs=1e-6)
        assert after_b["due"] == pytest.approx(expected, rel=0, abs=1e-6)
        final = {row["plot"]: row for row in await owned_land(owner)}
        assert set(final) == {a["plot"], b["plot"]}
        assert final[a["plot"]]["bounds"] == [8, 24, 16, 56]
        assert final[b["plot"]]["bounds"] == [16, 24, 40, 56]

    def edit(plan):
        land_player_fixture(plan)
        plan["land"]["lots"] = [{"owner": 2, "at": [x, 24]} for x in (8, 24)]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]
        instrument_land(
            plan,
            """
local original_pay=pay
pay=function(self,sender,args,caller)
    original_pay(self,sender,args,caller)
    local neighbor
    for _,id in self:plots(caller) do
        if id~=args.plot then neighbor=id end
    end
    local split=self:act('engine.split_plot',nil,{plot=args.plot,x=16})
    assert(split.ok)
    assert(self:act('engine.join_plots',nil,{plots={neighbor,split.plots[2]}}).ok)
end
""",
        )

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=edit))
    assert state["script_errors"] == 0
    actions = [
        row
        for row in land_events(tmp_path)
        if row.get("kind") == "action"
        and row.get("name") in {"base.land_pay", "engine.split_plot", "engine.join_plots"}
    ]
    assert len(actions) == 3 and len({row["root"] for row in actions}) == 1


def test_land_one_handler_split_then_abandon_restores_pool_and_sale(tmp_path, baked_plan):
    observed = {}

    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        balance = (await owner.act("engine.balance"))["balance"]
        result = await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"])
        assert result["ok"] and not result.get("script_errors")
        assert (await owner.act("engine.balance"))["balance"] == balance - initial["bill"]
        await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 4)
        assert (await land_quote(owner, lot["plot"]))["due"] == pytest.approx(
            initial["due"] + 30, rel=0, abs=1e-6
        )
        plots = []
        for holder in ("p:0", "self"):
            cursor = 0
            while True:
                page = await owner.request("inspect", target="land", owner=holder, cursor=cursor)
                plots.extend(page["land"])
                if not page["more"]:
                    break
                cursor = page["next_cursor"]
        child = next(row for row in plots if row["bounds"] == [16, 24, 24, 56])
        assert child["owner"] == "p:0"
        offers = (await owner.act("engine.offers"))["offers"]
        assert any(offer.get("plot") == child["plot"] for offer in offers)
        assert [row["plot"] for row in await owned_land(owner)] == [lot["plot"]]
        observed.update(plots=plots, child=child["plot"])

    def edit(plan):
        land_player_fixture(plan)
        plan["land"]["lots"] = [{"owner": 2, "at": [8, 24]}]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]
        instrument_land(
            plan,
            """
local original_pay=pay
pay=function(self,sender,args,caller)
    original_pay(self,sender,args,caller)
    local split=self:act('engine.split_plot',nil,{plot=args.plot,x=16})
    assert(split.ok)
    assert(self:act('engine.abandon_plot',nil,{plot=split.plots[2]}).ok)
end
""",
        )

    state = asyncio.run(
        live_land_world(
            tmp_path, baked_plan, exercise, edit=edit, settings={"base.land_on_offer": 32}
        )
    )
    assert state["script_errors"] == 0
    saved = land_report(state)["state"]
    assert f"due:{observed['child']}" not in saved
    for class_name in ("street", "back"):
        plots = [
            plot
            for plot in observed["plots"]
            if ("street" if plot["fronts"] == "street" else "back") == class_name
        ]
        expected = math.fsum(land_cell_value(plot, baked_plan["world_settings"]) for plot in plots)
        pool = math.fsum(
            land_cell_value(plot, baked_plan["world_settings"])
            for plot in plots
            if plot["owner"] == "p:0"
        )
        assert saved[f"sum_v:{class_name}"] == pytest.approx(expected, rel=0, abs=1e-6)
        assert saved[f"pool_v:{class_name}"] == pytest.approx(pool, rel=0, abs=1e-6)
    actions = [
        row
        for row in land_events(tmp_path)
        if row.get("kind") == "action"
        and row.get("name") in {"base.land_pay", "engine.split_plot", "engine.abandon_plot"}
    ]
    assert len(actions) == 3 and len({row["root"] for row in actions}) == 1


def test_land_join_during_boot_gives_uncached_source_its_initial_notice(tmp_path, baked_plan):
    def edit(plan):
        land_player_fixture(plan)
        plan["land"]["lots"] = [
            {"owner": 2, "at": [8 + x * 16, 24 + j * 72 + y * 32]}
            for j in range(10)
            for x in range(4)
            for y in range(2)
        ]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]

    probe = """
local original_boot=boot
boot=function(self)
    if self.state.boot>1 and not self.state.test_joined then
        local previous
        for _,id in self:plots('p:2') do
            if not self.state['v:'..id] then
                assert(previous,'fixture needs one cached source')
                local a,b=self:plot(previous),self:plot(id)
                assert(a.bounds[3]==b.bounds[1] and a.bounds[2]==b.bounds[2]
                    and a.bounds[4]==b.bounds[4],'fixture needs adjacent sources')
                self.state.test_x,self.state.test_y=a.bounds[1],a.bounds[2]
                self.state.test_original_due=self.state['due:'..previous]
                self.state.test_parent,self.state.test_other=previous,id
                assert(not self.state['due:'..id],'second source was already assessed')
                assert(self:act('engine.join_plots',nil,{plots={previous,id}}).ok)
                self.state.test_joined=true
                break
            end
            previous=id
        end
    end
    original_boot(self)
end
local original_changed=changed
changed=function(self,sender,event)
    if event.op=='join' and event.plot==self.state.test_parent then
        self.state.test_join_time=self:now()
    end
    original_changed(self,sender,event)
end
"""
    state = land_world(tmp_path, baked_plan, edit=edit, probe=probe, steps=12)
    saved = land_report(state)["state"]
    assert saved["test_joined"] and "boot" not in saved
    x, y = saved["test_x"], saved["test_y"]
    a = {
        "bounds": [x, y, x + 16, y + 32],
        "fronts": "street" if y == 24 else "back way",
        "port": 0,
        "port_x": 0,
    }
    b = {**a, "bounds": [x + 16, y, x + 32, y + 32]}
    va, vb = (land_cell_value(plot, baked_plan["world_settings"]) for plot in (a, b))
    old_due, new_due = saved["test_original_due"], saved["test_join_time"] + 7
    assert old_due < new_due
    expected = (va * old_due + vb * new_due) / (va + vb)
    assert saved[f"due:{int(saved['test_parent'])}"] == pytest.approx(expected, rel=0, abs=1e-9)
    assert f"due:{int(saved['test_other'])}" not in saved
    assert sum(key.startswith("tax:") for key in saved) == 79


def test_land_legislation_waits_for_notice_without_moving_due_dates(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        assert (await owner.act("base.land_pay", plot=lot["plot"], amount=initial["bill"]))["ok"]
        paid = await land_quote(owner, lot["plot"])
        requested = (await owner.request("look", limit=1))["step"]
        assert (await owner.act("engine.world_setting", values={"base.land_street_rate": 0.02}))[
            "ok"
        ]
        await owner.wait_until_step(requested + 4)
        rules = (await owner.request("inspect", target="land", owner="self", limit=1))["rules"]
        writing = "\n".join(rule["writing"] for rule in rules)
        announced = re.search(
            r"land_street_rate: current 0.01, coming 0.02 on day ([\d.]+)", writing
        )
        assert announced, writing
        effective = float(announced[1])
        assert effective >= requested / 20 + 4
        early = await land_quote(owner, lot["plot"])
        assert early["tax"] == initial["tax"] and early["due"] == paid["due"]
        await owner.wait_until_step(math.ceil(effective * 20) + 4)
        changed = await land_quote(owner, lot["plot"])
        assert changed["tax"] == pytest.approx(initial["tax"] * 2, abs=0.02)
        assert changed["due"] == paid["due"]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=lambda plan: land_player_fixture(plan, architect=True),
            settings={"base.land_notice_days": 4},
        )
    )
    assert state["script_errors"] == 0


@pytest.mark.parametrize("count", [600, 1200])
def test_land_large_world_bounds_each_handler_reads(tmp_path, baked_plan, count):
    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        assert (await owner.act("engine.world_setting", values={"base.land_street_rate": 0.02}))[
            "ok"
        ]
        async with asyncio.timeout(30):
            while not any(
                event.get("text") == "TEST_LAND_REPLAN_COMPLETE" for event in owner.events
            ):
                await asyncio.sleep(0.05)

    def edit(plan):
        land_player_fixture(plan, architect=True)
        plan["land"]["lots"] = [
            {"owner": 2, "at": [i * 72 + 8 + x * 16, 24 + j * 72 + y * 32]}
            for i in range((count + 79) // 80)
            for j in range(10)
            for x in range(4)
            for y in range(2)
        ][:count]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]
        instrument_land(plan, probe)

    probe = """
local original_read=read
read=function(self,id)
    self.state.test_reads=(self.state.test_reads or 0)+1
    assert(self.state.test_reads<=BATCH,'plot record budget exceeded')
    return original_read(self,id)
end
local original_boot=boot
boot=function(self)
    self.state.test_reads=0
    original_boot(self)
    self.state.test_boot_reads=(self.state.test_boot_reads or 0)+self.state.test_reads
    if not self.state.boot then
        assert(self.state.test_boot_reads>=COUNT,'initial pass did not read all lots')
    end
end
local original_tick=tick
tick=function(self)
    self.state.test_reads=0
    original_tick(self)
    if self.state['applied:street_rate']==0.02 and not self.state.test_done then
        self.state.test_replan_reads=(self.state.test_replan_reads or 0)+self.state.test_reads
        if not self.state.replan then
            assert(self.state.test_replan_reads>=COUNT,'legislation pass did not read all lots')
            self.state.test_done=true
            self.state.test_result=COUNT
            assert(self:act('engine.notify',nil,
                {player='p:2',text='TEST_LAND_REPLAN_COMPLETE'}).ok)
        end
    else
        assert(self.state.test_reads==0,'ordinary settlement read plot records')
    end
end
""".replace("COUNT", str(count))
    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            settings={"base.land_notice_days": 0.2, "base.land_exempt_value": 100000},
        )
    )
    assert state["script_errors"] == 0
    assert land_probe_result(state) == count


def test_forage_land_offers_halve_at_one_day_and_reach_floor(tmp_path):
    plan = prepare(
        ROOT / "content/start.json", ROOT / "assets", mode="forage", stakes=True, restricted=True
    )
    probe = """
local original=tick
tick=function(self)
    original(self)
    if self.state.boot then return end
    local count=0
    for _,class in {'street','back'} do
      for index=1,(self.state['offered:'..class] or 0) do
        local id=self.state['offered:'..class..':'..index]
        count+=1
        local age=self:now()-self.state['age:'..id]
        local v=self.state['v:'..id]
        if math.abs(age-1)<0.025 then
            assert(self.state['price:'..id]==math.ceil(1.5*v),'wrong one-day price')
            self.state.test_half=true
        elseif age>=1.8 then
            assert(self.state['price:'..id]==math.ceil(v),'wrong floor price')
            assert(self.state.test_half,'one-day quote was not checked')
            self.state.test_result=1
        end
      end
    end
    assert(count==4)
end
"""
    state = land_world(tmp_path, plan, probe=probe, steps=44)
    assert land_probe_result(state) == 1


def test_land_remote_player_purchase_burns_posted_price(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        offers = (await owner.act("engine.offers"))["offers"]
        offer = None
        for candidate in offers:
            if "plot" in candidate:
                lot = await owner.request("inspect", target=f"plot:{candidate['plot']}")
                if lot["dist_m"] > 30:
                    offer = candidate
                    break
        assert offer is not None
        before = (await owner.act("engine.balance"))["balance"]
        view = await owner.request("look", limit=1)
        assert (await owner.act("engine.accept", offer=offer["id"], max_price=offer["price"]))["ok"]
        assert before - (await owner.act("engine.balance"))["balance"] == offer["price"]
        assert (await owner.act("engine.balance", account="p:0"))["balance"] == 0
        await owner.wait_until_step(view["step"] + 6)
        assert (await owner.request("inspect", target=f"plot:{offer['plot']}"))["owner"] == "p:2"
        quote = await land_quote(owner, offer["plot"])
        before = (await owner.act("engine.balance"))["balance"]
        paid = await owner.act("base.land_pay", plot=offer["plot"], amount=quote["bill"])
        assert paid["ok"] and not paid.get("script_errors")
        assert (await owner.act("engine.balance"))["balance"] == before - quote["bill"]
        assert (await owner.act("engine.balance", account="p:0"))["balance"] == 0
        assert (await land_quote(owner, offer["plot"]))["due"] == pytest.approx(quote["due"] + 30)

    def edit(plan):
        land_player_fixture(plan)
        instrument_land(
            plan,
            """
local original_changed=changed
changed=function(self,sender,event)
    original_changed(self,sender,event)
    if event.op=='owner' and event.old_owner=='p:0' and event.owner~='p:0' then
        local s=applied(self,settings(self))
        assert(math.abs(self.state['due:'..event.plot]-self:now()-s.notice_days*s.day)<0.000001,
            'pool purchase did not receive its initial notice period')
        self.state.test_result=1
    end
end
""",
        )

    state = asyncio.run(
        live_land_world(
            tmp_path, baked_plan, exercise, edit=edit, settings={"base.land_halving_days": 1e12}
        )
    )
    assert state["script_errors"] == 0 and land_probe_result(state) == 1


@pytest.mark.parametrize("discount", [0.5, 1])
def test_land_entry_permission_changes_retax_immediately(tmp_path, baked_plan, discount):
    async def exercise(owner, tenant):
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        assert (
            await owner.act("engine.plot_permissions", plot=lot["plot"], everyone=["run_scripts"])
        )["ok"]
        # Bulk payment uses cached tax, so a quote cannot mask a missing permission event.
        closed_bill = 733
        if discount == 0.5:
            other = next(row for row in await owned_land(owner) if row["plot"] != lot["plot"])
            closed_bill += (await land_quote(owner, other["plot"]))["bill"]
        paid = await owner.act("base.land_pay", amount=closed_bill)
        assert paid["ok"] and not paid.get("script_errors")
        closed = await land_quote(owner, lot["plot"])
        assert "closed" in closed["text"]
        assert closed["tax"] == pytest.approx(24.4001, abs=0.01)
        if discount == 0.5:
            assert closed["tax"] == pytest.approx(initial["tax"] * 2, abs=0.02)
            assert closed["due"] == pytest.approx(initial["due"] + 30)
        else:
            assert initial["bill"] == 0 and closed["bill"] > 0
            now = (await owner.request("look", limit=1))["step"] / 20
            assert now + 30 < closed["due"] <= now + 37
        assert (
            await owner.act(
                "engine.plot_permissions", plot=lot["plot"], everyone=["enter", "run_scripts"]
            )
        )["ok"]
        reopened = await land_quote(owner, lot["plot"])
        assert reopened["bill"] == initial["bill"]
        if discount == 0.5:
            assert reopened["due"] == closed["due"]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=land_player_fixture,
            settings={"base.land_open_discount": discount},
        )
    )
    assert state["script_errors"] == 0


@pytest.mark.parametrize("limited", [False, True])
def test_land_bulk_bill_pays_eighty_lots_without_reads_or_new_timers(tmp_path, baked_plan, limited):
    async def exercise(owner, tenant):
        await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 8)
        amount = next(
            int(event["text"].removeprefix("TEST_BULK_BILL "))
            for event in owner.events
            if event.get("text", "").startswith("TEST_BULK_BILL ")
        )
        assert amount > 80
        before = (await owner.act("engine.balance"))["balance"]
        result = await owner.act("base.land_pay", amount=amount)
        assert result["ok"] and not result.get("script_errors")
        assert (await owner.act("engine.balance"))["balance"] == before - (0 if limited else amount)
        if not limited:
            await owner.wait_until_step(100)

    def edit(plan):
        land_player_fixture(plan, cap=1 if limited else 1000000)
        plan["land"]["lots"] = [
            {"owner": 2, "at": [i * 72 + 8 + x * 16, 24 + j * 72 + y * 32]}
            for i in range(2)
            for j in range(5)
            for x in range(4)
            for y in range(2)
        ]
        plan["grants"] = [row for row in plan["grants"] if "plot_at" not in row["scope"]]
        instrument_land(
            plan,
            """
local original_boot=boot
boot=function(self)
    original_boot(self)
    if self.state.boot then return end
    local s=applied(self,settings(self))
    local total=0
    assert(#self:plots('p:2')==80)
    for _,id in self:plots('p:2') do total+=math.ceil(s.period_days*self.state['tax:'..id]) end
    assert(self:act('engine.notify',nil,{player='p:2',text='TEST_BULK_BILL '..total}).ok)
end
local original_read=read
read=function(self,id)
    assert(not self.state.test_bulk_running,'bulk payment read a plot record')
    self.state.test_reads=(self.state.test_reads or 0)+1
    return original_read(self,id)
end
local original_schedule=schedule
schedule=function(self,id,...)
    assert(not self.state.test_bulk_running,'bulk payment set a timer')
    return original_schedule(self,id,...)
end
local original_pay=pay
pay=function(self,sender,args,caller)
    local s=applied(self,settings(self))
    local before,timers={},{}
    for _,id in self:plots(caller) do
        before[id]=self.state['due:'..id]
        timers[id]=self.state['scheduled:'..id]
    end
    self.state.test_bulk_running=true
    original_pay(self,sender,args,caller)
    self.state.test_bulk_running=false
    for id,date in before do
        assert(self.state['due:'..id]==date+(if LIMITED then 0 else s.period_days*s.day),
            'bulk bill changed the wrong date')
        assert(self.state['scheduled:'..id]==timers[id],'bulk payment replaced an existing timer')
    end
    self.state.test_paid=true
end
local original_due=due
due=function(self,sender,id)
    local paid=self.state.test_paid and not LIMITED and self.state['tax:'..id]
    self.state.test_reads=0
    original_due(self,sender,id)
    assert(self.state.test_reads<=1,'one due timer read multiple records')
    if paid then
        assert(self.state['due:'..id]>self:now(),'early timer lost the paid bill date')
        self.state.test_replanned=(self.state.test_replanned or 0)+1
        self.state.test_result=-self.state.test_replanned
    end
end
""".replace("LIMITED", "true" if limited else "false"),
        )

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=edit,
            settings={"base.land_notice_days": 4, "base.land_period_days": 6},
        )
    )
    assert state["script_errors"] == 0
    payments = [row for row in land_events(tmp_path) if row.get("name") == "payment"]
    assert len(payments) == (0 if limited else 1)
    if not limited:
        assert payments[0]["to"] == "p:0" and payments[0]["amount"] > 80
        assert land_probe_result(state) == -80


def test_returned_aquarium_is_data_until_placed_again(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        await owner.wait_until_step(12)
        inventory = (await owner.act("engine.inventory"))["inventory"]
        stored = {}
        for handle in inventory:
            obj = await owner.request("inspect", target=handle)
            stored[obj["says"]["name"]] = handle
        school = stored["California-coast marine life"]
        tank = stored["JQ Cafe aquarium"]
        assert (await owner.act("engine.place_existing", tank, position=[16, 44, 0.85]))["ok"]
        assert (await owner.act("engine.place_existing", school, position=[16, 44, 0]))["ok"]
        step = (await owner.request("look", limit=1))["step"]
        await owner.wait_until_step(step + 8)

    def edit(plan):
        for row in plan["objects"]:
            if row["key"] in {"cafe.tank", "cafe.school"}:
                row["owner"] = 2
                row["at"][:2] = [29, 40]
        script = next(row for row in plan["scripts"] if row["key"] == "land")
        script["source"] = """
return {kind='world',on={
 ['base.start']=function(self) self:after(0.2,'base.land_tick') end,
 ['base.land_tick']=function(self)
    for _,id in self:plots() do
        local p=self:plot(id)
        if p.bounds[1]==24 and p.bounds[2]==24 then
            assert(self:act('engine.abandon_plot',nil,{plot=id}).ok)
        end
    end
 end}}
"""

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=edit))
    assert state["script_errors"] == 0
    rows = land_events(tmp_path)
    swimming = [row for row in rows if row.get("name") == "aq.swim"]
    placed = [row for row in rows if row.get("name") == "engine.place_existing"]
    returned = next(row for row in rows if row.get("name") == "engine.abandon_plot")
    assert len(placed) == 2 and swimming
    assert not any(returned["step"] < row["step"] < placed[-1]["step"] for row in swimming)
    assert any(row["step"] > placed[-1]["step"] for row in swimming)


def test_land_join_exempt_pieces_starts_a_fresh_notice_period(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        lot = (await owned_land(owner))[0]
        initial = await land_quote(owner, lot["plot"])
        assert initial["bill"] > 0
        split = await owner.act("engine.split_plot", plot=lot["plot"], x=lot["bounds"][0] + 8)
        assert split["ok"]
        for plot in split["plots"]:
            assert (await land_quote(owner, plot))["bill"] == 0
        before = (await owner.request("look", limit=1))["step"] / 20
        assert (await owner.act("engine.join_plots", plots=split["plots"]))["ok"]
        joined = await land_quote(owner, split["plots"][0])
        after = (await owner.request("look", limit=1))["step"] / 20
        assert joined["bill"] == initial["bill"]
        assert before + 7 <= joined["due"] <= after + 7
        assert joined["due"] > initial["due"]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=land_player_fixture,
            settings={"base.land_exempt_value": 2000},
        )
    )
    assert state["script_errors"] == 0


def test_plot_changed_dispatches_to_land_and_lease_but_not_build_only(tmp_path, baked_plan):
    def edit(plan):
        lease_fixture(plan)
        # Recipients stay placed when the target plot is abandoned.
        next(row for row in plan["objects"] if row["key"] == "test.lease")["at"] = [12, 23, 0]
        model = next(row for row in plan["models"] if row["key"] == "test_lease").copy()
        model.update(key="test_builder", script="builder")
        plan["models"].append(model)
        obj = next(row for row in plan["objects"] if row["key"] == "test.lease").copy()
        obj.update(key="test.builder", model="test_builder")
        plan["objects"].append(obj)
        for script, obj_key, rights in (
            ("lease", "test.lease", ["land_return"]),
            ("builder", "test.builder", ["land_build"]),
        ):
            plan["grants"].append(
                {
                    "issuer": 0,
                    "holder": {"script": script, "on": obj_key},
                    "scope": {"all_land": True},
                    "rights": rights,
                    "cap": 0,
                    "period_s": 0,
                    "expires_s": 31536000,
                }
            )
        lease = next(row for row in plan["scripts"] if row["key"] == "lease")
        observer = """
        ['base.plot_changed']=function(self,_,event)
            assert(event.owner=='p:2' or event.owner=='p:3' or event.owner=='p:0')
            assert(event.old_owner=='p:2' or event.old_owner=='p:3')
            self:act('engine.edit_text',self.handle,{text={writing=string.format(
                'LEASE_EVENT %s %d %d %s %s %g %g',event.op,event.plot,event.other,
                event.owner,event.old_owner,event.area,event.other_area)}})
        end,
"""
        lease["source"] = lease["source"].replace("    on={", "    on={" + observer)
        plan["scripts"].append(
            {
                **lease,
                "key": "builder",
                "source": """return {kind='instance',slots={'build'},on={
                ['base.plot_changed']=function(self)
                    error('build-only script received plot event')
                end
            }}""",
            }
        )
        plan["bootstrap"] = [
            row for row in plan["bootstrap"] if row["target"] in {"world", "test.lease"}
        ]

    probe = """
local original_changed=changed
changed=function(self,sender,event)
    original_changed(self,sender,event)
    self.state.test_events=(self.state.test_events or 0)+1
    self:act('engine.edit_text',self.handle,{text={writing=string.format(
        'LAND_EVENT %s %d %d %s %s %g %g',event.op,event.plot,event.other,
        event.owner,event.old_owner,event.area,event.other_area)}})
end
local original_tick=tick
tick=function(self)
    original_tick(self)
    if self.state.boot then return end
    local stage=self.state.test_stage or 0
    if stage==0 then
        local id=self:plots('p:2')[1]
        local plot=self:plot(id)
        self.state.test_parent=id
        local result=self:act('engine.split_plot',nil,{plot=id,x=plot.bounds[1]+4})
        assert(result.ok)
        self.state.test_child=result.plots[2]
    elseif stage==1 then
        assert(self:act('engine.join_plots',nil,{plots={self.state.test_parent,self.state.test_child}}).ok)
    elseif stage==2 then
        local offer=self:act('engine.offer_plot',nil,{plot=self.state.test_parent,price=0})
        assert(offer.ok)
        assert(self:act('engine.accept',nil,{offer=offer.offer,max_price=0,beneficiary='p:3',payer='p:3'}).ok)
    elseif stage==3 then
        assert(self:act('engine.abandon_plot',nil,{plot=self.state.test_parent}).ok)
    elseif stage==4 then
        assert(self.state.test_events==4,'land did not receive exactly four events')
        self.state.test_result=4
    end
    self.state.test_stage=stage+1
end
"""
    # Let the town finish dispatching its startup events before the four land changes.
    state = land_world(tmp_path, baked_plan, probe=probe, edit=edit, steps=120)
    assert land_probe_result(state) == 4
    writing = [
        row["args"]["text"]["writing"]
        for row in land_events(tmp_path)
        if row.get("name") == "engine.edit_text"
    ]
    land = [line.removeprefix("LAND_EVENT ") for line in writing if line.startswith("LAND_EVENT ")]
    lease = [
        line.removeprefix("LEASE_EVENT ") for line in writing if line.startswith("LEASE_EVENT ")
    ]
    assert land == lease and len(land) == 4
    parsed = [line.split() for line in land]
    parent, child = parsed[0][1:3]
    assert parsed == [
        ["split", parent, child, "p:2", "p:2", "128", "384"],
        ["join", parent, child, "p:2", "p:2", "128", "384"],
        ["owner", parent, "0", "p:3", "p:2", "512", "0"],
        ["owner", parent, "0", "p:0", "p:3", "512", "0"],
    ]


def test_newly_surveyed_pool_lots_reach_land_and_lease(tmp_path, baked_plan):
    def edit(plan):
        lease_fixture(plan)
        next(row for row in plan["objects"] if row["key"] == "test.lease")["at"] = [12, 23, 0]
        plan["grants"].append(
            {
                "issuer": 0,
                "holder": {"script": "lease", "on": "test.lease"},
                "scope": {"all_land": True},
                "rights": ["land_return"],
                "cap": 0,
                "period_s": 0,
                "expires_s": 31536000,
            }
        )
        for row in plan["balances"]:
            if row["holder"] == "p:2":
                row["amount"] = 1000000
        for row in plan["grants"]:
            if row["issuer"] == 2 and "spend" in row["rights"]:
                row["cap"] = 1000000
        lease = next(row for row in plan["scripts"] if row["key"] == "lease")
        lease["source"] = lease["source"].replace(
            "    on={",
            """    on={
        ['base.plot_changed']=function(self,_,event)
            if event.owner=='p:0' and event.old_owner=='p:0' then
                assert(event.op=='owner' and event.other==0 and event.other_area==0)
                assert(event.area==512)
                self:act('engine.edit_text',self.handle,{text={writing='LEASE_POOL '..event.plot}})
            end
        end,
""",
        )
        plan["bootstrap"] = [
            row for row in plan["bootstrap"] if row["target"] in {"world", "test.lease"}
        ]

    probe = """
local original_changed=changed
changed=function(self,sender,event)
    original_changed(self,sender,event)
    if event.owner=='p:0' and event.old_owner=='p:0' then
        local id=event.plot
        assert(self:plot(id).owner=='p:0')
        assert(not self.state['due:'..id],'pool lot got a tax timer')
        self.state.test_new=(self.state.test_new or 0)+1
        self:act('engine.edit_text',self.handle,{text={writing='LAND_POOL '..id}})
    end
end
local original_tick=tick
tick=function(self)
    original_tick(self)
    if self.state.boot or self.state.test_done then return end
    if (self.state.test_new or 0)>=8 then
        local s=applied(self,settings(self))
        local total,pool={street=0,back=0},{street=0,back=0}
        for _,id in self:plots() do
            local plot=read(self,id)
            if plot then
                local class=self.state['class:'..id]
                total[class]+=value(plot,s)
                if plot.owner=='p:0' then pool[class]+=value(plot,s) end
            end
        end
        for _,class in {'street','back'} do
            assert(math.abs(total[class]-self.state['sum_v:'..class])<0.000001)
            assert(math.abs(pool[class]-self.state['pool_v:'..class])<0.000001)
        end
        self.state.test_done=true
        self.state.test_result=8
    else
        local id=self.state['offered:street:1']
        assert(id,'no street lot on offer')
        assert(self:act('engine.accept',nil,{offer=self.state['offer:'..id],
            max_price=self.state['price:'..id],beneficiary='p:2',payer='p:2'}).ok)
    end
end
"""
    state = land_world(tmp_path, baked_plan, edit=edit, probe=probe, steps=30)
    assert land_probe_result(state) == 8
    writing = [
        row["args"]["text"]["writing"]
        for row in land_events(tmp_path)
        if row.get("name") == "engine.edit_text"
    ]
    land = [line.removeprefix("LAND_POOL ") for line in writing if line.startswith("LAND_POOL ")]
    lease = [line.removeprefix("LEASE_POOL ") for line in writing if line.startswith("LEASE_POOL ")]
    assert land == lease and len(land) == 8


def test_land_offer_limit_changes_cancel_and_reopen_quotes(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        initial = (await owner.act("engine.offers"))["offers"]
        assert len([offer for offer in initial if "plot" in offer]) == 4
        assert (await owner.act("engine.world_setting", values={"base.land_on_offer": 0}))["ok"]
        await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 8)
        assert not any("plot" in offer for offer in (await owner.act("engine.offers"))["offers"])
        assert not (await owner.request("inspect", target="land", for_sale=True))["land"]
        assert (await owner.act("engine.world_setting", values={"base.land_on_offer": 2}))["ok"]
        await owner.wait_until_step((await owner.request("look", limit=1))["step"] + 8)
        reopened = (await owner.act("engine.offers"))["offers"]
        assert len([offer for offer in reopened if "plot" in offer]) == 4
        lots = (await owner.request("inspect", target="land", for_sale=True))["land"]
        assert sum(lot["fronts"] == "street" for lot in lots) == 2
        assert sum(lot["fronts"] != "street" for lot in lots) == 2

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=lambda plan: land_player_fixture(plan, architect=True),
            settings={"base.land_notice_days": 0.1, "base.land_exempt_value": 100000},
        )
    )
    assert state["script_errors"] == 0


def test_native_bad_inputs_return_signatures_without_changing_money_or_grants(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        owner_balance = (await owner.act("engine.balance"))["balance"]
        tenant_balance = (await tenant.act("engine.balance"))["balance"]
        grants = await owner.request("inspect", target="grants")
        given = {row["id"] for row in grants["given"]}
        invalid = [
            ("engine.pay", {"to": "p:3", "amount": amount}) for amount in (-1, 0.5, True, 1 << 63)
        ]
        invalid.extend(
            [
                ("engine.pay", {"to": "p:3"}),
                ("engine.pay", {"to": "p:3", "amount": 1, "unexpected": True}),
                (
                    "engine.grant",
                    {
                        "holder": "p:3",
                        "scope": {"account": "p:2"},
                        "rights": [],
                        "cap": 10,
                    },
                ),
                (
                    "engine.grant",
                    {
                        "holder": "p:3",
                        "scope": {"owned_on_plot": {"owner": "p:2"}},
                        "rights": ["use"],
                    },
                ),
                ("engine.group_create", {"name": " \t"}),
            ]
        )
        for action, arguments in invalid:
            result = await owner.act(action, **arguments)
            assert result["ok"] is False and result["error"] == "bad_input", result
            assert result["signature"].startswith(action + "(") and result["problem"], result
        assert (await owner.act("engine.balance"))["balance"] == owner_balance
        assert (await tenant.act("engine.balance"))["balance"] == tenant_balance
        assert {
            row["id"] for row in (await owner.request("inspect", target="grants"))["given"]
        } == given
        assert (await owner.act("engine.pay", to="p:3", amount=1))["ok"]
        assert (await owner.act("engine.balance"))["balance"] == owner_balance - 1
        assert (await tenant.act("engine.balance"))["balance"] == tenant_balance + 1

    state = asyncio.run(live_land_world(tmp_path, baked_plan, exercise, edit=land_player_fixture))
    assert state["script_errors"] == 0


def sandbox_fixture(plan, *, count=1):
    plan["bootstrap"] = [row for row in plan["bootstrap"] if row["target"] == "world"]
    plan["world_settings"]["base.stakes"] = False
    next(row for row in plan["balances"] if row["holder"] == "p:2")["amount"] = 0
    model = next(row for row in plan["models"] if row["key"] == "chair").copy()
    model.update(key="sandbox_fixture", text={"name": "Sandbox test goods"}, author=2)
    plan["models"].append(model)
    template = next(row for row in plan["objects"] if row["model"] == "chair")
    for i in range(count):
        plan["objects"].append(
            {
                **template,
                "key": f"sandbox.test.{i}",
                "model": "sandbox_fixture",
                "owner": 2,
                "at": [12 + i % 6, 62 + i // 6, 0],
                "rotation": [0, 0, 0, 1],
                "flags": ["static"],
            }
        )
    for key, at in (("resident.mira", [12, 58, 0]), ("resident.sol", [20, 58, 0])):
        body = next(row for row in plan["objects"] if row["key"] == key)
        body["at"], body["rotation"] = at, [0, 0, 0, 1]


async def sandbox_goods(player):
    view = await player.request("look", limit=1000)
    return next(
        row
        for row in view["things"] + view["far"]
        if row.get("says", {}).get("name") == "Sandbox test goods"
    )


def test_sandbox_build_is_public_but_other_pool_land_is_not(tmp_path, baked_plan):
    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        goods = await sandbox_goods(owner)
        for position in ([20, 74, 0], [30, 74, 0]):
            created = await owner.act("engine.create", model=goods["model"], position=position)
            assert created["ok"] and created["created"], created
            item = await owner.request("inspect", target=created["created"][0])
            lot = await owner.request("inspect", target=f"plot:{item['plot']}")
            assert lot["owner"] == "p:0" and lot["open"] and lot["build_open"]
            assert "for_sale" not in lot
        refused = await owner.act("engine.create", model=goods["model"], position=[44, 74, 0])
        assert not refused["ok"] and refused["denied"]["need"] == "build", refused
        assert (await owner.act("engine.balance"))["balance"] == 0
        offers = (await owner.act("engine.offers"))["offers"]
        assert any("plot" in row for row in offers)
        for row in offers:
            if "plot" in row:
                lot = await owner.request("inspect", target=f"plot:{row['plot']}")
                assert not lot["build_open"]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=sandbox_fixture,
            settings={"base.land_notice_days": 1000},
        )
    )
    assert state["script_errors"] == 0


def test_sandbox_returns_aged_goods_to_current_owner_in_bounded_runs(tmp_path, baked_plan):
    count = 51

    async def exercise(owner, tenant):
        await owner.wait_until_step(40)
        original = await sandbox_goods(owner)
        item = await owner.request("inspect", target=original["h"])
        assert (await owner.act("engine.give", original["h"], recipient="p:3"))["ok"]
        assert (
            await tenant.act("engine.place_existing", original["h"], position=item["position"])
        )["ok"]
        await owner.wait_until_step(160)
        created = await owner.act("engine.create", model=original["model"], position=[20, 80, 0])
        assert created["ok"], created
        young = created["created"][0]
        await owner.wait_until_step(200)
        owner_inventory = (await owner.act("engine.inventory"))["inventory"]
        tenant_inventory = (await tenant.act("engine.inventory"))["inventory"]
        assert original["h"] in tenant_inventory and original["h"] not in owner_inventory
        assert len(owner_inventory) == count - 1
        assert young not in owner_inventory
        current = await owner.request("inspect", target=young)
        assert current["parent"] is None and current["position"] == [20, 80, 0]

    state = asyncio.run(
        live_land_world(
            tmp_path,
            baked_plan,
            exercise,
            edit=lambda plan: sandbox_fixture(plan, count=count),
            settings={
                "base.land_notice_days": 1000,
                "base.sandbox_hours": 5 / 3600,
                "base.sandbox_sweep_seconds": 1,
            },
        )
    )
    assert state["script_errors"] == 0
    returned = [row for row in land_events(tmp_path) if row.get("name") == "engine.return"]
    assert len(returned) == count
    by_handler = {}
    for row in returned:
        by_handler[row["cause"]] = by_handler.get(row["cause"], 0) + 1
    assert max(by_handler.values()) <= 50
    assert len(by_handler) >= 2


def test_joined_player_can_build_sell_and_rejoin_after_restore(tmp_path, baked_plan):
    from aiohttp.test_utils import TestClient, TestServer
    from game_restart_live import Native

    from gateway import cli
    from gateway.authoring import Authoring
    from gateway.credentials import read_key_file
    from gateway.http import create_app
    from gateway.session import Session, Sessions

    private_key = tmp_path / "newcomer.key"
    joined = {}

    async def exercise(owner, tenant):
        await wait_for_land_rules(owner)
        model = (await sandbox_goods(owner))["model"]
        sessions = Sessions(owner.url)
        async with TestClient(TestServer(create_app(sessions, Authoring()))) as client:
            address = str(client.make_url("/")).rstrip("/")
            result = await cli.run(
                cli.parser().parse_args(
                    ["--gateway", address, "join", "New builder", "--key-file", str(private_key)]
                )
            )
            assert result == {"player": "p:9", "key_file": str(private_key)}
            assert private_key.stat().st_mode & 0o777 == 0o600
            session = await sessions.get(read_key_file(private_key))
            joined.update(player=result["player"], body=session.welcome["body"])
            observed = await cli.run(
                cli.parser().parse_args(
                    ["--gateway", address, "--key-file", str(private_key), "look"]
                )
            )
            assert math.dist(observed["self"]["at"], [0, 0, 0]) < 0.1
            # A newcomer arrives beside the port and can see where they are.
            assert any(row.get("says", {}).get("name") == "Port Zero" for row in observed["things"])
            # The start file's join settings pay 1000 and make each newcomer an architect.
            assert (await session.tool("do", {"action": "engine.balance"}))["balance"] == 1000
            # The start file's models are the public library a newcomer may place.
            library = await session.tool("inspect", {"target": "models", "limit": 100})
            names = {row.get("name") for row in library["models"]}
            assert "Monorail port" in names and library["next_cursor"] is None
            assert not any(row.get("private") for row in library["models"])
            moved = await cli.run(
                cli.parser().parse_args(
                    [
                        "--gateway",
                        address,
                        "--key-file",
                        str(private_key),
                        "do",
                        "base.move_to",
                        "--args",
                        '{"point":[1,0,0]}',
                    ]
                )
            )
            assert moved["ok"] and moved["effect"] == "started"
            created = await session.tool(
                "do",
                {"action": "engine.create", "args": {"model": model, "position": [20, 74, 0]}},
            )
            assert created["ok"], created
            goods = created["created"][0]
            offered = await session.tool(
                "do", {"action": "engine.offer", "target": goods, "args": {"price": 37}}
            )
            assert offered["ok"], offered
            previous = (await owner.act("engine.balance"))["balance"]
            bought = await owner.act("engine.accept", offer=offered["offer"], max_price=37)
            assert bought["ok"], bought
            assert (await session.tool("do", {"action": "engine.balance"}))["balance"] == 1037
            assert (await owner.act("engine.balance"))["balance"] == previous - 37
            # As an architect, the newcomer changes what the next newcomer receives.
            configured = await session.tool(
                "do",
                {
                    "action": "engine.world_setting",
                    "args": {"values": {"base.join_money": 5, "base.join_architect": False}},
                },
            )
            assert configured["ok"], configured
            assert (await owner.request("inspect", target=goods))["owner"] == "p:2"
            duplicate_path = tmp_path / "duplicate.key"
            refused = await cli.run(
                cli.parser().parse_args(
                    [
                        "--gateway",
                        address,
                        "join",
                        "  NEW BUILDER  ",
                        "--key-file",
                        str(duplicate_path),
                    ]
                )
            )
            assert refused == {"error": "name_taken"}
            assert not duplicate_path.exists()

    def edit(plan):
        sandbox_fixture(plan)
        next(row for row in plan["balances"] if row["holder"] == "p:2")["amount"] = 1000

    state = asyncio.run(
        live_land_world(
            tmp_path, baked_plan, exercise, edit=edit, settings={"base.land_notice_days": 1000}
        )
    )
    assert state["script_errors"] == 0

    async def restored():
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            number = listener.getsockname()[1]
        args = SimpleNamespace(
            server=ROOT / ".build/release/amb-server",
            plan=tmp_path / "plan.json",
            config=ROOT / "config.toml",
            profile="development",
            port=number,
        )
        native = Native(args, tmp_path / "world", tmp_path, "resumed")
        await native.start()
        sessions = Sessions(f"ws://127.0.0.1:{number}/ws")
        try:
            player = await sessions.get(read_key_file(private_key))
            assert player.welcome["player"] == joined["player"]
            assert player.welcome["body"] == joined["body"]
            assert (await player.tool("do", {"action": "engine.balance"}))["balance"] == 1037
            newcomer = Session(sessions.url, "", "second")
            try:
                await newcomer.join("Next builder")
                assert newcomer.welcome["player"] == "p:10"
                observed = await newcomer.tool("look", {})
                assert math.dist(observed["self"]["at"], [0, 0, 0]) < 0.1
                assert (await newcomer.tool("do", {"action": "engine.balance"}))["balance"] == 5
                denied = await newcomer.tool(
                    "do",
                    {"action": "engine.world_setting", "args": {"values": {"base.join_money": 0}}},
                )
                assert not denied["ok"] and denied["denied"]["need"] == "architect", denied
                moved = await newcomer.tool(
                    "do", {"action": "base.move_to", "args": {"point": [-1, 0, 0]}}
                )
                assert moved["ok"] and moved["effect"] == "started"
            finally:
                await newcomer.close()
        finally:
            await sessions.close()
            await native.stop()

    asyncio.run(restored())


def test_look_stays_within_its_byte_budget(tmp_path, baked_plan):
    """Agents read a look every turn; v1 lost runs to oversized observations."""
    sizes = {}

    async def exercise(owner, tenant):
        view = await owner.request("look")
        sizes["first"] = len(json.dumps(view, separators=(",", ":")))
        sizes["things"] = len(view["things"])

    asyncio.run(live_land_world(tmp_path, baked_plan, exercise, ordinary=False))
    print("look bytes", sizes)
    assert sizes["things"] > 10
    assert sizes["first"] < 12000
