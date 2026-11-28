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
        a = hmac.new(secret, a, hashlib.sha256).digest()
        out += hmac.new(secret, a + label_seed, hashlib.sha256).digest()
    return bytes(out[:length])


def main() -> None:
    randoms = (DBG / "dtls_randoms.bin").read_bytes()
    client_random, server_random = randoms[:32], randoms[32:64]
    master = bytes.fromhex((DBG / "dtls_keys.txt").read_text().strip().splitlines()[-1].split()[2])

    label = b"EXTRACTOR-dtls_srtp"
    for name, seed in [("swap", server_random + client_random),
                       ("client_only", client_random),
                       ("server_only", server_random)]:
        for length in (60, 88):
            kmi = prf(master, label, seed, length)
            (DBG / f"kmi_{name}_{length}.bin").write_bytes(kmi)
            print(f"kmi_{name}_{length}.bin sha={hashlib.sha256(kmi).hexdigest()[:16]}")


if __name__ == "__main__":
    main()
