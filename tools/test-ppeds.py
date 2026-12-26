"""Exercise extracted C routines with software registers; no target code is loaded."""
from pathlib import Path
import sys, tempfile, subprocess
root = Path(sys.argv[1] if len(sys.argv)>1 else ".").resolve()
d = root/"qca-nss-dp/hal/dp_ops/edma_dp/edma_v2"
p = root/"qca-nss-ppe/drv/ppe_ds"
edma = (d/"edma_ppeds.c").read_text()
ppe = (p/"ppe_ds.c").read_text()

def function(src, signature):
    start=src.index(signature)
    return src[start:src.index("\n}",start)+2]+"\n"

prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t u64, dma_addr_t;
typedef uint32_t u32;
typedef uint16_t u16;
#define U32_MAX UINT32_MAX
#define U16_MAX UINT16_MAX
#define is_power_of_2(a) ((a)!=0 && ((a)&((a)-1))==0)
#define IS_ALIGNED(a,n) (!((a)% (n)))
#define container_of(p,t,m) ((t*)((char*)(p) - offsetof(t,m)))
#define unlikely(a) (a)
#define likely(a) (a)
#define min(a,b) ((a)<(b)?(a):(b))
#define WARN_ON_ONCE(a) (a)
#define WRITE_ONCE(a,b) ((a)=(b))
#define spin_lock_bh(a) assert(++*(a)==1)
#define spin_unlock_bh(a) assert(--*(a)==0)
#define atomic64_add(a,b) (*(b)+=(a))
#define dma_rmb() ((void)0)
#define dma_wmb() ((void)0)
#define mb() ((void)0)
struct nss_dp_ppeds_rx_fill_elem { u32 opaque_lo, opaque_hi; u64 buff_addr; };
struct completion { unsigned long cookie; };
typedef struct handle { u32 ppe2tcl_num_desc, reo2ppe_num_desc;
 struct nss_dp_ppeds_rx_fill_elem rx_fill_arr[1024]; struct completion tx_cmpl_arr[1024]; } nss_dp_ppeds_handle_t;
typedef struct { u32 reserved; } ppe_ds_wlan_handle_t;
struct edma_rxfill_desc { u32 word0,word1,word2,word3; };
struct edma_rxfill_ring { u32 count,prod_idx,alloc_size,ring_id; struct edma_rxfill_desc desc[1024]; };
struct edma_txcmpl_desc { u32 word0,word1; };
struct edma_txcmpl_ring { u32 id,count,cons_idx; struct edma_txcmpl_desc desc[1024]; };
struct callbacks { u32 (*rx_fill)(nss_dp_ppeds_handle_t *,u32,u32,u32);
 void (*rx_release)(nss_dp_ppeds_handle_t *,u64); void (*tx_cmpl)(nss_dp_ppeds_handle_t *,u16); };
struct edma_ppeds { nss_dp_ppeds_handle_t ppeds_handle; struct edma_rxfill_ring rxfill_ring;
 struct edma_txcmpl_ring txcmpl_ring; u32 headroom; struct callbacks *ops; };
static struct edma_gbl_ctx {bool enable_ring_util_stats;} edma_gbl_ctx;
#define edma_update_ring_stats(...) assert(0)
#define EDMA_RXFILL_DESC(r,i) (&(r)->desc[i])
#define EDMA_RXFILL_BUFFER_ADDR_SET(d,a) ((d)->word0=(a))
#define EDMA_RXFILL_PACKET_LEN_SET(d,a) ((d)->word1=(a)<<16)
#define EDMA_RXFILL_ENDIAN_SET(d) ((void)0)
#define EDMA_RXFILL_BUF_SIZE_MASK 0xffff
#define EDMA_RXFILL_OPAQUE_GET(d) (((u64)(d)->word3<<32)|(d)->word2)
#define EDMA_RXFILL_CONS_IDX_MASK 0xffff
#define EDMA_TXCMPL_PROD_IDX_MASK 0xffff
#define EDMA_TXCMPL_DESC(r,i) (&(r)->desc[i])
#define EDMA_TXCMPL_OPAQUE_GET(d) (((u64)(d)->word1<<32)|(d)->word0)
#define EDMA_DESC_AVAIL_COUNT(h,t,n) (((h)-(t))&((n)-1))
#define EDMA_REG_RXFILL_PROD_IDX(a) (0+(a))
#define EDMA_REG_RXFILL_CONS_IDX(a) (1+(a))
#define EDMA_REG_TXCMPL_PROD_IDX(a) (2+(a))
#define EDMA_REG_TXCMPL_CONS_IDX(a) (3+(a))
static u32 regv[4], want, supply, invalid, released, completed;
#define edma_reg_write(a,b) (regv[(a)]=(b))
#define edma_reg_read(a) regv[(a)]
static u32 post(nss_dp_ppeds_handle_t *h,u32 n,u32 len,u32 head) {
 want=n; assert(len==2048 && head==0); n=min(n,supply);
 for(u32 i=0;i<n;i++) h->rx_fill_arr[i]=(struct nss_dp_ppeds_rx_fill_elem){i+1,0,(i<invalid?0x100000000ULL:0x1000ULL+0x800*i)};
 return n;
}
static void release(nss_dp_ppeds_handle_t *h,u64 cookie) { (void)h;assert(cookie>0 && cookie<=1023);released++; }
static void cmpl(nss_dp_ppeds_handle_t *h,u16 n) {
 for(u32 i=0;i<n;i++) assert(h->tx_cmpl_arr[i].cookie==(0x1234567800000000ULL + completed++));
}
static struct callbacks cbs={post,release,cmpl};
static struct edma_ppeds E={.ops=&cbs,.rxfill_ring={.count=1024,.alloc_size=2048},.txcmpl_ring={.count=1024}};
static u16 in[4],out[4]; static unsigned writes;
struct stats {u64 tx_pkts,rx_pkts;} ppe_ds_node_stats[4];
#define DECL(n,t) static u16 get##n(t *p){(void)p;return in[n];} static void set##n(t *p,u16 v){(void)p;out[n]=v;writes++;}
DECL(0,nss_dp_ppeds_handle_t)
DECL(1,ppe_ds_wlan_handle_t)
DECL(2,ppe_ds_wlan_handle_t)
DECL(3,nss_dp_ppeds_handle_t)
struct wlan_ops {u16 (*get_tcl_cons_idx)(ppe_ds_wlan_handle_t *), (*get_reo_prod_idx)(ppe_ds_wlan_handle_t *);
 void (*set_tcl_prod_idx)(ppe_ds_wlan_handle_t *,u16), (*set_reo_cons_idx)(ppe_ds_wlan_handle_t *,u16);};
struct dp_ops {u16 (*get_rx_prod_idx)(nss_dp_ppeds_handle_t *), (*get_tx_cons_idx)(nss_dp_ppeds_handle_t *);
 void (*set_rx_cons_idx)(nss_dp_ppeds_handle_t *,u16), (*set_tx_prod_idx)(nss_dp_ppeds_handle_t *,u16);};
struct ppe_ds {int index_lock; bool timer_enabled,en_process_irq; u16 last_rx_prod_idx,last_edma_rx_cons_idx,last_edma_tx_prod_idx,last_reo2ppe_cons_idx;
 unsigned hw_node_id; struct wlan_ops *wlan_ops; struct dp_ops *dp_ops; nss_dp_ppeds_handle_t *edma_handle; ppe_ds_wlan_handle_t wlan_handle; };
'''
code = prefix
for signature in ['static bool ppeds_dma_valid(', 'static bool ppeds_ring_valid(', 'static uint32_t edma_ppeds_tx_complete(',
                  'static void edma_ppeds_rx_alloc_buffer(', 'static u32 edma_ppeds_post(',
                  'static uint16_t edma_ppeds_get_rxfill_cons_idx(', 'static void edma_ppeds_set_rxfill_prod_idx(',
                  'static bool edma_ppeds_release_fill(']:
    code += function(edma,signature)
code += function(ppe,'bool ppe_ds_wlan_sync(')
code += r'''
int main(void) {
 struct wlan_ops w={get1,get2,set1,set2};
 struct dp_ops d={get0,get3,set0,set3};
 struct ppe_ds n={.edma_handle=&E.ppeds_handle,.wlan_ops=&w,.dp_ops=&d,.timer_enabled=true,.en_process_irq=true};
 E.ppeds_handle.reo2ppe_num_desc=E.ppeds_handle.ppe2tcl_num_desc=1024;
 assert(ppeds_ring_valid(0xffff8000,1024));
 assert(!ppeds_ring_valid(0xffff8004,1024));
 assert(!ppeds_ring_valid(0,1024) && !ppeds_ring_valid(0x1000,1023));
 assert(!ppeds_ring_valid(0x1000,65536) && !ppeds_ring_valid(0x100000000ULL,1024));
 puts("PASS DMA32 aperture boundary, zero address and ring cardinality");
 supply=1024;
 regv[1]=E.rxfill_ring.prod_idx=1022;
 assert(edma_ppeds_post(&E,65535)==1023 && want==1023);
 assert(regv[0]==1021 && E.rxfill_ring.desc[0].word1==(2048u<<16) && E.rxfill_ring.desc[0].word2==3);
 assert(edma_ppeds_post(&E,99)==0);
 regv[1]=1;
 assert(edma_ppeds_release_fill(&E) && released==1020 && regv[0]==1);
 assert(edma_ppeds_release_fill(&E) && released==1020);
 supply=5;invalid=3;
 assert(edma_ppeds_post(&E,20)==2 && released==1023 && regv[0]==3);
 assert(edma_ppeds_release_fill(&E) && released==1025);
 invalid=5;
 assert(edma_ppeds_post(&E,16)==0 && released==1030 && regv[0]==1);
 puts("PASS RXFILL 1023-credit wrap, partial allocation, invalid DMA, exact stop reclamation");
 E.txcmpl_ring.cons_idx=1021;
 for(int i=0;i<7;i++) E.txcmpl_ring.desc[(1021+i)&1023]=(struct edma_txcmpl_desc){i,0x12345678};
 regv[2]=4;
 assert(edma_ppeds_tx_complete(2,&E.txcmpl_ring)==2 && completed==2);
 assert(edma_ppeds_tx_complete(1024,&E.txcmpl_ring)==5 && completed==7 && regv[3]==4);
 assert(edma_ppeds_tx_complete(1024,&E.txcmpl_ring)==0);
 regv[2]=0xffff;
 assert(edma_ppeds_tx_complete(1024,&E.txcmpl_ring)==0);
 puts("PASS TXCMPL 64-bit RX cookies, wrap, budget, invalid index");
 for(int i=0;i<4097;i++) {
  for(int j=0;j<4;j++) in[j]=(i+j)&1023;
  assert(ppe_ds_wlan_sync(&n.wlan_handle));
  assert(in[0]==out[1] && in[1]==out[0] && in[2]==out[3] && in[3]==out[2]);
  unsigned old=writes;
  assert(ppe_ds_wlan_sync(&n.wlan_handle) && old==writes);
  for(int j=0;j<4;j++) {u16 v=in[j]; in[j]=0xffff; assert(!ppe_ds_wlan_sync(&n.wlan_handle) && old==writes); in[j]=v;}
 }
 assert(ppe_ds_node_stats[0].tx_pkts==4096 && ppe_ds_node_stats[0].rx_pkts==4098);
 n.timer_enabled=false; assert(!ppe_ds_wlan_sync(&n.wlan_handle));
 puts("PASS four doorbells, stale and invalid cursor rejection, 4 wraps, stop gate");
}
'''
with tempfile.TemporaryDirectory(dir=Path.cwd()) as tmp:
    exe = Path(tmp)/'test'
    subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-x','c','-','-o',str(exe)],input=code.encode(),check=True)
    subprocess.run([exe],check=True)
