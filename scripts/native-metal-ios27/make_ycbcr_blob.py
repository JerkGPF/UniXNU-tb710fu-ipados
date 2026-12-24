#!/usr/bin/env python3
"""Turn a compiled Metal .metallib into a C header embedded in NativeMetal."""
import pathlib, sys

src = pathlib.Path(sys.argv[1]).read_bytes()
out = pathlib.Path(sys.argv[2])
lines = [
    '#ifndef TB710FU_YCBCR_SHADER_BLOB_H',
    '#define TB710FU_YCBCR_SHADER_BLOB_H',
    'static const unsigned char kNMV2YCbCrMetalLib[] = {',
    ','.join(str(b) for b in src),
    '};',
    f'static const unsigned long kNMV2YCbCrMetalLibLen = {len(src)}ul;',
    '#endif',
]
out.write_text('\n'.join(lines) + '\n')
print(f'embedded {len(src)} bytes from {sys.argv[1]} into {sys.argv[2]}')
