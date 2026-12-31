"""Compare the RM820 English primary display to the reviewed guest frame."""
from pathlib import Path
import sys
from PIL import Image, ImageChops

REGIONS = {
    "welcome": (28, 93, 560, 245),
    "branding": (25, 274, 430, 347),
    "prompt": (22, 380, 318, 440),
    "emergency call": (50, 1196, 350, 1252),
    "get started": (414, 1196, 710, 1252),
    "button borders": (26, 1172, 742, 1193),
}


def check_primary(path):
    with Image.open(Path(__file__).resolve().parents[1] / "screen-70.png") as original:
        ref = original.convert("L")
    with Image.open(path) as frame:
        actual = frame.convert("L")
    if actual.size != ref.size:
        raise SystemExit("Incorrect primary framebuffer dimensions")
    failures = []
    for name, box in REGIONS.items():
        def mask(img):
            return img.crop(box).point(lambda p: 255 if p >= 140 else 0)
        expected, seen = mask(ref), mask(actual)
        overlap = ImageChops.darker(expected, seen).histogram()[255]
        union = ImageChops.lighter(expected, seen).histogram()[255]
        score = overlap / max(1, union)
        if score < 0.80:
            failures.append(f"{name} ({score:.0%})")
    if failures:
        raise SystemExit("Primary OOBE mismatch in " + ", ".join(failures))
    print("Primary RM820 welcome page and both button labels match")


if __name__ == "__main__":
    check_primary(sys.argv[1])
