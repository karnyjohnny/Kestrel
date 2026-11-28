"""Minimalny parser VAST (bez zależności), zgodny z `src/session/vast.rs`.

Obsługuje do 3 wrapperów (`<VASTAdTagURI>`) i wybiera najlepszy plik medialny:
mp4 > webm, szerokość <= 1280 daje dodatkowe 4 punkty.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from urllib.parse import urljoin

from . import net

MAX_WRAPPERS = 3
VAST_USER_AGENT = "gfn-session-kit/1.0 (VAST resolver)"


@dataclass
class Parsed:
    media: list[tuple[int, str]] = field(default_factory=list)
    wrapper: str = ""


def attr(tag: str, name: str) -> str:
    marker = f'{name}="'
    index = tag.find(marker)
    if index < 0:
        marker = f"{name}='"
        index = tag.find(marker)
    if index < 0:
        return ""
    start = index + len(marker)
    end = tag.find(marker[-1], start)
    return tag[start:end] if end >= 0 else ""


def text_between(xml: str, open_tag: str, close_tag: str) -> str:
    start = xml.find(open_tag)
    if start < 0:
        return ""
    start += len(open_tag)
    end = xml.find(close_tag, start)
    return xml[start:end].strip() if end >= 0 else ""


def parse(xml: str) -> Parsed:
    result = Parsed()
    for index, tag in enumerate(part for part in xml.split("<MediaFile") if part):
        closing = tag.find(">")
        if closing < 0:
            continue
        attributes = tag[:closing]
        url = text_between(tag[closing + 1 :], "", "</MediaFile>")
        if not url:
            continue
        score = 0
        media_type = attr(attributes, "type").lower()
        if "mp4" in media_type:
            score += 2
        elif "webm" in media_type:
            score += 1
        width = attr(attributes, "width")
        if width.isdigit() and 1 <= int(width) <= 1280:
            score += 4
        result.media.append((score, url))
    result.wrapper = text_between(xml, "<VASTAdTagURI", ">")
    if result.wrapper:
        result.wrapper = text_between(result.wrapper, "", "</VASTAdTagURI>")
    return result


def resolve_media_url(url: str, base: str | None = None) -> str | None:
    current = urljoin(base or url, url)
    for _ in range(MAX_WRAPPERS):
        response = net.request("GET", current, {"user-agent": VAST_USER_AGENT})
        if not response.ok:
            return None
        parsed = parse(response.text)
        if parsed.wrapper:
            current = urljoin(current, parsed.wrapper)
            continue
        if not parsed.media:
            return None
        best = max(parsed.media, key=lambda item: item[0])
        return urljoin(current, best[1])
    return None


def media_source(session: dict) -> str | None:
    """Wybierz URL reklamy z odpowiedzi CloudMatch."""
    files = session.get("adMediaFiles")
    if isinstance(files, list):
        for entry in files:
            if isinstance(entry, dict) and entry.get("mediaFileUrl"):
                return str(entry["mediaFileUrl"])
    for key in ("adUrl", "mediaUrl", "adMediaUrl"):
        if session.get(key):
            return str(session[key])
    return None
