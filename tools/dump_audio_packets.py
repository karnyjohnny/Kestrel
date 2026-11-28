import pathlib
import struct

ROOT = pathlib.Path(__file__).resolve().parent.parent
data = (ROOT / "kobuz_debug/audio_rtp_probe.bin").read_bytes()
offset = 0
index = 0
while offset + 2 <= len(data):
    length = struct.unpack_from("<H", data, offset)[0]
    offset += 2
    if length == 0 or offset + length > len(data):
        break
    packet = data[offset:offset + length]
    offset += length
    print(f"#{index} len={length}")
    print("  " + " ".join(f"{b:02x}" for b in packet[:64]))
    index += 1
