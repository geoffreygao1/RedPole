"""Interactive serial camera test tool for the XIAO ESP32S3 Sense.

Sends a capture command over serial, decodes the base64 JPEG the
firmware streams back, saves it under captures/, and opens it with
the OS default image viewer.
"""

import base64

START_MARKER = "===IMAGE_START==="
END_MARKER = "===IMAGE_END==="


def decode_image_block(lines):
    """Decode base64 text lines (as sent between START_MARKER and
    END_MARKER) into raw JPEG bytes."""
    b64_text = "".join(lines)
    return base64.b64decode(b64_text)
