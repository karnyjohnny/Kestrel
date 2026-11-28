"""Wrapper mostu JSON-liniowego:  python tools/run_helper.py"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from clauncher.helper import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
