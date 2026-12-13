#!/usr/bin/env python3
"""PC batch stress analyzer for embedded audio players."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from audio_stress.cli import main

if __name__ == "__main__":
    raise SystemExit(main())
