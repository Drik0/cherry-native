# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate optional 720p Lite assets beside a page-aligned 1080p set.

Run on a local fsr4/fsr412_lite directory before packaging it. Geometry is
part of the shader ABI, so accept only the known input revision. No weights
or executable modules are distributed with this tool.
"""
import hashlib
from pathlib import Path
from struct import pack_into, unpack_from
import subprocess
import sys

SOURCE_SHA256 = '8b5a74ef6d12cc28a7607e79c9302e5655e70cb1bfd846c863d0eac7eed09a7b'


def page(size):
    return (size+4095) & ~4095


def layout(w, h):
    assert w % 4 == h % 4 == 0
    x, y = w//2, h//2
    a, b = x//2, y//2
    high, low = (x+2)*(y+2), (a+2)*(b+2)
    offset = page(high*32)
    stride = page(offset+high*16)
    assert high*16 + low*32 <= offset
    assert offset + max(high*16,low*32) <= stride
    return dict(x=x, y=y, a=a, b=b, borderX=x+1, borderY=y+1, borderA=a+1,
                borderB=b+1, pitch=x+2, smallPitch=a+2, row=(x+2)*16,
                smallRow=(a+2)*16, high=high, plane=high*16, low=low,
                half=low*16, half4=low*16+4, half8=low*16+8, half12=low*16+12,
                full=low*32, output=offset, index=offset//16, end=offset//16+low,
                stride=stride)


# Only 32-bit integer constants in the indicated passes. A leading minus denotes
# signed type. Matching all occurrences of an image width would change biases.
FIELDS = {
    0: 'row plane',
    1: 'row plane borderX borderY',
    2: '-x -y pitch high smallRow half output',
    3: 'row plane borderX borderY',
    4: 'smallRow half -half full output borderA borderB',
    5: 'a b smallPitch smallRow index end half half4 half8 half12',
    6: 'smallRow half -half full borderA borderB',
    7: 'a b smallPitch x y pitch row low high output',
    8: 'row plane output borderX borderY',
    9: 'row plane output x',
    10: '',
    13: 'x',
}


def shader(data, num, old, new):
    fields = FIELDS[num].split()
    table = {(k.startswith('-'),old[k.lstrip('-')]):new[k.lstrip('-')] for k in fields}
    assert len(table) == len(fields)
    out = bytearray(data)
    assert unpack_from('<I',out)[0] == 0x07230203
    i = 20
    integer_types = {}
    while i < len(out):
        op, words = unpack_from('<HH',out,i)
        assert words and i+4*words <= len(out)
        if op == 21 and words == 4:  # OpTypeInt
            idx, bits, signed = unpack_from('<III',out,i+4)
            if bits == 32:
                integer_types[idx] = bool(signed)
        if op == 43 and words == 4:  # OpConstant
            typ, _, value = unpack_from('<III',out,i+4)
            key = integer_types.get(typ), value
            if key in table:
                pack_into('<I',out,i+12,table.pop(key))
        i += 4*words
    assert not table, (num,table)
    return out


def graph(data, old, new):
    # Packed header, records, operators and immutable weight payload in fsr4_qnn.c.
    out = bytearray(data)
    assert data[:12] == b'FSR4WPK1\x01\0\0\0'
    nt, no, first, _, _, last, payload = unpack_from('<3I2f2I',data,36)
    base = 64+1056
    ops = base+nt*44
    assert ops+no*40+payload == len(data)
    shapes = {(old['y']+2,old['x']+2):(new['y']+2,new['x']+2),
              (old['y'],old['x']):(new['y'],new['x']),
              (old['b'],old['a']):(new['b'],new['a'])}
    for i in [12,24]:
        h,w,c = unpack_from('<III',data,i)
        assert (h,w,c) == (old['y']+2,old['x']+2,16)
        pack_into('<II',out,i,*shapes[h,w])
    for idx in range(nt):
        i = base+44*idx
        tid,kind,n,h,w,c,rank = unpack_from('<7I',data,i)
        assert tid == idx
        if kind in (3,4,8):  # static coefficients
            continue
        assert kind in (0,1,2,5,6,7) and n == 1 and rank == 4
        pack_into('<II',out,i+12,*shapes[h,w])
        if idx in (first,last):
            assert h*w*c == old['plane']
            u,v = shapes[h,w]
            assert u*v*c == new['plane']
    slices = 0
    for i in range(ops,ops+no*40,40):
        op = unpack_from('<I',data,i)[0]
        if op == 8:  # StridedSlice removes the one-pixel border
            assert unpack_from('<4I',data,i+24) == (1,old['y']+1,1,old['x']+1)
            pack_into('<4I',out,i+24,1,new['y']+1,1,new['x']+1)
            slices += 1
    assert slices == 1 and out[-payload:] == data[-payload:]
    return out



def generate(source):
    names = [f'{n:04}.spv' for n in FIELDS] + ['fsr412_lite_zc_s8.wpack', 'fsr412_lite_zc_i8.wpack']
    digest = hashlib.sha256()
    for name in sorted(names + ['weights.bin']):
        digest.update((source / name).read_bytes())
    if digest.hexdigest() != SOURCE_SHA256:
        raise ValueError('Unsupported Lite shader or graph revision')
    old, new = layout(1920, 1080), layout(1280, 720)
    staged = {}
    for name in names:
        original = (source / name).read_bytes()
        if name.endswith('.spv'):
            num = int(name[:4])
            data = shader(original, num, old, new)
            assert shader(data, num, new, old) == original
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=data, check=True)
        else:
            data = graph(original, old, new)
            assert graph(data, new, old) == original
        staged['720_' + name] = data
    return staged


if __name__ == '__main__':
    if len(sys.argv) != 2 or sys.flags.optimize:
        sys.exit('Run python3 fsr4_lite_720.py <fsr4/fsr412_lite> without -O')
    folder = Path(sys.argv[1])
    assets = generate(folder)
    for name, data in assets.items():
        dest = folder / name
        temp = dest.with_suffix(dest.suffix + '.tmp')
        temp.write_bytes(data)
        temp.replace(dest)
    print(f'Validated and wrote {len(assets)} 720p assets')
