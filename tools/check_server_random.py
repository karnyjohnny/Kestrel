import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
log = (ROOT / "kobuz_debug/dtls.log").read_text(errors="replace")
randoms = (ROOT / "kobuz_debug/dtls_randoms.bin").read_bytes()
captured = randoms[32:64].hex()

found = []
for line in log.splitlines()[1:]:
    m = re.search(r"RECORD RX len=(\d+) head=([0-9a-f]+)", line)
    if not m:
        continue
    length = int(m.group(1))
    raw = bytes.fromhex(m.group(2))
    if len(raw) < 14 or raw[0] != 0x16 or raw[13] != 0x02:
        continue
    if len(raw) >= 60:
        # record 13 B + handshake header 12 B + version 2 B + random 32 B
        server_random = raw[27:59].hex()
        found.append((length, server_random, server_random == captured))

print(f"captured server_random={captured}")
for length, value, same in found[-5:]:
    print(f"  record len={length} random={value} same={same}")
if not found:
    print("  (brak pelnego ServerHello w logu — KLOG obcina naglowki >=128 B)")
