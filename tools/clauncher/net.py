"""Minimal HTTP helper — standard library only.

Celowo bez httpx/requests: ten moduł ma być łatwy do przełożenia na C (curl lub
własny klient TLS). Zachowuje dokładnie te same profile nagłówków co warstwa
`src/session/http.rs` w kliencie Rust.

WYNIKI NIE SĄ REDAGOWANE — to baza diagnostyczna. Pliki stanu są w
`tools/clauncher/state/` (gitignored).
"""

from __future__ import annotations

import base64
import json
import os
import time
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping

USER_AGENT = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36"
)

DEVICE_AUTHORIZE_URL = "https://login.nvidia.com/device/authorize"
TOKEN_URL = "https://login.nvidia.com/token"
CLIENT_TOKEN_URL = "https://login.nvidia.com/client_token"
CM_BASE = "https://prod.cloudmatchbeta.nvidiagrid.net/"
GRAPHQL_URL = "https://games.geforce.com/graphql"

DEFAULT_IDP_ID = "PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg"
STEAM_DECK_CLIENT_ID = "q61ddeJrVt7O90Nl-P-N7I36yctih4Ml6FyXLrb6j-U"
LCARS_CLIENT_ID = "ec7e38d4-03af-4b58-b131-cfb0495903ab"
SCOPES = "openid consent email tk_client age"
GFN_CLIENT_VERSION = "2.0.87.131"

DEFAULT_TIMEOUT = 30.0

# Opcjonalny pełny zrzut HTTP do pliku diagnostycznego (stan launchera,
# gitignored). Ustaw CLAUNCHER_HTTP_TRACE=0, aby wyłączyć.
TRACE_ENABLED = os.environ.get("CLAUNCHER_HTTP_TRACE", "1") != "0"
_TRACE_FILE = os.environ.get(
    "CLAUNCHER_HTTP_TRACE_FILE",
    str(Path(__file__).resolve().parent / "state" / "http_trace.jsonl"),
)


def _trace(record: dict[str, Any]) -> None:
    if not TRACE_ENABLED:
        return
    try:
        target = Path(_TRACE_FILE)
        target.parent.mkdir(parents=True, exist_ok=True)
        record["t"] = time.time()
        with target.open("a", encoding="utf-8") as handle:
            handle.write(json.dumps(record, ensure_ascii=False) + "\n")
    except OSError:
        pass


def _body_text(body: bytes | None) -> str:
    if not body:
        return ""
    try:
        return body.decode("utf-8")
    except UnicodeDecodeError:
        return base64.b64encode(body).decode("ascii")


@dataclass
class HttpResponse:
    status: int
    headers: dict[str, str]
    body: bytes

    @property
    def text(self) -> str:
        return self.body.decode("utf-8", errors="replace")

    @property
    def ok(self) -> bool:
        return 200 <= self.status < 300

    def json(self) -> Any:
        return json.loads(self.text)


def _base_headers() -> dict[str, str]:
    return {
        "accept": "application/json, text/plain, */*",
        "user-agent": USER_AGENT,
        "origin": "https://play.geforcenow.com",
        "referer": "https://play.geforcenow.com/",
    }


def device_headers(device_id: str) -> dict[str, str]:
    """Profil BROWSER używany przez device flow."""
    headers = _base_headers()
    headers.update(
        {
            "nv-client-id": STEAM_DECK_CLIENT_ID,
            "nv-client-streamer": "WEBRTC",
            "nv-client-type": "BROWSER",
            "nv-client-platform-name": "browser",
            "nv-browser-type": "CHROME",
            "nv-device-os": "WINDOWS",
            "nv-device-type": "DESKTOP",
            "nv-device-make": "UNKNOWN",
            "nv-device-model": "UNKNOWN",
            "content-type": "application/x-www-form-urlencoded; charset=UTF-8",
            "x-device-id": device_id,
        }
    )
    return headers


def native_headers(service_token: str, device_id: str) -> dict[str, str]:
    """Profil NATIVE (CloudMatch). Uwaga na content-type: text/plain mimo JSON."""
    headers = _base_headers()
    headers.update(
        {
            "content-type": "text/plain",
            "nv-client-id": LCARS_CLIENT_ID,
            "nv-client-streamer": "NVIDIA-CLASSIC",
            "nv-client-type": "NATIVE",
            "nv-client-version": GFN_CLIENT_VERSION,
            "nv-device-os": "WINDOWS",
            "nv-device-type": "DESKTOP",
            "nv-device-make": "UNKNOWN",
            "nv-device-model": "UNKNOWN",
            "authorization": f"GFNJWT {service_token}",
            "x-device-id": device_id,
        }
    )
    return headers


def browser_headers(service_token: str, device_id: str, json_body: bool = True) -> dict[str, str]:
    """Profil BROWSER używany przez CloudMatch create i raporty reklam."""
    headers = _base_headers()
    headers.update(
        {
            "nv-client-id": LCARS_CLIENT_ID,
            "nv-client-streamer": "WEBRTC",
            "nv-client-type": "BROWSER",
            "nv-client-version": "2.0.90.141",
            "nv-browser-type": "CHROME",
            "nv-device-os": "WINDOWS",
            "nv-device-type": "DESKTOP",
            "nv-device-make": "GENERIC",
            "nv-device-model": "PC",
            "authorization": f"GFNJWT {service_token}",
            "x-device-id": device_id,
            "content-type": "application/json" if json_body else "text/plain",
        }
    )
    return headers


def graphql_headers(service_token: str, device_id: str) -> dict[str, str]:
    headers = native_headers(service_token, device_id)
    headers["content-type"] = "application/json"
    return headers


def bearer_headers(access_token: str) -> dict[str, str]:
    headers = _base_headers()
    headers["authorization"] = f"Bearer {access_token}"
    return headers


def form(data: Mapping[str, Any]) -> bytes:
    return urllib.parse.urlencode(data).encode("utf-8")


def request(
    method: str,
    url: str,
    headers: Mapping[str, str] | None = None,
    body: bytes | None = None,
    *,
    timeout: float = DEFAULT_TIMEOUT,
) -> HttpResponse:
    """Jedno wywołanie HTTP. Nie podąża za przekierowaniami automatycznie."""
    req = urllib.request.Request(url, data=body, headers=dict(headers or {}), method=method)
    _trace({
        "event": "http_request", "method": method, "url": url,
        "headers": dict(headers or {}), "body": _body_text(body),
    })
    try:
        with urllib.request.urlopen(req, timeout=timeout) as response:
            result = HttpResponse(
                status=response.status,
                headers={key: value for key, value in response.headers.items()},
                body=response.read(),
            )
    except urllib.error.HTTPError as error:
        result = HttpResponse(
            status=error.code,
            headers={key: value for key, value in error.headers.items()},
            body=error.read(),
        )
    _trace({
        "event": "http_response", "method": method, "url": url,
        "status": result.status, "headers": result.headers,
        "body": result.text,
    })
    return result


def json_request(
    method: str,
    url: str,
    headers: Mapping[str, str] | None = None,
    payload: Any | None = None,
    *,
    timeout: float = DEFAULT_TIMEOUT,
) -> HttpResponse:
    body = None
    if payload is not None:
        body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    return request(method, url, headers, body, timeout=timeout)
