"""NVIDIA OAuth device flow, odświeżanie tokenu i wyciąganie service tokenu.

Wierny odpowiednik `src/session/auth.rs` i `src/session/store.rs`, bez
żadnych zależności zewnętrznych. Wszystkie sekrety są zapisywane w
`tools/clauncher/state/token.json` (gitignored).

W portcie C potrzebne będą tylko: `device_authorize`, `poll_token`,
`ensure_client_token`, `refresh`, `service_token` oraz zapis trzech plików JSON.
"""

from __future__ import annotations

import base64
import json
import time
from typing import Any

from . import net, state

TOKEN_FRESH_MARGIN_S = 600
DEVICE_LOGIN_TIMEOUT_S = 600
DEFAULT_POLL_INTERVAL_S = 5


def now() -> int:
    return int(time.time())


def _jwt_exp(token: str) -> int:
    """Dekoduj (bez weryfikacji!) segment `exp` z JWT."""
    try:
        segment = token.split(".")[1]
        segment += "=" * (-len(segment) % 4)
        claims = json.loads(base64.urlsafe_b64decode(segment).decode("utf-8"))
        return int(claims.get("exp", 0))
    except (IndexError, ValueError, TypeError):
        return 0


def make_bundle(payload: dict[str, Any], previous: dict[str, Any] | None = None) -> dict[str, Any]:
    previous = previous or {}
    expires_at = 0
    if payload.get("expires_in"):
        expires_at = now() + int(payload["expires_in"])
    id_token = payload.get("id_token") or ""
    if not expires_at and id_token:
        expires_at = _jwt_exp(id_token)

    sub = previous.get("user", {}).get("sub", "") if isinstance(previous.get("user"), dict) else ""
    if not sub and id_token:
        try:
            segment = id_token.split(".")[1]
            segment += "=" * (-len(segment) % 4)
            sub = json.loads(base64.urlsafe_b64decode(segment).decode("utf-8")).get("sub", "")
        except (IndexError, ValueError, TypeError):
            sub = ""

    return {
        "access_token": payload.get("access_token") or "",
        "refresh_token": payload.get("refresh_token") or previous.get("refresh_token", ""),
        "id_token": id_token,
        "client_token": payload.get("client_token") or previous.get("client_token", ""),
        "saved_at": now(),
        "expires_at": expires_at,
        "user": {
            "email": previous.get("user", {}).get("email", ""),
            "sub_hash": sub[:16],
            "sub": sub,
        },
    }


def load_bundle() -> dict[str, Any] | None:
    bundle = state.load(state.TOKEN_FILE, {})
    if not isinstance(bundle, dict) or not bundle.get("access_token"):
        return None
    bundle.setdefault("user", {})
    return bundle


def save_bundle(bundle: dict[str, Any]) -> None:
    state.save(state.TOKEN_FILE, bundle)


def is_fresh(bundle: dict[str, Any]) -> bool:
    expires_at = int(bundle.get("expires_at", 0))
    return expires_at == 0 or expires_at > now() + TOKEN_FRESH_MARGIN_S


def service_token(bundle: dict[str, Any]) -> str:
    """id_token ma pierwszeństwo, potem access_token."""
    return bundle.get("id_token") or bundle.get("access_token") or ""


def device_authorize(device: str) -> dict[str, Any]:
    form = {
        "client_id": net.STEAM_DECK_CLIENT_ID,
        "scope": net.SCOPES,
        "device_id": device,
        "display_name": "N3350Now",
        "idp_id": net.DEFAULT_IDP_ID,
    }
    response = net.request(
        "POST", net.DEVICE_AUTHORIZE_URL, net.device_headers(device), net.form(form)
    )
    if not response.ok:
        raise RuntimeError(f"device authorize http {response.status}: {response.text}")
    return response.json()


def verification_urls(payload: dict[str, Any]) -> tuple[str, str]:
    url = ""
    for key in ("verification_uri_complete", "verificationUriComplete",
                "verification_uri", "verificationUri"):
        if payload.get(key):
            url = str(payload[key])
            break
    code = ""
    for key in ("user_code", "userCode", "code"):
        if payload.get(key):
            code = str(payload[key])
            break
    if url and code and code not in url:
        url += ("&" if "?" in url else "?") + "code=" + code
    return url, code


def _post_token(form: dict[str, Any], device: str) -> tuple[str, dict[str, Any] | None]:
    response = net.request("POST", net.TOKEN_URL, net.device_headers(device), net.form(form))
    if not response.ok:
        return f"http {response.status}", None
    try:
        payload = response.json()
    except ValueError:
        return f"http {response.status}", None
    if payload.get("access_token"):
        return "ok", payload
    return str(payload.get("error") or f"http {response.status}"), None


def ensure_client_token(bundle: dict[str, Any], device: str) -> str | None:
    access_token = bundle.get("access_token") or ""
    if not access_token:
        return None
    response = net.request("GET", net.CLIENT_TOKEN_URL, net.bearer_headers(access_token))
    if not response.ok:
        return None
    try:
        token = response.json().get("client_token")
    except ValueError:
        return None
    if not token:
        return None
    bundle["client_token"] = token
    save_bundle(bundle)
    return token


def refresh(bundle: dict[str, Any], device: str) -> tuple[str, dict[str, Any] | None]:
    """Priorytet: grant client_token, potem refresh_token."""
    id_token = bundle.get("id_token") or ""
    sub = bundle.get("user", {}).get("sub") or ""
    if not sub and id_token:
        try:
            segment = id_token.split(".")[1]
            segment += "=" * (-len(segment) % 4)
            sub = json.loads(base64.urlsafe_b64decode(segment).decode("utf-8")).get("sub", "")
        except (IndexError, ValueError, TypeError):
            sub = ""

    client_token = bundle.get("client_token") or ensure_client_token(bundle, device) or ""
    if client_token and sub:
        form = {
            "grant_type": "urn:ietf:params:oauth:grant-type:client_token",
            "client_token": client_token,
            "client_id": net.LCARS_CLIENT_ID,
            "sub": sub,
        }
        status, payload = _post_token(form, device)
        if status == "ok":
            return status, payload

    refresh_token = bundle.get("refresh_token") or ""
    if refresh_token:
        form = {
            "grant_type": "refresh_token",
            "refresh_token": refresh_token,
            "client_id": net.STEAM_DECK_CLIENT_ID,
        }
        return _post_token(form, device)
    return "relogin", None


def login_interactive() -> dict[str, Any]:
    """Pełny device flow z pollingiem (max 600 s)."""
    device = state.device_id()
    pending = state.load(state.PENDING_FILE, {})
    interval = DEFAULT_POLL_INTERVAL_S
    device_code = ""
    if isinstance(pending, dict) and pending.get("device_code") and int(pending.get("saved_at", 0)) + 600 > now():
        device_code = str(pending["device_code"])
        interval = max(1, int(pending.get("interval", DEFAULT_POLL_INTERVAL_S)))
    else:
        state.remove(state.PENDING_FILE)
        payload = device_authorize(device)
        device_code = str(payload.get("device_code") or "")
        if not device_code:
            raise RuntimeError("device authorize response: no device_code")
        interval = max(1, int(payload.get("interval") or DEFAULT_POLL_INTERVAL_S))
        state.save(state.PENDING_FILE, {
            "device_code": device_code,
            "interval": interval,
            "saved_at": now(),
        })
        url, code = verification_urls(payload)
        print("Otwórz w przeglądarce:", url, flush=True)
        print("Kod:", code, flush=True)

    deadline = now() + DEVICE_LOGIN_TIMEOUT_S
    while now() < deadline:
        time.sleep(interval)
        status, payload = _post_token(
            {
                "grant_type": "urn:ietf:params:oauth:grant-type:device_code",
                "device_code": device_code,
                "client_id": net.STEAM_DECK_CLIENT_ID,
            },
            device,
        )
        if status == "ok":
            bundle = make_bundle(payload or {})
            save_bundle(bundle)
            state.remove(state.PENDING_FILE)
            return bundle
        if status == "slow_down":
            interval = min(3600, interval + 5)
        elif status in ("expired_token", "access_denied", "relogin"):
            state.remove(state.PENDING_FILE)
            raise RuntimeError(f"device login failed: {status}")
        # authorization_pending i błędy sieci: czekaj dalej.
    state.remove(state.PENDING_FILE)
    raise RuntimeError("device login timed out")


def ensure_token(interactive: bool = False) -> dict[str, Any] | None:
    """Zwraca ważny TokenBundle albo None (gdy interactive=False)."""
    device = state.device_id()
    bundle = load_bundle()
    if bundle and bundle.get("access_token") and is_fresh(bundle):
        return bundle

    if bundle and bundle.get("access_token") and (
        bundle.get("refresh_token") or bundle.get("client_token")
    ):
        status, payload = refresh(bundle, device)
        if status == "ok" and payload:
            refreshed = make_bundle(payload, bundle)
            save_bundle(refreshed)
            return refreshed
        if status in ("relogin", "access_denied", "expired_token"):
            state.remove(state.TOKEN_FILE)

    if interactive:
        return login_interactive()
    return None


def token_info(bundle: dict[str, Any]) -> dict[str, Any]:
    """Wersja zredagowana — bezpieczna do druku."""
    device = state.device_id()
    masked = f"{device[:4]}…{device[-4:]}" if len(device) > 8 else "…"
    user = bundle.get("user") or {}
    return {
        "expires_at": bundle.get("expires_at", 0),
        "device_id": masked,
        "user": user.get("sub_hash", ""),
        "has_client_token": bool(bundle.get("client_token")),
        "service_token_prefix": service_token(bundle)[:12] + "…",
    }
