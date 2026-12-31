"""Save a WP8_FB framebuffer file as a PNG. Standard library only."""
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: fb_png.py framebuffer out.png')
    with open(sys.argv[1], 'rb') as file:
        data = file.read()
    if len(data) < 16:
        sys.exit('not a framebuffer')
    magic, width, height, frames = struct.unpack_from('<4sIII', data)
    if magic != b'WPFB' or not 0 < width <= 4096 or not 0 < height <= 4096 or len(data) != 16 + 4*width*height:
        sys.exit('not a framebuffer')
    rows = bytearray()
    for y in range(height):
        line = data[16 + 4*width*y:16 + 4*width*(y+1)]
        rgb = bytearray(3*width)
        rgb[0::3], rgb[1::3], rgb[2::3] = line[2::4], line[1::4], line[0::4]
        rows += b'\0' + rgb
    with open(sys.argv[2], 'wb') as out:
        out.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                  + chunk(b'IDAT', zlib.compress(bytes(rows))) + chunk(b'IEND', b''))
    print(f'{width}x{height}, {frames} surface updates')


if __name__ == '__main__':
    main()
