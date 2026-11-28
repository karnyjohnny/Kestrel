"""Niealezne wyprowadzenie kluczy SRTP z KMI (AES-256 CM PRF) przez openssl CLI."""
import pathlib
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
kmi = (ROOT / "kobuz_debug/rust_kmi.bin").read_bytes()
master_key = kmi[32:64]
master_salt = kmi[76:88]
print("master_key", master_key.hex())
print("master_salt", master_salt.hex())


def aes256_ecb(key: bytes, block: bytes) -> bytes:
    result = subprocess.run(
        ["openssl", "enc", "-aes-256-ecb", "-K", key.hex(), "-nopad", "-nosalt"],
        input=block, capture_output=True, check=True)
    return result.stdout


def derive(label: int, length: int) -> bytes:
    salt = bytearray(master_salt)
    salt[7] ^= label
    out = bytearray()
    round_no = 0
    while len(out) < length:
        block = bytes(salt) + b"\x00\x00" + round_no.to_bytes(2, "big")
        out += aes256_ecb(master_key, block)
        round_no += 1
    return bytes(out[:length])


key = derive(0x00, 32)
salt = derive(0x02, 12)
print("session_key", key.hex())
print("session_salt", salt.hex())

probe = (ROOT / "kobuz_debug/probe_gcm_key.bin").read_bytes()
print("kobuz_key   ", probe[:32].hex())
print("kobuz_salt  ", probe[32:].hex())
print("ZGODNE:", key == probe[:32] and salt == probe[32:])
