from build123d import Align, Axis, Box, Compound, Face, Plane, Solid, Wire, fillet

MATERIAL = "base.concrete"
TERRAZZO = "dad6ba557d6119da7ecd390f420fee0a522086f2fd44ee01a37bdc29c5b25755"
BINDINGS = {
    "surface": {"albedo": TERRAZZO, "tile_m": 2.4, "relief_m": 0.001, "roughness": 0.65},
    # Light reflected off the continuously lit canopy fills the boarding area.
    "zone": {
        "priority": 1,
        "ambient": 64,
        "shape": {"kind": "box", "size": [24, 7.5, 5.8], "offset": [0, 0.75, 2.8]},
    },
}
PARTS = {}


def block(size, at):
    return Box(*size, align=(Align.CENTER, Align.CENTER, Align.MIN)).translate(at)


def prism(points, direction):
    return Solid.extrude(Face(Wire.make_polygon(points, close=True)), direction)


def build(params):
    """Port Zero: a monorail boarding platform beside the central guideway."""
    PARTS.clear()
    deck = Box(24, 7.5, 0.9, align=(Align.CENTER, Align.CENTER, Align.MIN)).translate((0, 0.75, 0))
    deck = fillet(deck.edges().filter_by(Axis.Z), 0.45)
    # Approach from the back of the platform, clear of the central guideway.
    ramp = prism([(2, -2.7, 0), (2, -2.7, 0.9), (2, -10, 0.025), (2, -10, 0)], (4, 0, 0))
    solids = [deck]

    def part(name, shape, material):
        # Part indices address solids, so each architectural component is one solid.
        assert len(shape.solids()) == 1, name
        PARTS[name] = {"solid": len(solids), "origin": [0, 0, 0], "material": material}
        if material == "base.concrete":
            PARTS[name]["bindings"] = {"surface": BINDINGS["surface"]}
        solids.append(shape if name == "approach_ramp" else shape.translate((0, 0, 0.6)))

    part("approach_ramp", ramp, "base.concrete")

    # Rear pylons free the whole front edge. Forks visibly carry the cantilever.
    for index, x in enumerate((-8, 0, 8)):
        column = block((0.34, 0.46, 4.25), (x, -2.15, 0.3))
        for end_y in (-2.8, 2.8):
            start = (x, -2.15, 3.05)
            vector = (0, end_y + 2.15, (4.5 if end_y < 0 else 4.78) - start[2])
            length = sum(v * v for v in vector) ** 0.5
            brace = Solid.make_cylinder(0.095, length, Plane(origin=start, z_dir=vector))
            column = column.fuse(brace)
        part(f"pylon_{index}", column, "base.steel")

    # Seven separated roof cassettes: pale upper skin, dark exposed edge and ribs.
    for index in range(7):
        x = -12 + index * (24 / 7)
        profile = [(x, -3.1, 4.65), (x, 2.75, 4.95), (x, 3.3, 4.82), (x, -3.1, 4.48)]
        part(f"roof_{index}", prism(profile, (24 / 7 - 0.06, 0, 0)), "base.ceramic")
        rib = prism(
            [(x, -2.85, 4.52), (x, 3.1, 4.83), (x, 2.7, 4.56), (x, -2.85, 4.22)],
            (0.09, 0, 0),
        )
        part(f"rib_{index}", rib, "base.steel")
        # A level opal face under each tapered cassette casts onto the boarding deck.
        cx = x + (24 / 7 - 0.06) / 2
        face_z = 4.39
        shoe = prism(
            [
                (cx - 0.12, -2.25, face_z + 0.03),
                (cx - 0.12, 2.45, face_z + 0.03),
                (cx - 0.12, 2.45, 4.78),
                (cx - 0.12, -2.25, 4.55),
            ],
            (0.24, 0, 0),
        )
        part(f"led_channel_{index}", shoe, "base.aluminium")
        name = f"platform_light_{index}"
        part(name, block((0.2, 4.7, 0.03), (cx, 0.1, face_z)), "base.ceramic")
        PARTS[name]["bindings"] = {
            "render": [{"term": 1, "property": "emission"}],
            "light": {
                "site": [cx, 0.1, face_z + 0.58],
                "color": [0.91, 0.96, 1],
                "range": 15,
                "intensity": 620,
            },
        }
    part("rear_spine", block((23.7, 0.18, 0.24), (0, -2.15, 4.35)), "base.steel")
    part("front_fascia", block((23.8, 0.1, 0.12), (0, 3.12, 4.72)), "base.aluminium")

    # Low rear screens leave a generous, unobstructed concourse.
    for index, x in enumerate((-5, 8.5)):
        bench = block((3.2, 0.65, 0.12), (x, -1.4, 0.78))
        for dx in (-1.25, 1.25):
            bench = bench.fuse(block((0.12, 0.55, 0.48), (x + dx, -1.4, 0.3)))
        part(f"bench_{index}", bench, "base.aluminium")
        if x < 0:
            part(f"screen_{index}", block((5.5, 0.07, 1.9), (x, -2.7, 0.65)), "base.glass")
    for index, x in enumerate((-7.5, 7.5)):
        part(f"platform_edge_{index}", block((8.4, 0.12, 0.012), (x, 4.15, 0.3)), "base.plastic")

    # The landmark rises above the roof. Solid numerals need no viewer-only labels.
    marker = block((2.75, 0.36, 7.4), (-10.1, -1.5, 0.3))
    part("marker", marker, "base.steel")
    for index, x in enumerate((-10.75, -9.45)):
        outside = Box(1.05, 0.16, 1.75)
        outside = fillet(outside.edges().filter_by(Axis.Y), 0.28)
        inside = Box(0.61, 0.3, 1.3)
        inside = fillet(inside.edges().filter_by(Axis.Y), 0.18)
        ring = outside - inside
        for side in (-1, 1):
            numeral = ring.translate((x, -1.5 + side * 0.25, 6.35))
            name = f"zero_{index}_{'front' if side > 0 else 'back'}"
            part(name, numeral, "base.ceramic")
            PARTS[name]["bindings"] = {"render": [{"term": 0.55, "property": "emission"}]}
    part("marker_band", block((2.75, 0.4, 0.09), (-10.1, -1.5, 5.25)), "base.plastic")
    return Compound(children=solids)
