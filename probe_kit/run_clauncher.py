"""Wrapper: uruchamia uniwersalny launcher z dowolnego katalogu.

    python tools/run_clauncher.py --help
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from clauncher.main import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
