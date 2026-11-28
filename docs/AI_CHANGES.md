# Zmiany AI

## 2026-11-28 — niezalezny, szybszy tor inputu i priorytety watkow na N3350

**Problem:** test A2 z KOBUZ_INPUT_TIMING pokazal p50 ~19 ms i p95
~21–24 ms od WM_INPUT do przetworzenia w InputPump. SCTP send trwal
tylko ~20–165 us, wiec 8 ms koalescencja i 10 ms sleep nie byly jedynym
bottleneckiem. Twardy priorytet w procesie nie byl ustawiany, a dwa watki
odpowiedzialne za WM_INPUT i kolejkowanie myszy konkurly o czas z
wątkiem odbioru/prezentacji.

**Zmiana:**
- watek message-only Raw Input: sleep 1 ms zamiast 2 ms;
- InputPump: sleep 2 ms zamiast 10 ms;
- domyslna koalescencja myszy: 4 ms zamiast 8 ms;
- `KOBUZ_MOUSE_FLUSH_MS=1..16` pozostaje testowym wariantem diagnostycznym;
- Raw Input, InputPump i glownego watek odbioru/prezentacji: priorytet
  `THREAD_PRIORITY_ABOVE_NORMAL`; nie ustawiamy `TIME_CRITICAL`, ani
  `REALTIME_PRIORITY`, ani twardego affinity procesow;
- loguje domyslny flush, priorytet i p50/p95/p99/max dla WM_INPUT,
  input→send i czasu SCTP;
- `KOBUZ_THREAD_PRIORITY=0` pozwala natychmiast wrocic do normalnych
  priorytetow w porownawczym test live.

**Cel N3350:** zmniejszyc queue_to_pump z ~19–24 ms do zakresu blizszego
4–8 ms i pozostawic SCTP jako niewielka, krotka operacje. Nie jest to
zmiana SRTP, KMI, KDF, IV ani dekodowania; nie zmieniono profilu SCTP.

**Weryfikacja:** do wykonania lokalnie w tym environment: build i testy
C11. Na N3350 trzeba przeprowadzic live test z `KOBUZ_INPUT_TIMING=1`,
normalny ruch myszy i wariant `KOBUZ_THREAD_PRIORITY=0`, porownujac
`queue_to_pump_us_p95/p99/max`, `mouse_packets/s`, `queue_drops`,
FPS i jitter obrazu w tle. Kryterium poczatkowe: p95 mouse-to-SCTP
ponizej 8 ms i p99 ponizej 16 ms bez wzrostu SCTP close_notify/drop.

## 2026-11-28 — diagnostyka inputu i pracy po utracie fokusu

**Problem:** test A pokazał skokowy kursor, a test C pokazał utrzymanie
ostrego obrazu w tle przez natywny GFN. Nie było pomiarów łączących czas
`WM_INPUT` → kolejka → wysłanie SCTP ani porównania przepływu wideo przy
`WM_KILLFOCUS`/zmianie okna.

**Zmiana:** `KOBUZ_INPUT_TIMING=1` włącza QPC na wejściu do kolejki Raw Input
i raportuje raz na sekundę p50/p95/p99 opóźnienia kolejki oraz input→SCTP,
p95 czasu `send`, liczbę ruchów/pakietów i przepełnienia kolejki. Loguje też
zmiany `GetForegroundWindow()` oraz stan fokusu i przychodzące kb/s/FPS
strumienia. Bez zmiennej środowiskowej timestampy QPC i raportowanie są
wyłączone. Zapis `DebugLog` jest teraz chroniony mutexem, bo diagnostyczny
wątek inputu i wątek odbioru zapisują do niego równolegle.

**Eksperyment:** porównać w tym samym 90 s scenariuszu ruch myszy w grze oraz
przełączenie na JS-obciążoną przeglądarkę. Ustawić `KOBUZ_INPUT_TIMING=1`;
zestawić `kobuz_debug/input.log` i `kobuz_debug/video.log` w okolicach
wierszy `focus focused=0/1`. Wysokie `queue_to_pump` wskazuje na polling
Raw Input/InputPump, wysokie `input_to_send` przy niskim `queue_to_pump` na
koalescencję lub SCTP, a zmiana `rx_kbps`/`frames_per_second` po utracie
fokusu na ścieżkę tła/transportu. Bez pomiaru nie zmieniono priorytetów
wątków, MMCSS ani affinity.

**Weryfikacja:** niezweryfikowane buildem Windows ani sesją live w tym
środowisku. Logika diagnostyczna jest opt-in; nie zmienia formatu inputu,
harmonogramu wysyłania, dekodowania, SRTP ani polityki fokusu.

## 2026-11-28 — usuniecie warm-present z domyslnej sciezki

**Problem:** czarny `Present(0,0)` wykonany w `open()` przed kompilacja
shaderow i utworzeniem SRV mogl samodzielnie zmieniac stan swapchainu.
Po tej zmianie ekran launchera/gry stawal sie czarny lub byl mocniej
znieksztalcony niz przed warm-present.

**Zmiana:** warm-present jest teraz wylaczony domyslnie. Dostepny jest
tylko przez `KOBUZ_D3D11_WARM_PRESENT=1` jako celowy wariant diagnostyczny.
Dodano opcjonalne `KOBUZ_D3D11_TIMING=1` z logiem `KLOG("video", ...)`
zdarzen `open_begin`, `warm_present`, `make_views`, `open_end`,
`first_push` i `first_present`.

**Dowod:** porownanie OpenNOW: d3d11/d3d12 sink jest skonfigurowany bez
recenznego wczesnego czarnego `Present`; GStreamer wariant korzysta z
normalnej kolejki prezentacji oraz watchdoga startup/keyframe. Miejscowy
benchmark D3D11VA nie wykonuje warm-present i potwierdzil dzialanie.

**Status:** zweryfikowane lokalnie tylko kompilacja/testami, bez nowej sesji
live. Niezweryfikowane organoleptycznie. Warm-present nie jest juz domyslnie
uruchamiany.

## 2026-11-28 — pierwszy prezent D3D11

**Problem:** `open()` budował swapchain, urządzenie, shadery i widoki,
ale pierwszy przekaz obrazu był jednocześnie pierwszym `Present()`.
`make_views()` i pipeline Y/UV także uruchamiały się dopiero przy pierwszej
dekodowanej klatce. Dla 1280×720@60 fps pierwszy okres może obejmować
rozgrzewanie DXGI/D3D11.

**Zmiana:** przed rozpoczęciem strumienia `make_renderer()` czyszczy
backbuffer i wykonuje jeden wczesny prezent z `Present(0,0)`, a następnie
`Flush()`. Sposób nie zmienia dekodowania, SRTP ani układu H.264.

**Dowód kodu:** benchmark potwierdził, że D3D11VA ma 60 ms `first frame`
i zerowy copy; w produkcyjnym `D3D11Player::open()` nie było jeszcze
prezentacji przed strumieniem. Komentarz i pomiar są opisane w
`docs/RENDER_BENCHMARK.md`.

**Dalszy test live:** uruchomić `kobuz --play` 5× z nowym seatem i zarejestrować
czy artefakty przez pierwsze 1–3 s znikają. Zalecany pomiar:
`QPC` dla `open()`, pierwszego `push()`, pierwszego `Present()` i pierwszego
widocznego obrazu; logować tylko opcjonalnie w czasie diagnostyki.
Niezweryfikowane, bez żywego seatu: korzystność tej poprawki na rzeczywistym
kodzie live jeszcze nie jest potwierdzona.

## 2026-11-28 — zakres adaptacyjnego pre-roll audio

**Problem:** `preroll_ms` startował od 80 ms, ale przy każdym underrunie
rosło o 5 ms aż do 200 ms, co odpowiada obserwacji 85 → 200 ms i
~64 underrunów/3 min.

**Zmiana:** pre-roll jest ograniczony do zakresu 60–80 ms. Po 20 s bez
adaptacji może zejść o 5 ms do 60 ms; underrun podnosi go o 5 ms, ale
tylko do 80 ms. Nie ruszono SRTP ani dekodowania Opus.

**Dowód:** stałe i ścieżka w `src/media/audio_player.cpp` są zgodne ze
wzorcem opisanym w `docs/PROTOCOL_FINDINGS.md` §10: start 80 ms,
floor 60 ms, krok 5 ms, stabilizacja 20 s.

**Dalszy test live:** sesja 180 s z logiem co 1 s; ocenić czy
`preroll_ms` pozostaje 60–80 i `underruns` jest <10/min.
Niezweryfikowane bez live tokena.

## 2026-11-28 — plan testu 3600 s i ryzyka

**Token i seat:** `tools/run_session.ps1` odświeża token przed nowym seatem,
ma ograniczony reuse 120 s i próbuje `create`/`RESUME` do 4 razy.
`tools/clauncher/main.py` zapisuje `session_id` natychmiast i wykrywa
martwy seat (`errorCode=1` oraz brak `connectionInfo`) zamiast czekać
na kolejkę. To jest istniejąca baza dla 3600 s; klient sam nie musi
wykonywać odświeżania w pętli sesji.

**Proponowany test:** 1) 60 s smoke z nowym seatem i pełnymi telemetry
logami; 2) 15 min z kontrolą FPS, pakietów SRTP, underrunów, pamięci
i handoff/transport; 3) 3600 s z takim samym buildem i jednym seatem.
Co 60 s zapisać PID, WorkingSet/PrivateBytes, licznik klatek wideo,
pakietów audio, underruny, pre-roll, błędy dekodera i `GetForegroundWindow`.

**Ryzyka:** Zmienność dostępności/reuse seatu, wygaśnięcie tokenu albo
handoffu, FEC/NACK i skoki `frame_index`, utrata focusu/Alt+Tab,
rosnący PMM/heap w PCM/FFmpeg/WASAPI, `D3D11` zwalnianie ramek albo
nieoczekiwane zamknięcie SCTP/RTSP. Niezweryfikowane bez 3600 s live;
nie dodano testu automatycznego ani zmiany refreshu w czasie sesji.

## 2026-11-28 — analiza „ścinanego" inputu i zarządzanie rdzeniami

**Objaw do rozdzielenia od jitteru obrazu:** płynność gry zależy jednocześnie
od opóźnienia WM_INPUT → kolejka → SCTP, częstotliwości i regularności
prezentacji klatki oraz czasu dostarczenia komend do serwera. Należy mierzyć
całe opóźnienie, nie oceniać tylko na podstawie FPS.

**Obecny tor inputu:** urządzenie dostarcza WM_INPUT do osobnego wątku
Raw Input, który zbiera maksymalnie 512 zdarzeń. Wątek główny co 10 ms
przenosi ruch i klawisze do SCTP; ruch jest dodatkowo koalescowany co 8 ms,
a wielkie deltę rozbijane na pakiety po -32768/+32767. Jest to potencjalne
źródło regularnego 8–10 ms kroku, a przy obciążeniu CPU — większych skoków.
Nie jest dowodem, że 10 ms musi występować — to granica na rejestrowaniu
zmiany, a nie gwarancja opóźnienia.

**Potencjalne przyczyny „ścinania":**

1. Nadmiar synchronizacji/wątków: main loop śpi 1–20 ms w kilku miejscach,
   input ma osobny wątek, Raw Input kolejny wątek, audio trzeci. Na 2
   logical processors to może częściej przetasować gotowe wątki niż na mocnym
   CPU, zwłaszcza gdy wątki konkurują z usługami Windows i Vx/VSync.
2. Koalescencja 8 ms przy 60–125 pakietach/s może kumulować myszę, zamiast
   zachować pełną częstotliwość sygnału. 16 ms zachowanie było wcześniej
   uznane za zbyt szarpane; obecne 8 ms jest kompromisem, ale nadal powinno
   być porównane z trybem natychmiastowym i 4 ms.
3. `usrsctp_sendv()` inputu może być wołane z wątku InputPump, a `poll()`,
   `inject()` i `flush_tx()` z wątku głównego. Szczegółowe własności
   bezpieczeństwa wątków usrsctp powinny zostać potwierdzone testem; dodanie
   przypadkowej kolejki nie może utworzyć kolejnego opóźnienia.
4. Zamiast liczyć opóźnienie od surowego `lLastX`, czas `now_us()` jest
   tworzone dopiero po agregacji i po `poll()`. W kodzie brak znacznika
   czasu przychodzącego z WM_INPUT. Nie wiadomo więc, ile czasu spędza ruch
   w kolejce.
5. Klatka ma osobny timer i jest zależna od pętli głównej: wątek video
   wyleciający z `recv` i prezentowanie po dekompilowaniu AU współdzieli CPU
   z pollami. Oficjalny/native/OpenNow może używać zdarzeń i wyższej
   priorytetyzacji; bez pomiaru nie należy przypisywać problemu samemu SRTP.

**Najbardziej obiecujący wariant na N3350:** jeden niezależny wątek inputu
przy priorytecie + co najmniej jeden osobny wątek transportu, bez spin
głównego, bez wake co 1 ms bez danych i bez blokowania `poll()` na D3D11.
Raw WM_INPUT powinien dodawać timestamp i dy/dx do kolejki SPSC, input pump
powinien łączyć tylko jednorodne ruchy, a wysyłanie PR-SCTP powinno działać
po jednym właścicielu usrsctp. Szybkość ma wynikać z krótkich, przewidywalnych
ścieżek: WM_INPUT → kolejka → SCTP, a nie z „więcej priorytetów” wszędzie.

**Zarządzanie rdzeniami — plan lokalny:**

- Zmierzyć `GetLogicalProcessorInformation`, affinity i `%CPU` osobno dla:
  wątku głównego, Raw Input, InputPump, audio, usrsctp/DTLS i workerów D3D11.
- Najpierw bez affinities sprawdzić p50/p95 dla opóźnienia WM_INPUT i
  błyskawiczności klatki.
- Próby: wszystkie rdzenie, core0, core1, oraz dedicate/bedzie:
  mały proces input/DTLS na core0, video/audio na core1. Nie stosować
  twardego przypięcia procesu, które przenosi wszystko na jeden core i może
  pogarszać; testować pojedyncze wątki krytyczne.
- Priorytety rozsądnie: `INPUT`/`TIME_CRITICAL` tylko po lokalnym teście,
  nie przez ustawianie priorytetu dla wszystkich wątków. Dla transportu:
  `THREAD_PRIORITY_ABOVE_NORMAL`; dla Raw/Input pump: `HIGHEST`, ale tylko
  jeśli pomiar potwierdzi stabilność. MMCSS może działać dla audio.
- Niekoherencja jest gorsza niż wolniejszy lecz przewidywalny rendering:
  N3350 ma ograniczony cache i dwa logical core, więc często 60 fps z
  8–12 ms wariancji może być lepsze niż 60 fps z sporadycznymi 40 ms stallami.

**Konkretne pomiary, które agent powinien dodać opcjonalnie:**

1. timestamp `QPC` w `RawInputSource::push_raw`, w `poll`, tuż przed
   `usrsctp_sendv()` i po zwrocie.
2. histogram opóźnienia dy/dx: p50/p95/p99, max oraz liczba ramek >8/16/33 ms.
3. okresy: `WM_INPUT` co zdarzenie, flush mouse co 4/8/16 ms, SCTP send,
   receive/video frame. Dodatkowo `present` od 1. klatki i GPU event.
4. counters: liczba zdarzeń w kolejce, dropy kolejki, pakiety na sek.
   pakiety spóźnione/expired, użycie CPU per wątek i `%DPC/Interrupt`.
5. warianty eksperymentalne bez zmiany w produkcji:
   4/8/16 ms mouse flush, natychmiastowy flush przy button/key, jeden
   2-ms bucket vs bez buforu, RT priority vs normal, i affinity na każdy core.

**Kryterium sukcesu dla wrażenia gry:** nie szukać tylko średniej.
Cel: p95 mouse-to-SCTP <8 ms na N3350, p99 <16 ms przy normalnym obciążeniu,
brak „długich" stallów >33 ms, 99% klawiszy i przycisków wysłanych natychmiast
(bez koalescencji). Dodatkowo 60 FPS prezentacji z p95 frame jitter <16.7 ms.
Te progi są hipotezą do zweryfikowania — nie są zgłoszone jako osiągnięte.
