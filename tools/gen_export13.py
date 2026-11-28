"""KMI wg eksportera DTLS 1.3 (HKDF) do testow offline."""
import hashlib
import hmac
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
DBG = ROOT / "kobuz_debug"
randoms = (DBG / "dtls_randoms.bin").read_bytes()
client_random, server_random = randoms[:32], randoms[32:64]
master = bytes.fromhex((DBG / "dtls_keys.txt").read_text().strip().splitlines()[-1].split()[2])


def hkdf_extract(salt: bytes, ikm: bytes) -> bytes:
    return hmac.new(salt, ikm, hashlib.sha256).digest()


def hkdf_expand(prk: bytes, info: bytes, length: int) -> bytes:
    out = bytearray()
    t = b""
    counter = 1
    while len(out) < length:
        t = hmac.new(prk, t + info + bytes([counter]), hashlib.sha256).digest()
        out += t
        counter += 1
    return bytes(out[:length])


def expand_label(secret: bytes, label: bytes, context: bytes, length: int) -> bytes:
    info = len(label).to_bytes(2, "big") + b"tls13 " + label + len(context).to_bytes(1, "big") + context
    return hkdf_expand(secret, info, length)


for name, context in [
    ("empty", b""),
    ("randoms", client_random + server_random),
]:
    derived = expand_label(master, b"EXTRACTOR-dtls_srtp", context, 48)
    for final_ctx_name, final_ctx in [("empty", b""), ("randoms", client_random + server_random)]:
        kmi = expand_label(derived, b"exporter", final_ctx, 88)
        path = DBG / f"kmi13_{name}_{final_ctx_name}_88.bin"
        path.write_bytes(kmi)
        print(path.name, hashlib.sha256(kmi).hexdigest()[:16])
