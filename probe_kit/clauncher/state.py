"""Trwały stan launchera (token, device id, ostatnia sesja).

Ścieżka: `GFN_SESSION_AUTH_DIR` albo `tools/clauncher/state/`. Katalog jest
gitignored — surowe tokeny nigdy nie trafiają do repozytorium.

Odpowiednik w C: trzy pliki JSON i `fopen/fread/fwrite`; nie potrzeba bazy danych.
"""

from __future__ import annotations

import json
import os
import uuid
from pathlib import Path
from typing import Any

_ROOT = Path(__file__).resolve().parent
STATE_DIR = Path(os.environ.get("GFN_SESSION_AUTH_DIR", _ROOT / "state"))

TOKEN_FILE = "token.json"
DEVICE_FILE = "device.json"
PENDING_FILE = "pending.json"
SESSION_FILE = "session.json"


def path(name: str) -> Path:
    return STATE_DIR / name


def ensure_dir() -> None:
    STATE_DIR.mkdir(parents=True, exist_ok=True)


def load(name: str, default: Any = None) -> Any:
    try:
        return json.loads(path(name).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {} if default is None else default


def save(name: str, value: Any) -> None:
    ensure_dir()
    path(name).write_text(json.dumps(value, indent=2, ensure_ascii=False), encoding="utf-8")


def remove(name: str) -> None:
    try:
        path(name).unlink()
    except OSError:
        pass


def device_id() -> str:
    data = load(DEVICE_FILE, {})
    value = data.get("device_id") if isinstance(data, dict) else None
    if isinstance(value, str) and value:
        return value
    value = str(uuid.uuid4())
    save(DEVICE_FILE, {"device_id": value})
    return value
