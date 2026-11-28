# KNOWN ISSUES — ApolloNow-NVST

## Uwaga o repozytorium

Wczesny commit `18473d7` dodał do historii katalog `third_party/tools/`
(LLVM + CMake, ~1 GB). Został on usunięty z HEAD commitem `5b599a6` i jest
ignorowany, ale historia lokalna nadal go zawiera. Repozytorium nie jest
wypychane — nie próbuj przepisywać historii bez polecenia operatora.

## Otwarte

0. Uruchomienie gry Endfield wymaga zalogowania się na konto (e-mail/hasło).
   Kanał inputu działa mechanicznie, ale nie będę prosił operatora o dane logowania
   do gry — pozostaje do decyzji operatora.

1. Brak publicznego interfejsu `NvstClient` — orkiestracja jest w `nvst_probe`.
2. Brak testu stabilności 30 min i integracji z głównym ApolloNow.
3. endpoint z RESUME bywa stary (WSS 501/502/404) — retry po kilku sekundach.
4. Seat wygasa po ~10–15 min — przed testem wygeneruj świeży `--start`.
5. Audio w testach było praktycznie ciszą (brak aktywnej gry) — zgodne z C11.

## Warstwa D3D11 (otwarte)

- Obraz z `nvst_viewer` bywa zniekształcony/artefaktowy mimo `decoded==presented`
  i poprawnego obrazu w offline readbacku. Według `../30-minute-playbook.md` §7.2
  może to być adaptacja bitrate'u/jakości po stronie serwera, nie błąd dekodera.
  Do sprawdzenia przy pierwszym połączeniu do świeżego seatu.
- Test 600 s dla nowego viewera nie został jeszcze wykonany (seat wygasa
  po ~10–15 min, a limit konta blokuje częste restarty).
- `Present(0,0)` odbiega od literalnego wymogu `Present(1,0)` — zmiana celowa,
  udokumentowana w `DECISIONS.md` (zapobiega białemu oknu przy utracie fokusu).

## Rozwiązane w tej sesji

- **BLK-01 (audio HMAC)**: zezwolenie na 20-bajtowy HMAC-SHA1 przy tagu 10 B
  (warunek `expected.size() == kTag` był błędny) + poprawny IV AES-CM
  (48-bitowy indeks w `iv[8..14]`, nie `iv[11]`). KAT z KarnyNow przechodzi.
- **RED**: GFN umieszcza dane redundantne po danych primary; nagłówek primary ma 1 B.
- **DTLS**: `VERIFY_OPTIONAL` + pin fingerprint z DESCRIBE.
- **STUN**: USERNAME `<ufrag_v1><serverBundlePort>:<local_ufrag>`.
- **Wideo**: długość extension RTP z `offset+2/+3`; payload od pierwszego kodu startu Annex-B.
- **mbedTLS**: `MBEDTLS_SSL_DTLS_SRTP` włączone bezpośrednio w `mbedtls_config.h`.
