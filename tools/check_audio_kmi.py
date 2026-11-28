"""Niezalezne sprawdzenie eksportera DTLS-SRTP (RFC 5705) z zrzutow kobuz_debug.

Uzycie: python tools/check_audio_kmi.py
Porownuje SHA-256 KMI policzonego w Pythonie z odciskiem zapisanym przez
kobuz w kobuz_debug/crypto.log. Nie wypisuje surowych kluczy.
"""
import hashlib
import hmac
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
DBG = ROOT / "kobuz_debug"


def prf(secret: bytes, label: bytes, seed: bytes, length: int) -> bytes:
    """TLS 1.2 PRF z SHA-256 (RFC 5246)."""
    label_seed = label + seed
    out = bytearray()
    a = hmac.new(secret, label_seed, hashlib.sha256).digest()
    while len(out) < length:
        out += hmac.new(secret, a + label_seed, hashlib.sha256).digest()
        if len(out) < length:
            a = hmac.new(secret, a, hashlib.sha256).digest()
    return bytes(out[:length])


def main() -> int:
    randoms = (DBG / "dtls_randoms.bin").read_bytes()
    client_random, server_random = randoms[:32], randoms[32:64]
    keylog = (DBG / "dtls_keys.txt").read_text().strip().splitlines()[-1].split()
    logged_client_random = bytes.fromhex(keylog[1])
    master = bytes.fromhex(keylog[2])
    kmi = (DBG / "audio_kmi.bin").read_bytes()

    log = (DBG / "crypto.log").read_text(errors="replace")
    logged_fp = ""
    for line in log.splitlines():
        if "DTLS exporter len=60" in line or "DTLS exporter master_sha" in line:
            logged_fp = line.split("kmi_sha=")[-1][:16]

    print(f"client_random zgodny z keylogiem: {client_random == logged_client_random}")
    mine = prf(master, b"EXTRACTOR-dtls_srtp", client_random + server_random, len(kmi))
    print(f"KMI zgodny z kobuzem: {mine == kmi}")
    print(f"SHA-256(KMI) kobuz : {logged_fp}")
    print(f"SHA-256(KMI) Python: {hashlib.sha256(mine).hexdigest()[:16]}")
    return 0 if mine == kmi else 1


if __name__ == "__main__":
    raise SystemExit(main())
