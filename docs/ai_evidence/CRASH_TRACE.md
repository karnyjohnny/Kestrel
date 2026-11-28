# Crash trace (skrót, 2026-11-28)

Powtarzalny `0xC0000005` po 15–50 s od startu streamu, wątek audio.

```
CRASH code=3221225477 addr=0x7ffb0c0344c9 module=C:\Windows\System32\msvcrt.dll module_offset=476361
CRASH frame 0 kobuz.exe+18588            (handler EXCEPTION)
CRASH frame 1 KERNELBASE.dll+1263063
CRASH frame 2 ntdll.dll+677912
CRASH frame 7 msvcrt.dll+476361           (memcpy)
CRASH frame 8 kobuz.exe+18795708          (AudioPlayer::Impl::render)
CRASH frame 9 kobuz.exe+18793641
CRASH frame 10 kobuz.exe+19689135
CRASH frame 11 kobuz.exe+18747405
```

Mapowanie z `objdump -d build/src/kobuz.exe`: offset `18795699`
= `0x1411eccb3`, tuż po `call memcpy` w `AudioPlayer::Impl::render`.
Wywołanie pochodzi z kopiowania próbek float do bufora WASAPI.

Format miksu z logu audio: `tag=0xFFFE (WAVE_FORMAT_EXTENSIBLE) bits=32
channels=2 blockAlign=8` — czyli 4 B/sample, zgodnie z oczekiwanym.

Audio przed crashem (60 s sesja):
```
audio rtp=322 red=320 opus=320 srtp=322/0 decoded=320 decerr=0 drop=20 preroll=85 ms jitter=45 ms underruns=1
audio rtp=1324 red=1322 opus=1322 srtp=1324/0 decoded=1322 decerr=0 drop=46 preroll=95 ms jitter=45 ms underruns=3
```

Użyteczne ekonomia logów: nie wklejaj całych `audio.log` — tu jest tylko to,
co opisuje błąd.
