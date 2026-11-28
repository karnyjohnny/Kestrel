"""Most JSON-liniowy dla klienta C11/C++20.

Protokół (identyczny jak `gfn-session-kit/helper.py`):
  * stdin:  jedna komenda JSON na linię  {"cmd": "create", "args": {...}}
  * stdout: jedna odpowiedź JSON na linię {"ok": true, "data": {...}}
  * stderr: zdarzenia, logi, pytania logowania

Dzięki temu binarka C++ może delegować cały control-plane do Pythona i
skupić się na NVST/RTP/SRTP. Uruchomienie:

    python -m clauncher.helper
"""

from __future__ import annotations

import contextlib
import json
import sys
import time
from typing import Any

from . import auth, cloudmatch, games, main as launcher_main, state


def dispatch(bundle: dict[str, Any] | None, command: str, args: dict[str, Any]) -> dict[str, Any]:
    device = state.device_id()

    if command == "ping":
        return {"ok": True, "data": {"pong": True, "ts": time.time()}}

    if command == "token_info":
        active = bundle or auth.load_bundle()
        if not active:
            return {"ok": False, "error": "no_token"}
        return {"ok": True, "data": auth.token_info(active)}

    if command == "login":
        with contextlib.redirect_stdout(sys.stderr):
            active = auth.login_interactive()
        return {"ok": True, "data": {"saved": True, "info": auth.token_info(active)}}

    if command == "ensure_token":
        active = auth.ensure_token(interactive=bool(args.get("interactive", False)))
        if not active:
            return {"ok": False, "error": "no_token"}
        return {"ok": True, "data": {"info": auth.token_info(active)}}

    if command == "games":
        return {"ok": True, "data": games.listing()}

    if command == "create":
        active = bundle or auth.ensure_token(interactive=False)
        if not active:
            return {"ok": False, "error": "no_token"}
        game = games.resolve(args.get("game") or args.get("app_id"))
        session = cloudmatch.create(active, device, str(game["app_id"]))
        return {"ok": True, "data": {"session": session, "session_id": session.get("sessionId")}}

    if command == "status":
        active = bundle or auth.ensure_token(interactive=False)
        session_id = args.get("session_id") or str(state.load(state.SESSION_FILE, {}).get("session_id") or "")
        if not active or not session_id:
            return {"ok": False, "error": "missing_token_or_session"}
        return {"ok": True, "data": cloudmatch.status(active, device, session_id)}

    if command == "resume":
        active = bundle or auth.ensure_token(interactive=False)
        session_id = args.get("session_id") or str(state.load(state.SESSION_FILE, {}).get("session_id") or "")
        game = games.resolve(args.get("game") or args.get("app_id"))
        if not active or not session_id:
            return {"ok": False, "error": "missing_token_or_session"}
        return {"ok": True, "data": cloudmatch.resume(active, device, str(game["app_id"]), session_id)}

    if command == "handoff":
        saved = state.load(state.SESSION_FILE, {})
        session_id = args.get("session_id") or str(saved.get("session_id") or "")
        resumed = saved.get("resumed") or {}
        session = saved.get("session") or {}
        if not session_id:
            return {"ok": False, "error": "no_session"}
        active = bundle or auth.load_bundle()
        data = cloudmatch.handoff(
            session_id, resumed,
            bundle=active, device=device,
            app_id=str(saved.get("app_id") or ""),
            session=session,
        )
        return {"ok": True, "data": data}

    if command == "release":
        active = bundle or auth.ensure_token(interactive=False)
        session_id = args.get("session_id") or str(state.load(state.SESSION_FILE, {}).get("session_id") or "")
        if not active or not session_id:
            return {"ok": False, "error": "missing_token_or_session"}
        return {"ok": True, "data": {"released": cloudmatch.release(active, device, session_id)}}

    if command == "launch":
        saved = state.load(state.SESSION_FILE, {})
        session_id = str(saved.get("session_id") or "")
        if not session_id:
            return {"ok": False, "error": "no_session"}
        active = bundle or auth.load_bundle()
        resumed = saved.get("resumed") or {}
        data = cloudmatch.handoff(
            session_id, resumed, bundle=active, device=device,
            app_id=str(saved.get("app_id") or ""), session=saved.get("session") or {},
        )
        probe = launcher_main.resolve_probe(args.get("probe"))
        if not probe:
            return {"ok": False, "error": "no_probe_binary"}
        code = launcher_main.launch_probe(
            probe, data, str(saved.get("app_id") or ""),
            args.get("seconds"), args.get("probe_arg") or [],
        )
        return {"ok": True, "data": {"exit_code": code}}

    return {"ok": False, "error": f"unknown_command: {command}"}


def main() -> int:
    bundle = auth.load_bundle()
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            request = json.loads(line)
        except ValueError as error:
            print(json.dumps({"ok": False, "error": f"invalid_json: {error}"}), flush=True)
            continue
        command = str(request.get("cmd") or "")
        args = request.get("args") or {}
        if command == "quit":
            break
        try:
            response = dispatch(bundle, command, args)
            if command == "ensure_token":
                bundle = auth.load_bundle()
        except Exception as error:
            response = {"ok": False, "error": str(error), "command": command}
        print(json.dumps(response, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
