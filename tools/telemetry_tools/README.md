# Narzędzia do analizy logów — czy sama dokumentacja wystarczy?

**Nie.** `docs/REVERSE_ENGINEERING_BLUEPRINT.md` opisuje *co* zostało
zrzucenie i jak czytać pojedynczą linijkę, ale nie odpowie na pytania typu:

- czy w 30-minutowej sesji były luki w `frame_ack` i gdzie dokładnie,
- ile było NACK/retransmisji i czy korelują z FEC,
- jaki był rozkład interwałów UDP na porcie 49005 vs 49006,
- w którym milisekundzie nastąpiło przejście `DESCRIBE → PLAY → InputReady`,
- czy pliki są kompletne i czy telemetria nie została ucięta.

Do tego służą narzędzia w tym katalogu. Są w czystym Pythonie (stdlib),
dzięki czemu przyszły klient C/C++ może albo wywoływać je z Pythona,
albo przełożyć ich logikę na C.

## Użycie

```powershell
python tools\telemetry_tools\analyze.py all   --dir probe_kit\telemetry_dump
python tools\telemetry_tools\analyze.py health --dir probe_kit\telemetry_dump
python tools\telemetry_tools\analyze.py timeline --dir probe_kit\telemetry_dump --limit 200
python tools\telemetry_tools\analyze.py packets --dir probe_kit\telemetry_dump --limit 50
python tools\telemetry_tools\analyze.py http --dir probe_kit\telemetry_dump
```

`all` zapisuje w katalogu ze zrzutem:
- `ANALYSIS.md` — raport (podsumowanie plików, zdrowie sesji, UDP, HTTP, timeline),
- `analysis.json` — wszystkie wpisy z redukcją do `t_us/t_ns/dt_us/line`,
  gotowe do dalszej analizy w C/C++ albo do wykresów.

Pozostałe podkomendy wypisują raport na stdout.

## Co sprawdza `health`

- liczba pakietów SRTP plaintext po odszyfrowaniu,
- liczba rozszerzeń GS `0x4753` i wykrytych IDR,
- liczba `frame_ack`, NACK, żądań klucza, błędów SRTP,
- luki w numerach ramek ACK (główny podejrzany przy zamrożeniu strumienia),
- pakiety Opus i odrzucenia kolejki audio,
- surowe pakiety input i ich enkapsulacja,
- końcowe `session_summary` z binarki.

## Uwaga o buforowaniu

Pliki w `telemetry_dump/` rosną dopiero przy flushu (BufWriter 64 KiB na plik)
albo po zakończeniu procesu. W trakcie sesji mogą mieć rozmiar 0 — to nie jest
błąd. Analizę uruchamiaj po zakończeniu `stream_probe.exe`.
