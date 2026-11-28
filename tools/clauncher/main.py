"""Uniwersalny launcher GFN (CLI) — baza pod port C11/C++20.

Uruchomienie (z katalogu tools/):
    python -m clauncher.main --help
    python -m clauncher.main login
    python -m clauncher.main run --game endfield --seconds 120
    python -m clauncher.main handoff --session <sid> --out state/handoff.json

Albo z dowolnego miejsca:
    python tools/run_clauncher.py run --game wuthering

Launcher:
  * loguje urządzenie (OAuth device flow), odświeża token (client_token ->
    refresh_token), wyciąga service token (id_token -> access_token),
  * tworzy seat CloudMatch, czeka w kolejce (z reklamami VAST),
  * robi RESUME, wyciąga endpointy RTSPS i przygotowuje handoff,
  * uruchamia stream_probe.exe z --attach, podając handoff na stdin,
  * zapisuje pełny ślad HTTP do state/http_trace.jsonl (diagnostyka).

Wszystkie dane w tools/clauncher/state/ są gitignored.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

from . import auth, cloudmatch, games, state

REPO_ROOT = Path(__file__).resolve().parents[2]
POLL_INTERVAL_S = 1.5
SEAT_DEADLINE_S = 420
MAX_POLL_FAILURES = 5
MAX_RECREATES = 3
STALL_SECONDS = 60
AD_WAIT_CAP_MS = 125_000


def log(message: str) -> None:
    print(f"[{time.strftime('%H:%M:%S')}] {message}", flush=True)


def resolve_probe(explicit: str | None) -> str | None:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    if os.environ.get("N3350_PROBE"):
        candidates.append(Path(os.environ["N3350_PROBE"]))
    candidates += [
        REPO_ROOT / "target" / "release" / "stream_probe.exe",
        REPO_ROOT / "release" / "stream_probe.exe",
    ]
    for candidate in candidates:
        if candidate.exists():
            return str(candidate.resolve())
    return None


def launch_probe(
    probe: str,
    handoff_data: dict[str, Any],
    app_id: str,
    seconds: int | None,
    extra: list[str],
) -> int:
    args = [probe, "--attach", "--game", str(app_id)]
    if seconds:
        args += ["--seconds", str(seconds)]
    args += extra
    environment = os.environ.copy()
    # Rust `stream_probe` ładuje token z tego samego katalogu co launcher —
    # formaty token.json i device.json są kompatybilne.
    environment["GFN_SESSION_AUTH_DIR"] = str(state.STATE_DIR)
    log(f"uruchamiam: {' '.join(args)}")
    # Katalog roboczy probe jest tam, gdzie leży vault (state/). Dzięki temu
    # telemetry_dump/ powstaje obok launchera, a nie w katalogu głównym repo.
    process = subprocess.Popen(
        args, stdin=subprocess.PIPE, env=environment, cwd=str(state.STATE_DIR.parent)
    )
    assert process.stdin is not None
    process.stdin.write(json.dumps(handoff_data, ensure_ascii=False).encode("utf-8"))
    process.stdin.close()
    try:
        return process.wait()
    except KeyboardInterrupt:
        process.terminate()
        return process.wait()


def prepare_session(bundle: dict[str, Any], device: str, app_id: str) -> tuple[str, dict[str, Any], dict[str, Any]]:
    """create -> poll (z reklamami) -> resume. Zwraca (sid, session, resumed)."""
    session = cloudmatch.create(bundle, device, app_id)
    session_id = str(session.get("sessionId") or "")
    log(f"seat utworzony: session_id={session_id}")
    # Zapisz stan NATYCHMIAST — gdy kolejka padnie, run_session.ps1 musi
    # móc zrobić RESUME tego właśnie seatu, a nie starego sprzed 20 min.
    state.save(state.SESSION_FILE, {
        "session_id": session_id,
        "app_id": app_id,
        "session": session,
        "resumed": {},
        "created_at": int(time.time()),
    })

    deadline = time.monotonic() + SEAT_DEADLINE_S
    dead_streak = 0
    polls = 0
    failures = 0
    recreates = 0
    zero_since: float | None = None

    while time.monotonic() < deadline and not cloudmatch.ready(session):
        time.sleep(POLL_INTERVAL_S)
        polls += 1
        try:
            session = cloudmatch.status(bundle, device, session_id)
            failures = 0
        except Exception as error:
            failures += 1
            log(f"poll {polls} nieudany ({failures}/{MAX_POLL_FAILURES}): {error}")
            if failures >= MAX_POLL_FAILURES:
                cloudmatch.release(bundle, device, session_id)
                raise RuntimeError("CloudMatch poll failing repeatedly; seat released")
            continue

        seat_info = session.get("seatSetupInfo") or {}
        queue = int(seat_info.get("queuePosition") or -1)
        status_code = int(session.get("status") or 0)
        log(f"poll={polls} phase={session.get('phase')} status={status_code} queue={queue}")
        # Martwy seat (errorCode=1, brak connectionInfo) nie odżyje — nie
        # czekamy 7 minuty, tylko od razu kończymy, żeby automat zrobił RESUME.
        if status_code == 0 and int(session.get("errorCode") or 0) == 1 \
                and not session.get("connectionInfo"):
            dead_streak += 1
            if dead_streak >= 8:
                raise RuntimeError("Seat dead (errorCode=1); RESUME can be attempted")
        else:
            dead_streak = 0

        if status_code == 0 and queue == 0:
            if zero_since is None:
                zero_since = time.monotonic()
        else:
            zero_since = None

        if zero_since is not None and time.monotonic() - zero_since >= STALL_SECONDS and recreates < MAX_RECREATES:
            recreates += 1
            log(f"seat stalled 60 s; recreate {recreates}/{MAX_RECREATES}")
            cloudmatch.release(bundle, device, session_id)
            time.sleep(5)
            session = cloudmatch.create(bundle, device, app_id)
            session_id = str(session.get("sessionId") or "")
            zero_since = None
            continue

        if session.get("sessionAdsRequired"):
            session = cloudmatch.handle_ads(bundle, device, session, session_id)

    if not cloudmatch.ready(session):
        cloudmatch.release(bundle, device, session_id)
        raise RuntimeError("Seat never became ready")

    resumed = cloudmatch.resume(bundle, device, app_id, session_id)
    log("RESUME OK")
    return session_id, session, resumed


def cmd_login(args: argparse.Namespace) -> int:
    bundle = auth.login_interactive()
    print(json.dumps(auth.token_info(bundle), indent=2, ensure_ascii=False))
    return 0


def cmd_token_info(args: argparse.Namespace) -> int:
    bundle = auth.ensure_token(interactive=False)
    if not bundle:
        print("Brak ważnego tokenu — uruchom: python -m clauncher.main login")
        return 1
    print(json.dumps(auth.token_info(bundle), indent=2, ensure_ascii=False))
    return 0


def cmd_games(args: argparse.Namespace) -> int:
    print(json.dumps(games.listing(), indent=2, ensure_ascii=False))
    return 0


def cmd_run(args: argparse.Namespace) -> int:
    game = games.resolve(args.game)
    app_id = str(game["app_id"])
    log(f"gra: {game['title']} (app_id={app_id})")

    bundle = auth.ensure_token(interactive=not args.no_login)
    if not bundle:
        log("brak tokenu — uruchom login")
        return 1
    device = state.device_id()

    session_id, session, resumed = prepare_session(bundle, device, app_id)
    state.save(state.SESSION_FILE, {
        "session_id": session_id,
        "app_id": app_id,
        "session": session,
        "resumed": resumed,
        "created_at": int(time.time()),
    })

    handoff_data = cloudmatch.handoff(
        session_id, resumed,
        bundle=bundle, device=device, app_id=app_id, session=session,
    )
    state.save("handoff.json", handoff_data)
    log(f"endpointy RTSPS: {handoff_data['rtsps_endpoints']}")

    if args.no_launch:
        log(f"handoff zapisany: {state.path('handoff.json')}")
        return 0

    probe = resolve_probe(args.probe)
    if not probe:
        log("NIE ZNALEZIONO stream_probe.exe — podaj --probe PATH lub ustaw N3350_PROBE")
        log(f"handoff gotowy: {state.path('handoff.json')}")
        return 2

    try:
        return launch_probe(probe, handoff_data, app_id, args.seconds, args.probe_arg or [])
    finally:
        if args.release:
            try:
                cloudmatch.release(bundle, device, session_id)
                log("seat released")
            except Exception as error:
                log(f"release failed: {error}")


def cmd_handoff(args: argparse.Namespace) -> int:
    if args.session:
        saved = state.load(state.SESSION_FILE, {})
        resumed = saved.get("resumed") or {}
        session_id = args.session
    else:
        saved = state.load(state.SESSION_FILE, {})
        resumed = saved.get("resumed") or {}
        session_id = str(saved.get("session_id") or "")
    if not session_id:
        log("brak sesji — uruchom najpierw: run --no-launch")
        return 1
    data = cloudmatch.handoff(
        session_id, resumed,
        device=state.device_id(),
        app_id=str(saved.get("app_id") or ""),
        session=saved.get("session") or {},
    )
    target = Path(args.out) if args.out else state.path("handoff.json")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    print(json.dumps(data, indent=2, ensure_ascii=False))
    return 0


def alive(session: dict[str, Any]) -> bool:
    """Odpowiednik SessionMachine._alive z gfn-session-kit."""
    phase = str(session.get("phase") or "").lower()
    if phase in ("terminated", "ended", "dead", "failed"):
        return False
    status = session.get("status")
    if isinstance(status, (int, float)) and status < 0:
        return False
    #errorCode=1 z connectionInfo=null oznacza seat martwy (zmierzone).
    if int(session.get("errorCode") or 0) == 1 and not session.get("connectionInfo"):
        return False
    return True


def normalize(info: dict[str, Any]) -> dict[str, Any]:
    """Prawdziwa odpowiedz ma {"session": {...}} i seatSetupInfo.queuePosition."""
    out = dict(info)
    session = info.get("session")
    if isinstance(session, dict):
        out.update(session)
    setup = out.get("seatSetupInfo")
    if isinstance(setup, dict) and "queuePosition" in setup:
        out["queuePosition"] = setup["queuePosition"]
    return out


def cmd_resume(args: argparse.Namespace) -> int:
    """Wznawia zapisany seat (PUT action:2) i zapisuje swiezy handoff.

    Port SessionMachine.run(resume=True) z gfn-session-kit. Okno 5 min
    (nie 30 jak w oryginale) - seat streamowy wygasa szybciej.
    """
    saved = state.load(state.SESSION_FILE, {})
    session_id = args.session or str(saved.get("session_id") or "")
    app_id = str(args.app_id or saved.get("app_id") or "")
    if not session_id:
        log("brak sesji do wznowienia")
        return 1
    age = time.time() - float(saved.get("created_at") or 0)
    # Okno 10 min: RESUME po padzie kolejki dotyczy seatu utworzonego
    # przed chwilą, nie starego sesji sprzed godziny.
    if not args.session and age > 600:
        log(f"sesja za stara ({age:.0f} s) - odpuszczam")
        return 1
    bundle = auth.ensure_token(interactive=False)
    if not bundle:
        log("brak tokenu")
        return 1
    log(f"wznawiam seat {session_id} (wiek {age:.0f} s)")
    try:
        resumed = cloudmatch.resume(bundle, state.device_id(), app_id, session_id)
    except Exception as error:
        log(f"RESUME nieudane: {error}")
        return 1
    session = normalize(resumed)
    if not alive(session):
        log("RESUME: seat martwy")
        return 1
    handoff_data = cloudmatch.handoff(
        session_id, resumed, bundle=bundle, device=state.device_id(),
        app_id=app_id, session=session,
    )
    state.save("handoff.json", handoff_data)
    log(f"RESUME OK: {handoff_data['rtsps_endpoints']}")
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    bundle = auth.ensure_token(interactive=False)
    if not bundle:
        return 1
    session_id = args.session or str(state.load(state.SESSION_FILE, {}).get("session_id") or "")
    if not session_id:
        log("brak session_id")
        return 1
    session = cloudmatch.status(bundle, state.device_id(), session_id)
    print(json.dumps(session, indent=2, ensure_ascii=False))
    return 0


def cmd_release(args: argparse.Namespace) -> int:
    bundle = auth.ensure_token(interactive=False)
    if not bundle:
        return 1
    session_id = args.session or str(state.load(state.SESSION_FILE, {}).get("session_id") or "")
    if not session_id:
        log("brak session_id")
        return 1
    ok = cloudmatch.release(bundle, state.device_id(), session_id)
    log(f"release: {'OK' if ok else 'FAILED'}")
    return 0 if ok else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="clauncher",
        description="Uniwersalny launcher GFN dla stream_probe.exe i portu C11/C++20",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("login", help="interaktywne logowanie urządzenia").set_defaults(func=cmd_login)
    sub.add_parser("token-info", help="zredagowane informacje o tokenie").set_defaults(func=cmd_token_info)
    sub.add_parser("games", help="lista dwóch kanonicznych gier").set_defaults(func=cmd_games)

    run = sub.add_parser("run", help="pełny przepływ: token -> seat -> kolejka -> reklamy -> RESUME -> stream_probe")
    run.add_argument("--game", default=None, help="app_id, UUID lub fragment tytułu (domyślnie Arknights: Endfield)")
    run.add_argument("--seconds", type=int, default=120, help="czas sesji przekazany do stream_probe (domyślnie 120)")
    run.add_argument("--probe", default=None, help="ścieżka do stream_probe.exe")
    run.add_argument("--probe-arg", action="append", default=[], help="dodatkowy argument dla probe (powtarzalne)")
    run.add_argument("--no-launch", action="store_true", help="tylko przygotuj handoff, nie uruchamiaj probe")
    run.add_argument("--no-login", action="store_true", help="nie uruchamiaj device flow, gdy brak tokenu")
    run.add_argument("--release", action="store_true", help="zwolnij seat po zakończeniu stream_probe")
    run.set_defaults(func=cmd_run)

    resume = sub.add_parser("resume", help="wznow zapisany seat (PUT action:2)")
    resume.add_argument("--session", default=None)
    resume.add_argument("--app-id", default=None)
    resume.set_defaults(func=cmd_resume)

    handoff = sub.add_parser("handoff", help="zapisz JSON handoffu dla --attach")
    handoff.add_argument("--session", default=None)
    handoff.add_argument("--out", default=None)
    handoff.set_defaults(func=cmd_handoff)

    status = sub.add_parser("status", help="status seatu")
    status.add_argument("--session", default=None)
    status.set_defaults(func=cmd_status)

    release = sub.add_parser("release", help="zwolnij seat")
    release.add_argument("--session", default=None)
    release.set_defaults(func=cmd_release)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return int(args.func(args))
    except KeyboardInterrupt:
        log("przerwano")
        return 130
    except Exception as error:
        log(f"BŁĄD: {error}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
