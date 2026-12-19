"""Maxwell instruction words and the offline translator run the test_dmsh_android_* tests share (no tests of its own)."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

PT, RZ = 7, 255
SCHED = 0x001f8000fc0007e0

NOP = 0x50b0000000070f00

EXIT = 0xe30000000007000f

SR_TID_X = 0x21

def op(top, shift, **fields):
    bit = dict(rd=0, a=8, b=20, guard=16)
    v = top << shift | PT << 16
    for k, value in fields.items(): v |= value << bit[k]
    return v

def s2r_tid(rd): return op(0xf0c8, 48) | SR_TID_X << 20 | rd

def sts(rd, offset): return op(0xef58, 48, rd=rd, a=RZ) | 4 << 48 | offset << 20

def code(*insts):
    out = b''
    for k in range(0, len(insts), 3):
        out += struct.pack('<4Q', SCHED, *(tuple(insts[k:k + 3]) + (NOP, NOP))[:3])
    return out

def opcodes(spv):
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    offset = 5
    while offset < len(words):
        word = words[offset]
        yield word & 0xFFFF
        offset += word >> 16


def translate(test, binary, **options):
    with tempfile.TemporaryDirectory(prefix='dmsh-spv-') as temporary:
        work = Path(temporary)
        code_file = work / 'k.bin'
        code_file.write_bytes(binary)
        job = dict(key='k', stage='cs', arch='sm50', code=str(code_file), tex={}, img={},
                   attr={}, fout={}, local=[32, 1, 1], shared=0x1000, debug=True)
        job.update(options)
        jobs = work / 'jobs.json'
        jobs.write_text(json.dumps([job]), encoding='utf-8')
        result = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(jobs), temporary], capture_output=True, text=True)
        test.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = work / 'k.spv'
        test.assertTrue(output.is_file(), result.stdout + result.stderr)
        if validator := shutil.which('spirv-val'):
            result = subprocess.run([validator, '--target-env', 'vulkan1.2', str(output)], capture_output=True, text=True)
            test.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return output.read_bytes()
