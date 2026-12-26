"""Check the SBE1V1K ath12k and wired RAM-test DTB with the Python 3 standard library."""
import struct
import sys
from pathlib import Path

raw = Path(sys.argv[1]).read_bytes()
magic, total, off, strings, reserve, version, last, cpu, slen, length = struct.unpack_from('>10I', raw)
assert magic == 0xd00dfeed and total <= len(raw)
stack, nodes = [], {}
end = off + length
while off < end:
    tok, = struct.unpack_from('>I', raw, off)
    off += 4
    if tok == 1:
        stop = raw.index(b'\0', off, end)
        stack.append(raw[off:stop].decode())
        off = (stop + 4) & ~3
        nodes['/'.join(stack)] = {}
    elif tok == 2:
        stack.pop()
    elif tok == 3:
        n, s = struct.unpack_from('>2I', raw, off)
        off += 8
        s += strings
        key = raw[s:raw.index(b'\0', s, strings+slen)].decode()
        nodes['/'.join(stack)][key] = raw[off:off+n]
        off = (off + n + 3) & ~3
    elif tok == 9:
        break
    else:
        assert tok == 4

def words(blob):
    return tuple(i for (i,) in struct.iter_unpack('>I', blob))

def compatible(name):
    return [p for p, n in nodes.items() if name.encode() in n.get('compatible', b'').split(b'\0')]

assert '' in compatible('spectrum,sbe1v1k')
assert len(compatible('qcom,nss-dp')) == 4
assert compatible('qcom,nss-ppe') == ['/soc@0/nss-ppe']
assert not compatible('qcom,ipq9574-ppe')
mdio = '/soc@0/mdio@90000'
assert nodes[mdio]['status'] == b'okay\0'
assert nodes[mdio + '/ethernet-phy@0']['compatible'] == b'ethernet-phy-ieee802.3-c45\0'
for j,(port,addr) in enumerate([(6,0),(5,28),(3,18),(4,19)]):
    name = nodes['/aliases'][f'ethernet{j}'].rstrip(b'\0').decode()
    n = nodes[name]
    assert words(n['qcom,id']) == (port,)
    assert words(n['qcom,phy-mdio-addr']) == (addr,)
    assert n['mdio-bus'] == nodes[mdio]['phandle'] and 'qcom,link-poll' in n
    assert n['phy-mode'] == (b'usxgmii\0' if not j else b"sgmii\0" if j == 1 else b"qsgmii\0")
    assert 'qcom,ppe-offload-disabled' not in n
assert len(compatible('qcom,edma')) == 1
edma = nodes[compatible('qcom,edma')[0]]
irqs = list(struct.iter_unpack('>3I',edma['interrupts']))
assert [i for _,i,_ in irqs] == [*range(367,385), *range(509,499,-1), 351,352,353,354,261,364,332,356,365,333,357,366,334,358]
assert words(edma['qcom,txdesc-map']) == tuple([*range(8,32), 4,5,6,7])
for name in ('spi@78b5000','spi@79b0000','mmc@7804000'):
    assert nodes['/soc@0/' + name]['status'] == b'disabled\0'
assert not any(p.endswith('/flash@0') for p in nodes)
print("PASS: SBE1V1K, QSDK 12.5 4x DP + MDIO, 42 EDMA IRQs, 28 TX descriptors, no native PPE, NOR/NAND/eMMC off")

assert len(compatible("pci17cb,1109")) == 3
expected = [
    ("10000000", "fc000", 26, 1),
    ("20000000", "8c000", 29, 4),
    ("18000000", "f4000", 32, 2),
]
endpoints = {}
for domain, (base, phy, reset, bdf) in enumerate(expected, 1):
    host_name = f"/soc@0/pcie@{base}"
    host = nodes[host_name]
    phys = nodes[f"/soc@0/phy@{phy}"]
    assert host['status'] == phys['status'] == b'okay\0'
    assert host['phys'] == phys['phandle']
    assert words(host["linux,pci-domain"]) == (domain,)
    assert words(host["perst-gpios"])[1:] == (reset, 1)
    assert words(host["wake-gpios"])[1:] == (reset + 1, 1)
    radio_name = host_name + '/pcie@0/wifi@0'
    radio = nodes[radio_name]
    assert radio['compatible'] == b'pci17cb,1109\0'
    assert radio['qcom,calibration-variant'] == f'Askey-SBE1V1K_{bdf}\0'.encode()
    assert ('qcom,wsi-controller' in radio) == (domain == 2)
    assert 'nvmem-cells' not in radio
    for port in [0, 1]:
        endpoints[domain, port] = nodes[f'{radio_name}/ports/port@{port}/endpoint']
for domain in (1, 2, 3):
    tx = endpoints[domain, 0]
    rx = endpoints[domain % 3 + 1, 1]
    assert tx['remote-endpoint'] == rx['phandle']
    assert rx['remote-endpoint'] == tx['phandle']
assert words(nodes['/reserved-memory/tzapp@49b00000']['reg']) == (0, 0x49b00000, 0, 0x600000)
if '--cma' in sys.argv[2:]:
    cma = nodes['/reserved-memory/linux,cma']
    assert words(cma['size']) == (0, 0x10000000)
    assert words(cma['alignment']) == (0, 0x400000)
    assert words(cma['alloc-ranges']) == (0, 0x40000000, 0, 0xc0000000)
    assert 'reusable' in cma and 'linux,cma-default' in cma and 'no-map' not in cma
    print("PASS: reusable board-specific DMA CMA pool, 256 MiB")
else:
    assert '/reserved-memory/linux,cma' not in nodes
print('PASS: SBE1V1K 3x PCIe with PHY, BDF variants 1/4/2, WSI ring and pcie2 controller, TZAPP reserved')
