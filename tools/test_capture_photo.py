import base64
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from capture_photo import decode_image_block


def test_decode_image_block_roundtrip():
    original = b"\xff\xd8\xff\xe0" + b"fake jpeg bytes " * 4 + b"\xff\xd9"
    encoded = base64.b64encode(original).decode("ascii")
    # Simulate the firmware's 64-char-per-line chunking.
    lines = [encoded[i:i + 64] for i in range(0, len(encoded), 64)]

    assert len(lines) > 1  # sanity check this test actually exercises multi-line joining
    result = decode_image_block(lines)

    assert result == original
