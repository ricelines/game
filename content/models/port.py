from build123d import Align, Box

MATERIAL = "base.stone"


def build(params):
    """A monorail stop: a raised platform under a roof on four posts."""
    pieces = [
        Box(24, 6, 0.3, align=(Align.CENTER, Align.CENTER, Align.MIN)),
        Box(24, 6, 0.2, align=(Align.CENTER, Align.CENTER, Align.MIN)).translate((0, 0, 3.3)),
    ]
    for x in (-11.5, 11.5):
        for y in (-2.5, 2.5):
            pieces.append(
                Box(0.3, 0.3, 3.0, align=(Align.CENTER, Align.CENTER, Align.MIN)).translate(
                    (x, y, 0.3)
                )
            )
    return pieces[0].fuse(*pieces[1:])
