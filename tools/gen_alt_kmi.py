"""Generuje alternatywne KMI do testow offline (nie zmienia клienta)."""
import hashlib
import hmac
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
DBG = ROOT / "kobuz_debug"


def prf(secret: bytes, label: bytes, seed: bytes, length: int) -> bytes:
    label_seed = label + seed
    out = bytearray()
    a = hmac.new(secret, label_seed, hashlib.sha256).digest()
    while len(out) < length:
        out += hmac.new(secret, a + label_seed, hashlib.sha256).digest()
        if len(out) < length:
            a = hmac.new(secret, a, hashlib.sha256).digest()
    return bytes(out[:length])


def main() -> None:
    randoms = (DBG / "dtls_randoms.bin").read_bytes()
    client_random, server_random = randoms[:32], randoms[32:64]
    master = bytes.fromhex((DBG / "dtls_keys.txt").read_text().strip().splitlines()[-1].split()[2])

    label = b"EXTRACTOR-dtls_srtp"
    variants = [
        ("swap", server_random + client_random, label),
        ("client_only", client_random, label),
        ("server_only", server_random, label),
        ("ctx0", client_random + server_random + b"\x00\x00", label),
        ("exporter", client_random + server_random, b"EXPORTER-dtls_srtp"),
        ("ctx0_exporter", client_random + server_random + b"\x00\x00",
         b"EXPORTER-dtls_srtp"),
    ]
    for name, seed, lbl in variants:
        for length in (60, 88):
            kmi = prf(master, lbl, seed, length)
            (DBG / f"kmi_{name}_{length}.bin").write_bytes(kmi)
            print(f"kmi_{name}_{length}.bin sha={hashlib.sha256(kmi).hexdigest()[:16]}")


if __name__ == "__main__":
    main()
