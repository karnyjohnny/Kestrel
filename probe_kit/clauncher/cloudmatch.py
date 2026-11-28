"""CloudMatch: create / poll / resume / release + obsługa reklam.

Wierny odpowiednik `src/session/cloudmatch.rs` i `src/session/ads.rs`.
Nie wymaga httpx — używa `net.py` (stdllib urllib).

Kluczowe dziwactwa protokołu, które trzeba zachować w porcie C:
  * NATIVE CloudMatch wysyła `Content-Type: text/plain` mimo JSON body;
  * create używa nagłówków BROWSER + body NATIVE;
  * HTTP >= 500 bywa akceptowane, jeśli body zawiera poprawny seat;
  * RESUME to `PUT ...?keyboardLayout=en-US&languageCode=pl_PL` z `action: 2`.
"""

from __future__ import annotations

import os
import time
import uuid
from typing import Any

from . import auth, net, state, vast

QUERY = "/v2/session?keyboardLayout=en-US&languageCode=pl_PL"
QUERY_PARAMS = "?keyboardLayout=en-US&languageCode=pl_PL"
BROWSER_VERSION = "2.0.90.141"
MAX_AD_RETRIES = 5
AD_ACTIONS = {"start": 1, "pause": 2, "resume": 3, "finish": 4, "cancel": 5}

GAME_ERROR_KEYWORDS = (
    "ERR_GAME_UNDER_MAINTENANCE",
    "GAME_NOT_AVAILABLE",
    "NOT_AVAILABLE",
    "MAINTENANCE",
    "UNAVAILABLE",
    "OFFLINE",
    "COMPATIB",
    "NOT_SUPPORTED",
)


def url(path: str) -> str:
    return net.CM_BASE.rstrip("/") + path


def create_body(app_id: str, device_id: str) -> dict[str, Any]:
    return {
        "sessionRequestData": {
            "appId": int(app_id),
            "audioMode": 2,
            "remoteControllersBitmap": 0,
            "sdrHdrMode": 0,
            "networkTestSessionId": None,
            "availableSupportedControllers": [2],
            "clientVersion": "30.0",
            "deviceHashId": device_id,
            "internalTitle": None,
            "clientPlatformName": "Windows",
            "metaData": [
                {"key": "wssignaling", "value": "1"},
                {"key": "SubSessionId", "value": str(uuid.uuid4())},
                {"key": "surroundAudioInfo", "value": "2"},
            ],
            "surroundAudioInfo": 0,
            "clientTimezoneOffset": 3600000,
            "clientIdentification": "GFN-PC",
            "parentSessionId": None,
            "streamerVersion": "14",
            "clientRequestMonitorSettings": [
                {
                    "widthInPixels": 1280,
                    "heightInPixels": 720,
                    "framesPerSecond": 60,
                    "sdrHdrMode": 0,
                    "monitorId": 0,
                    "positionX": 0,
                    "positionY": 0,
                    "hdr10PlusGamingData": None,
                    "displayData": {
                        "desiredContentMaxLuminance": 0,
                        "desiredContentMinLuminance": 0,
                        "desiredContentMaxFrameAverageLuminance": 0,
                    },
                    "dpi": 0,
                }
            ],
            "appLaunchMode": 1,
            "sdkVersion": "2.0",
            "enhancedStreamMode": 0,
            "useOps": True,
            "clientDisplayHdrCapabilities": None,
            "accountLinked": False,
            "partnerCustomData": None,
            "enablePersistingInGameSettings": True,
            "secureRTSPSupported": True,
            "userAge": 25,
            "preferredController": 2,
            "requestedAudioFormat": 0,
            "requestedStreamingFeatures": {
                "reflex": False,
                "bitDepth": 0,
                "cloudGsync": False,
                "enabledL4S": False,
                "profile": 0,
                "fallbackToLogicalResolution": False,
                "chromaFormat": 0,
                "prefilterMode": 0,
                "hudStreamingMode": 0,
                "prefilterSharpness": 0,
                "prefilterNoiseReduction": 0,
                "supportedHidDevices": 0,
                "mouseMovementFlags": 0,
                "trueHdr": False,
                "hidDevices": None,
                "dlssOverrides": {
                    "srMode": 0,
                    "srModel": 0,
                    "srScale": 100,
                    "rrModel": 0,
                    "fgMode": 0,
                    "fgModel": 0,
                },
            },
        }
    }


def resume_body(app_id: str, device_id: str) -> dict[str, Any]:
    request = create_body(app_id, device_id)["sessionRequestData"]
    for key in (
        "clientRequestMonitorSettings",
        "requestedStreamingFeatures",
        "appLaunchMode",
        "sdkVersion",
        "enhancedStreamMode",
    ):
        request.pop(key, None)
    return {
        "action": 2,
        "data": "RESUME",
        "sessionRequestData": request,
        "metaData": None,
        "adUpdates": None,
    }


def detect_game_error(payload: dict[str, Any]) -> str | None:
    fields: list[tuple[str, Any]] = []
    for container in (payload.get("requestStatus"), payload.get("session")):
        if isinstance(container, dict):
            for key in (
                "statusCode", "statusDescription", "message", "errorCode",
                "errorMessage", "errorDescription", "phase",
            ):
                if key in container:
                    fields.append((key, container[key]))
    for key in ("errorCode", "errorMessage", "error"):
        if key in payload:
            fields.append((key, payload[key]))
    for key, value in fields:
        text = value if isinstance(value, str) else str(value) if isinstance(value, (int, float)) else ""
        upper = text.upper()
        if any(keyword in upper for keyword in GAME_ERROR_KEYWORDS):
            return f"GFN game error ({key}): {text}"
    return None


def accept(payload: dict[str, Any]) -> dict[str, Any]:
    error = detect_game_error(payload)
    if error:
        raise RuntimeError(error)
    status = (payload.get("requestStatus") or {}).get("statusCode", 0)
    session = payload.get("session") or {}
    session_id = session.get("sessionId", "")
    if not session_id:
        raise RuntimeError(f"cloudmatch status {status}: no sessionId")
    return session


def create(bundle: dict[str, Any], device: str, app_id: str) -> dict[str, Any]:
    token = auth.service_token(bundle)
    response = net.json_request(
        "POST", url(QUERY), net.browser_headers(token, device, True),
        create_body(app_id, device),
    )
    try:
        payload = response.json()
    except ValueError as error:
        raise RuntimeError(f"cloudmatch response: {error}") from error
    if not response.ok:
        try:
            return accept(payload)
        except RuntimeError:
            raise RuntimeError(f"cloudmatch http {response.status}")
    return accept(payload)


def status(bundle: dict[str, Any], device: str, session_id: str) -> dict[str, Any]:
    base = os.environ.get("N3350_CM_BASE", net.CM_BASE)
    endpoint = f"{base.rstrip('/')}/v2/session/{session_id}"
    token = auth.service_token(bundle)
    response = net.request("GET", endpoint, net.native_headers(token, device))
    try:
        payload = response.json()
    except ValueError as error:
        raise RuntimeError(str(error)) from error
    return accept(payload)


def resume(bundle: dict[str, Any], device: str, app_id: str, session_id: str) -> dict[str, Any]:
    token = auth.service_token(bundle)
    response = net.json_request(
        "PUT", url(f"/v2/session/{session_id}{QUERY_PARAMS}"),
        net.native_headers(token, device), resume_body(app_id, device),
    )
    try:
        payload = response.json()
    except ValueError as error:
        raise RuntimeError(str(error)) from error
    return accept(payload)


def report_ad(
    bundle: dict[str, Any],
    device: str,
    session_id: str,
    ad_id: str,
    action: int,
    watched_ms: int,
    paused_ms: int,
    ad_duration_ms: int,
    cancel_reason: str | None = None,
) -> dict[str, Any]:
    update: dict[str, Any] = {
        "adId": ad_id,
        "adAction": action,
        "clientTimestamp": int(time.time()),
        "watchedTimeInMs": watched_ms,
        "pausedTimeInMs": paused_ms,
        "adDurationInMs": ad_duration_ms,
    }
    if cancel_reason:
        update["cancelReason"] = cancel_reason
    body = {"action": 6, "adUpdates": [update]}
    token = auth.service_token(bundle)
    response = net.json_request(
        "PUT", url(f"/v2/session/{session_id}"),
        net.browser_headers(token, device, True), body,
    )
    if not response.ok:
        raise RuntimeError(f"ad report http {response.status}")
    return response.json()


def release(bundle: dict[str, Any], device: str, session_id: str) -> bool:
    token = auth.service_token(bundle)
    response = net.request(
        "DELETE", url(f"/v2/session/{session_id}"), net.native_headers(token, device)
    )
    return response.ok


def handle_ads(bundle: dict[str, Any], device: str, session: dict[str, Any], session_id: str) -> dict[str, Any]:
    """Obsłuż pierwszą wymaganą reklamę (start -> wait -> finish)."""
    ads = session.get("sessionAds") or session.get("ads") or []
    if not isinstance(ads, list) or not ads:
        print("ad.error: required_but_empty", flush=True)
        return session

    ad = ads[0]
    ad_id = str(ad.get("adId") or "")
    if not ad_id or len(ad_id) > 256 or len(session_id) > 256:
        print("ad.error: invalid_identity", flush=True)
        return session

    duration_ms = int(ad.get("adLengthInSeconds") or 0) * 1000
    source = vast.media_source(ad)
    cancelled = False
    if source and source.startswith("http"):
        if not vast.resolve_media_url(source):
            print("ad.no_media: VAST_NO_ADS_AFTER_WRAPPER", flush=True)
            cancelled = True
    elif source:
        print("ad.media: local", flush=True)
    else:
        print("ad.no_media: VAST_NO_ADS_AFTER_WRAPPER", flush=True)
        cancelled = True

    events: list[tuple[str, int, int, str | None]] = []
    if cancelled:
        events.append(("cancel", 0, 0, "VAST_NO_ADS_AFTER_WRAPPER"))
    else:
        wait_ms = min(duration_ms, 125_000)
        print(f"ad.required: waiting up to {wait_ms} ms", flush=True)
        events.append(("start", 0, 0, None))
        if wait_ms > 0:
            time.sleep(wait_ms / 1000.0)
        events.append(("finish", wait_ms if wait_ms > 0 else 100, 0, None))

    last: dict[str, Any] | None = None
    for action_name, watched, paused, reason in events:
        action = AD_ACTIONS[action_name]
        for attempt in range(MAX_AD_RETRIES):
            try:
                result = report_ad(
                    bundle, device, session_id, ad_id, action, watched, paused,
                    duration_ms, reason,
                )
                identity = result.get("adReportIdentity") or {}
                if identity.get("sessionId", session_id) == session_id and identity.get("adId", ad_id) == ad_id:
                    last = result
                    break
            except RuntimeError as error:
                print(f"ad.report {action_name}: attempt {attempt + 1} failed: {error}", flush=True)
            time.sleep(min(500 * (2 ** attempt), 4000) / 1000.0)

    if isinstance(last, dict) and isinstance(last.get("session"), dict):
        merged = dict(last["session"])
        merged["requestStatus"] = last.get("requestStatus")
        return merged
    return session


def ready(session: dict[str, Any]) -> bool:
    phase = str(session.get("phase") or "").lower()
    status = int(session.get("status") or 0)
    return phase in ("ready", "streaming") or status >= 2


def endpoint_from(session: dict[str, Any]) -> str | None:
    """Zwraca `wss://{authority}{path}` — odpowiednik stream.rs::endpoint_from."""
    info = session.get("connectionInfo")
    if not isinstance(info, list):
        return None
    for entry in info:
        if not isinstance(entry, dict):
            continue
        usage = int(entry.get("usage") or 0)
        resource = str(entry.get("resourcePath") or "")
        interesting = (
            usage == 16
            or usage == 14
            or "nvst" in resource
            or "rtsp" in resource
        )
        if not interesting:
            continue
        scheme, separator, rest = resource.partition("://")
        if scheme in ("rtsps", "rtsp"):
            path = "/rtsp"
        elif resource.startswith("/"):
            path = resource
        else:
            path = "/" + resource
        authority = entry.get("authority")
        if not authority and separator:
            authority = rest.split("/")[0] or None
        if not authority:
            ip = entry.get("ip") or "127.0.0.1"
            port = entry.get("port") or 443
            authority = f"{ip}:{port}"
        return f"wss://{authority}{path}"
    return None


def rtsps_endpoints(resumed: dict[str, Any]) -> list[str]:
    endpoints: list[str] = []
    info = resumed.get("connectionInfo")
    if isinstance(info, list):
        for entry in info:
            if not isinstance(entry, dict):
                continue
            resource = str(entry.get("resourcePath") or "")
            if resource.startswith("rtsps://") or resource.startswith("rtsp://"):
                endpoints.append(resource)
    return endpoints


def handoff(
    session_id: str,
    resumed: dict[str, Any],
    *,
    bundle: dict[str, Any] | None = None,
    device: str | None = None,
    app_id: str | None = None,
    control_base: str | None = None,
    session: dict[str, Any] | None = None,
    extra_endpoints: list[str] | None = None,
) -> dict[str, Any]:
    """Dokładny format JSON podawany na stdin `stream_probe.exe --attach`.

    `connection_info` jest filtrowane wyłącznie do wpisów RTSPS/RTSP — kontrolne
    URL-e CloudMatch powodowałyby po stronie Rust próbę negocjacji na złym
    endpoincie (HTTP 404). Dodatkowe pola (`token`, `app_id`, `endpoint`,
    `received_at`) są ignorowane przez probe, ale są potrzebne jako baza
    dla przyszłego klienta C/C++.
    """
    info = resumed.get("connectionInfo")
    entries = [
        entry for entry in (info if isinstance(info, list) else [])
        if isinstance(entry, dict)
        and str(entry.get("resourcePath") or "").startswith(("rtsps://", "rtsp://"))
    ]
    endpoints = rtsps_endpoints(resumed) or list(extra_endpoints or [])
    return {
        "session_id": session_id,
        "app_id": int(app_id) if app_id and app_id.isdigit() else None,
        "token": auth.service_token(bundle) if bundle else "",
        "device_id": device or state.device_id(),
        "control_base": control_base or net.CM_BASE,
        "connection_info": entries or info,
        "rtsps_endpoints": endpoints,
        "endpoint": endpoint_from(session or resumed) or "",
        "ads_completed": True,
        "received_at": time.time(),
    }
