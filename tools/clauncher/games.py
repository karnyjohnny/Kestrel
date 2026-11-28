"""Kanoniczne gry testowe dla nowego klienta C11/C++20.

Lista jest celowo trzymana w jednym miejscu i zapisana w formacie
zgodnym z `data/games.json` oraz z `session::TEST_APP_ID` w Rust.

W portcie C wystarczy statyczna tablica:

    typedef struct {
        uint64_t app_id;
        const char *developer;
        const char *id;      /* UUID w formacie kanonicznym */
        const char *title;
    } game_entry_t;
"""

GAMES = [
    {
        "app_id": "107057914",
        "developer": "GRYPHLINE",
        "id": "08bef896-0453-4d55-8786-2950db798626",
        "title": "Arknights: Endfield",
    },
    {
        "app_id": "103053062",
        "developer": "KURO GAMES",
        "id": "891174c3-61a5-4b20-a3a1-adc85985708e",
        "title": "Wuthering Waves",
    },
]

DEFAULT_APP_ID = GAMES[0]["app_id"]


def find_game(value: str):
    """Szukaj gry po app_id, UUID albo fragmencie tytułu (case-insensitive)."""
    needle = value.strip().lower()
    for game in GAMES:
        if needle in (game["app_id"], game["id"], game["title"].lower()):
            return game
        if needle in game["title"].lower():
            return game
    return None


def resolve(value: str | None):
    if not value:
        return GAMES[0]
    found = find_game(value)
    if found is not None:
        return found
    if value.isdigit():
        return {
            "app_id": value,
            "developer": "",
            "id": "",
            "title": f"custom app {value}",
        }
    raise ValueError(f"nieznana gra: {value!r}")


def listing():
    return [
        {
            "app_id": game["app_id"],
            "developer": game["developer"],
            "id": game["id"],
            "title": game["title"],
        }
        for game in GAMES
    ]
