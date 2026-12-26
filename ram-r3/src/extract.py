#!/usr/bin/env python3
"""Unpack the pinned, hash-checked official FIT without executing it."""
import ctypes as ct, gzip, pathlib, runpy, sys
P = pathlib.Path
lib = ct.CDLL('libzstd.so.1')
fit = runpy.run_path(str(P(__file__).with_name('verify-fit.py')))
data = fit['parse_fdt'](P(sys.argv[1]).read_bytes())
img = gzip.decompress(fit['fit_images'](data)[0]['data'])
idx = img.index(bytes.fromhex('28b52ffd'))
k = img[idx:]
out = ct.create_string_buffer(80*1024**2)
lib.ZSTD_findFrameCompressedSize.restype = ct.c_size_t
lib.ZSTD_decompress.restype = ct.c_size_t
size = lib.ZSTD_findFrameCompressedSize(k,len(k))
assert 0 < size <= len(k)
n = lib.ZSTD_decompress(out,len(out),k,size)
assert 0 < n <= len(out)
raw = out[:n]
fit['check_cpio'](raw)
P('official.cpio').write_bytes(raw)
off=0
with P('paths.list').open('w') as stream:
    while True:
        assert raw[off:off+6]==b'070701'
        fields=[int(raw[j:j+8],16) for j in range(off+6,off+110,8)]
        name=raw[off+110:off+109+fields[11]].decode()
        if name=='TRAILER!!!':break
        assert not name.startswith('/') and '..' not in name.split('/')
        if fields[1] & 0o170000 in (0o100000,0o040000,0o120000):
            print(name,file=stream)
        off=((off+110+fields[11]+3)&~3)+((fields[6]+3)&~3)
