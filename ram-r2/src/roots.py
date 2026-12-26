from pathlib import Path as P
import shutil,os,subprocess
base=P(os.environ["WORK"])/'initroot'
k=P(os.environ['K'])
for kind in ('a','b'):
 dest=P(kind)/'root'
 if not dest.exists():shutil.copytree(base,dest,symlinks=True)
 def install(source,name,mode):
    p=dest/name
    shutil.copyfile('src/'+source,p)
    p.chmod(mode)
 install('diag-led','sbin/diag-led',0o755)
 install('04_diag','lib/preinit/04_diag',0o644)
 install('lanled','etc/init.d/lanled',0o755)
 install('lan-watch','usr/sbin/lan-watch',0o755)
 p=dest/'etc/rc.d/S24lanled'
 if not p.is_symlink():p.symlink_to('../init.d/lanled')
 fn='etc/init.d/sbe1v1k'
 s=(base/fn).read_text()
 s=s.replace("for module in qca-ssdk qca-nss-ppe qca-nss-dp; do", """for module in qca-ssdk qca-nss-ppe qca-nss-dp; do
        case "$module" in
            qca-ssdk|pcs-qcom-ipq9574) /sbin/diag-led red || : ;;
            qca-nss-ppe|qcom-ppe) /sbin/diag-led magenta || : ;;
            qca-nss-dp) /sbin/diag-led yellow || : ;;
        esac""")
 s=s[:s.index('\tfor dev in eth0')] + '''    /sbin/diag-led yellow || :
    touch /tmp/.sbe1v1k-drivers
    for dev in eth0 eth1 eth2 eth3; do
        [ -d "/sys/class/net/$dev" ] || sbe1v1k_log "$dev pending or unavailable after initial probe"
    done
    sbe1v1k_log 'LAN target 192.168.8.1/24; uplink off; Wi-Fi off'
    return 0
}
'''
 banner=dest/'etc/banner'
 original=(base/'etc/banner').read_text()
 if kind=='b':
    s=s.replace('for module in qcom_ppe pcs_qcom_ipq9574 ath12k ecm','for module in qca_ssdk qca_nss_ppe qca_nss_dp ath12k ecm').replace('for module in qca-ssdk qca-nss-ppe qca-nss-dp;', 'for module in pcs-qcom-ipq9574 qcom-ppe;').replace('for dev in eth0 eth1 eth2 eth3;','for dev in eth2 eth3;')
    q='etc/board.d/02_network'
    (dest/q).write_text((base/q).read_text().replace('"eth0 eth2 eth3"','"eth2 eth3"'))
    m=dest/'lib/modules/6.12.122'
    for f in m.glob('*.ko'):f.unlink()
    for ko in (k/'drivers/net/pcs/pcs-qcom-ipq9574.ko',k/'drivers/net/ethernet/qualcomm/ppe/qcom-ppe.ko'):
        subprocess.run([os.environ['CROSS_COMPILE']+'strip','--strip-debug','--remove-section=.comment','--remove-section=.note.gnu.build-id','-o',str(m/ko.name),str(ko)],check=True)
        (m/ko.name).chmod(0o644)
    for q in ['lib/firmware/ath12k','usr/share/licenses/sbe1v1k-radio']:
        # Keep notices if any associated firmware remains (regulatory.db).
        if q.startswith('lib/') and (dest/q).is_dir():shutil.rmtree(dest/q)
    for q in ['sbe1v1k-wifi','sbe1v1k-ppe','sbe1v1k-caldata','sbe1v1k-sample-ds']:
        (dest/'usr/sbin'/q).unlink(missing_ok=True)
    original+=' Native diagnostic B | 1G only | no QSDK / no Wi-Fi\n'
 else:
    original+=' Diagnostic A | QSDK 12.5 | UNIPHY clock fallback\n'
 banner.write_text(original)
 (dest/fn).write_text(s)
 p=dest/'usr/sbin/sbe1v1k-status'
 p.write_text((base/'usr/sbin/sbe1v1k-status').read_text().replace("qca|ath12k|", "qca|qcom_ppe|pcs_qcom|ath12k|")+'\nip -br addr\n')
 print(kind, len(list((dest/'lib/modules').rglob('*.ko'))))
