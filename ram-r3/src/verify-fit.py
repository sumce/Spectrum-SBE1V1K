#!/usr/bin/env python3
"""Read-only checks for an inline arm64 SBE1V1K initramfs FIT and its kernel build."""
import argparse
import binascii
import ctypes
import gzip
import hashlib
import io
import lzma
from pathlib import Path
import posixpath
import stat
import struct
import sys

MiB = 1 << 20

def check(test, message):
    if not test:
        raise ValueError(message)

def align(n):
    return (n + 3) & -4

def uint(b):
    check(len(b) in (4, 8), 'unexpected integer width')
    return int.from_bytes(b, 'big')

def string(b):
    check(b.endswith(b'\0') and b.count(b'\0') == 1, 'expected one device tree string')
    return b[:-1].decode('ascii')

def parse_fdt(raw):
    magic, size, start, strings, _, version, _, _, nstr, nstruct = struct.unpack_from('>10I', raw)
    end = start + nstruct
    check(magic == 0xd00dfeed and version >= 17 and size <= len(raw), 'bad FDT header')
    check(end <= size and strings + nstr <= size, 'bad FDT bounds')
    stack, nodes, pos = [], {}, start
    while pos + 4 <= end:
        token = uint(raw[pos:pos+4])
        pos += 4
        if token == 1:
            z = raw.index(0, pos, end)
            name = raw[pos:z].decode('ascii')
            check('/' not in name and len(stack) < 64, 'bad node name or depth')
            stack.append(name)
            path = '/'.join(stack) or '/'
            check(path not in nodes, 'duplicate node')
            nodes[path] = {}
            pos = align(z + 1)
        elif token == 2:
            check(stack, 'unexpected node end')
            stack.pop()
        elif token == 3:
            n, off = struct.unpack_from('>II', raw, pos)
            pos += 8
            check(stack and off < nstr and pos + n <= end, 'property outside FDT')
            z = raw.index(0, strings + off, strings + nstr)
            key = raw[strings+off:z].decode('ascii')
            node = nodes['/'.join(stack) or '/']
            check(key not in node, 'duplicate property')
            node[key] = raw[pos:pos+n]
            pos = align(pos+n)
        elif token == 9:
            check(not stack, 'unfinished FDT node')
            return nodes
        else:
            check(token == 4, 'invalid FDT token')
    raise ValueError('missing FDT end')

def fit_images(nodes):
    default = string(nodes['/configurations']['default'])
    check(default == 'config@rtq7300t-rev0', 'unexpected FIT configuration')
    print('Default configuration:', default)
    cfg = nodes['/configurations/' + default]
    check('ramdisk' not in cfg, 'expected a built-in initramfs')
    result = []
    for key, kind, compression in [('kernel', 'kernel', 'gzip'), ('fdt', 'flat_dt', 'none')]:
        path = '/images/' + string(cfg[key])
        image = nodes[path]
        for prop, want in [('type',kind), ('compression',compression), ('arch','arm64')]:
            check(string(image[prop]) == want, path + ': incorrect ' + prop)
        if key == 'kernel':
            check(string(image['os']) == 'linux', 'expected Linux kernel')
        data = image['data']
        algs = []
        for hpath, hnode in nodes.items():
            if not hpath.startswith(path + '/hash'):
                continue
            alg = string(hnode['algo'])
            check(alg in ('crc32','sha1','sha256','sha512'), 'unsupported FIT hash')
            digest = (struct.pack('>I', binascii.crc32(data)) if alg == 'crc32'
                      else hashlib.new(alg, data).digest())
            check(hnode['value'] == digest, hpath + ': mismatch')
            algs.append(alg)
        check('crc32' in algs and len(set(algs)) >= 2, 'expected two independent image checks')
        print(path, len(data), 'bytes, verified', ', '.join(algs))
        result.append(image)
    return result

def check_board(blob, stage, fit_size, load, footprint, inspect):
    dt = parse_fdt(blob)
    compatible = dt['/']['compatible'].rstrip(b'\0').decode('ascii').split('\0')
    print('Board:', ', '.join(compatible))
    check('spectrum,sbe1v1k' in compatible or 'askey,sbe1v1k' in compatible, 'board mismatch')
    check('qcom,ipq9574' in compatible, 'SoC mismatch')
    alias = string(dt['/chosen']['stdout-path']).split(':',1)[0]
    uart = string(dt['/aliases'][alias]) if not alias.startswith('/') else alias
    check(uart.endswith('@78b1000') and dt[uart].get('status') != b'disabled\0', 'bad UART')
    print('Console:', uart)
    for path, n in dt.items():
        if n.get('device_type') == b'memory\0' and len(n.get('reg',b'')) == 16:
            base, length = struct.unpack('>QQ', n['reg'])
            print('Memory:', hex(base), hex(length) if length else 'size to be provided by bootloader')
        if inspect:
            continue
        if path.startswith('/reserved-memory/') and n.get('status') != b'disabled\0' and 'reg' in n:
            for base, length in struct.iter_unpack('>QQ', n['reg']):
                for addr, size, label in ((load, footprint, 'Image'),(stage, fit_size, 'FIT')):
                    check(addr+size <= base or base+length <= addr, label+' overlaps '+path)
    if not inspect:
        mmc = next(n for path,n in dt.items() if path.endswith('/mmc@7804000'))
        check(string(mmc['status'])=='okay' and uint(mmc['#address-cells'])==1 and uint(mmc['#size-cells'])==0, 'eMMC/ART')
        check(any(n.get('partname')==b'0:ART\0' for n in dt.values()),'missing ART source')
        check(any('gpio-hog' in n and 'output-high' in n and n.get('gpios',b'')[-8:]==struct.pack('>II',60,0) for n in dt.values()),'missing GPIO60 reset')
        check(any(n.get('qcom,tx-drive-strength-milliwatt')==struct.pack('>I',300) for n in dt.values()),'QSGMII amplitude')
        check(any(n.get('cooling-levels')==struct.pack('>IIII',36,72,128,255) for n in dt.values()),'missing fan')
        check({n.get('label') for n in dt.values()} >= {v.encode()+bytes(1) for v in ['lan1','lan2','lan3','wan']},'LAN/WAN labels')
        print('Board: GPIO60 output high, QSGMII 300 mV, PWM fan, ART, 3 LAN + WAN OK')
        for suffix in ('/spi@78b5000', '/spi@79b0000'):
            for path, n in dt.items():
                if path.endswith(suffix):
                    check(n.get('status') == b'disabled\0', 'flash controller active: ' + path)

def check_cpio(archive):
    pos, files = 0, {}
    while True:
        check(archive[pos:pos+6] == b'070701', 'expected newc CPIO')
        fields = [int(archive[i:i+8], 16) for i in range(pos+6,pos+110,8)]
        mode, size, namesize = fields[1], fields[6], fields[11]
        pos += 110
        check(1 <= namesize <= 4096 and archive[pos+namesize-1:pos+namesize] == b'\0', 'bad CPIO name')
        name = archive[pos:pos+namesize-1].decode('utf-8', 'surrogateescape')
        pos = align(pos + namesize)
        if name == 'TRAILER!!!':
            break
        check(pos+size <= len(archive), 'truncated CPIO contents')
        files[posixpath.normpath('/'+name.lstrip('/'))] = (mode, fields[9:11], archive[pos:pos+size])
        pos = align(pos+size)
    for name, numbers in (('/dev/console', [5,1]), ('/dev/null', [1,3])):
        mode, dev, _ = files[name]
        check(stat.S_ISCHR(mode) and dev == numbers, 'bad device '+name)
    for name in ('/dev', '/etc', '/proc', '/sys', '/tmp'):
        check(stat.S_ISDIR(files[name][0]), 'bad directory '+name)
    for name in ('/init','/bin/sh','/bin/mkdir','/bin/mount','/bin/cp','/bin/touch',
                 '/sbin/switch_root','/sbin/init','/sbin/procd','/lib/ld-musl-aarch64.so.1'):
        path = name
        for _ in range(12):
            mode, _, data = files[path]
            if not stat.S_ISLNK(mode):
                break
            path = posixpath.normpath(posixpath.join(posixpath.dirname(path), data.rstrip(b'\0').decode('ascii')))
        check(stat.S_ISREG(mode) and mode & 0o111, 'not executable: '+name)
        if name == '/init':
            check(data.startswith(b'#!/bin/sh\n'), 'unexpected /init interpreter')
        else:
            check(data.startswith(b'\x7fELF\x02\x01') and data[18:20] == b'\xb7\x00', 'expected AArch64: '+name)
    print('CPIO:',len(files),'entries, device nodes, /init, BusyBox, musl loader and procd OK')

def check_build(root, image, dtb, archive):
    check(image == (root/'arch/arm64/boot/Image').read_bytes(), 'Image differs from build')
    check(dtb == (root/'arch/arm64/boot/dts/qcom/ipq9570-sbe1v1k.dtb').read_bytes(), 'DTB differs from build')
    cfg = dict(line.split('=',1) for line in (root/'.config').read_text().splitlines() if line.startswith('CONFIG_'))
    for k in ('ARM64','BLK_DEV_INITRD','INITRAMFS_FORCE','CMDLINE_FORCE','SERIAL_MSM_CONSOLE',
              'SERIAL_EARLYCON','DEVTMPFS','TMPFS','BINFMT_SCRIPT','BINFMT_ELF'):
        check(cfg.get('CONFIG_'+k) == 'y','missing CONFIG_'+k)
    cmdline = cfg['CONFIG_CMDLINE'].strip('"')
    check('console=ttyMSM0,115200n8' in cmdline and 'rdinit=/init' in cmdline, 'unexpected command line')
    if cmdline.encode() not in image:
        print('Note: command line checked via .config only (may be inlined)')
    print('Built-in command line:', cmdline)
    part = (root/'usr/initramfs_inc_data').read_bytes()
    cpio = (archive if archive else root/'usr/initramfs_data.cpio').read_bytes()
    check(part and part in image, 'initramfs blob missing from Image')
    if part.startswith(b'\x28\xb5\x2f\xfd'):
        check(cfg.get('CONFIG_RD_ZSTD') == 'y','missing Zstd initramfs support')
        lib = ctypes.CDLL('libzstd.so.1')
        dec = lib.ZSTD_decompress
        dec.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
        dec.restype = ctypes.c_size_t
        buf = ctypes.create_string_buffer(len(cpio))
        check(dec(buf,len(cpio),part,len(part)) == len(cpio), 'Zstd decompression failed')
        decoded = buf.raw
    elif part.startswith(b'\xfd7zXZ'):
        check(cfg.get('CONFIG_RD_XZ') == 'y','missing XZ initramfs support')
        decoded = lzma.decompress(part)
    elif part.startswith(b'\x1f\x8b'):
        check(cfg.get('CONFIG_RD_GZIP') == 'y','missing gzip initramfs support')
        decoded = gzip.decompress(part)
    else:
        decoded = part
    check(decoded == cpio,'embedded CPIO differs from generated archive')
    print('Embedded initramfs:', len(part), 'bytes, decoded CPIO:', len(cpio), 'bytes')
    check_cpio(cpio)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('itb', type=Path)
    parser.add_argument('--build', type=Path, help='final Linux build tree for Image, DTB, config and initramfs checks')
    parser.add_argument('--cpio', type=Path, help='original uncompressed CPIO if an external CPIO was used in the build')
    parser.add_argument('--stage', type=lambda s: int(s,0), default=0x44000000, help='TFTP staging address')
    parser.add_argument('--inspect',action='store_true',help='inspect the source QWRT FIT without RAM-only policy checks')
    args = parser.parse_args()
    check(args.build or not args.cpio, '--cpio requires --build')
    size = args.itb.stat().st_size
    check(size < 128*MiB, 'unexpected FIT size')
    raw = args.itb.read_bytes()
    print('FIT:',size,'bytes, SHA-256',hashlib.sha256(raw).hexdigest())
    kernel, fdt = fit_images(parse_fdt(raw))
    load, entry = uint(kernel['load']), uint(kernel['entry'])
    with gzip.GzipFile(fileobj=io.BytesIO(kernel['data'])) as gz:
        image = gz.read(128*MiB)
    check(len(image) < 128*MiB and image[56:60] == b'ARM\x64', 'expected arm64 Image')
    offset, footprint = struct.unpack_from('<QQ',image,8)
    check(load == entry and (load-offset) % (2*MiB) == 0, 'unexpected entry or alignment')
    footprint = max(len(image), footprint)
    print('Image:',len(image),'bytes, text_offset',hex(offset), 'RAM',hex(load),'..',hex(load+footprint),'(end excluded)')
    print('Staged FIT:',hex(args.stage),'..',hex(args.stage+size),'(end excluded)')
    check_board(fdt['data'],args.stage,size,load,footprint,args.inspect)
    if args.build:
        check_build(args.build,image,fdt['data'],args.cpio)
    if not args.inspect:
        check(load == 0x42200000 and offset == 0,'unexpected Linux 6.18 load address')
        check(len(image) <= 64*MiB,'decompressed Image exceeds QSDK reference bootm limit')
        check(args.stage >= 0x41000000 and (args.stage+size < 0x48500000 or args.stage >= 0x4aa00000),
              'staging outside QSDK reference TFTP window')
        check(size < 31*MiB,'FIT reaches 31 MiB reference recovery TFTP limit')
        check(args.stage+size <= load or args.stage >= load+footprint, 'staging overlaps kernel footprint')
        print('Static checks passed. Bootloader, actual RAM and board behavior require hardware checks.')

if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError, EOFError, KeyError, struct.error) as e:
        sys.exit('FAIL: '+str(e))
