"""Rewrap a CRI AHX stream (ADX header type 0x11, the game's voices) as standard MPEG-2
Layer II frames, so that ffmpeg's mp2 decoder can decode it (README "Voices checked").

AHX frames are MPEG-2 Layer II frames (sync FFF5, mono) without padding to the
standard frame length, and their header gives sampling index 0 (22,050 Hz) for
24,000 Hz audio. Each frame (sync FFF5E0C0 to the next) is copied into a 960-byte
frame (160 kbit/s at 24 kHz) with the sampling index set to 1; the zeros after the
frame's own bits are ancillary data to a decoder.

usage: ahx_to_mp2.py IN.ahx OUT.mp2
"""
import struct
import sys

data = open(sys.argv[1], 'rb').read()
if data[0:2] != b'\x80\x00' or data[4] != 0x11:
    sys.exit('not an AHX stream (ADX header type 0x11)')
start = struct.unpack_from('>H', data, 2)[0] + 4
end = data.find(b'AHXE(c)CRI', start)
end = len(data) if end < 0 else end
SYNC = b'\xff\xf5\xe0\xc0'
FRAME = 960  # 144 * 160000 / 24000
positions = []
p = data.find(SYNC, start)
while 0 <= p < end:
    positions.append(p)
    p = data.find(SYNC, p + 4)
out = bytearray()
for i, p in enumerate(positions):
    q = positions[i + 1] if i + 1 < len(positions) else end
    frame = bytearray(data[p:q][:FRAME])
    frame[2] = 0xE4  # bitrate index 14 (160 kbit/s), sampling index 1 (24 kHz)
    out += frame + bytes(FRAME - len(frame))
open(sys.argv[2], 'wb').write(out)
print(f'{len(positions)} frames')
