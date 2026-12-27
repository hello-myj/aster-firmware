"""Compile the actual connection path; exercise lost DHCP completion and retry."""
from pathlib import Path
import unittest
from test_waveshare import run_c
ROOT = Path(__file__).resolve().parents[1]


class WifiRecovery(unittest.TestCase):
    def test_tls_defers_until_sync_without_extending_deadlines(self):
        service = ROOT / 'systems/zephyr/services'
        source = (service / 'aster_time.c').read_text()
        tls = (service / 'aster_http_tls.c').read_text()
        self.assertLess(tls.index('aster_time_wait_for_sync('), tls.index('mbedtls_ssl_init('))
        gate = source[source.index('int aster_time_wait_for_sync('):source.index('static void time_sync_thread(')]
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <errno.h>
#define TIME_SYNC_TIMEOUT_MS 4000
#define K_NO_WAIT 0
static int s_time_synced, s_time_busy, s_time_sync_work, queued;
static int64_t now;
static int64_t k_uptime_get(void) {return now;}
static int atomic_get(int *flag) {return *flag;}
static void k_work_reschedule(int *w, int delay) {assert(w==&s_time_sync_work && !delay);queued++;}
''' + gate + r'''
int main(void) {
    int64_t first=0, second=0;
    s_time_busy=1;
    assert(aster_time_wait_for_sync(&first)==-EAGAIN && queued==0);
    s_time_busy=0;
    for (now=100; now<4100; now+=5)
        assert(aster_time_wait_for_sync(&first)==-EAGAIN && queued==1);
    assert(aster_time_wait_for_sync(&second)==-EAGAIN && queued==2);
    assert(first==12000 && second==16100);
    now=12000;
    assert(aster_time_wait_for_sync(&first)==-ENODATA && queued==2);
    s_time_synced=1;
    assert(!aster_time_wait_for_sync(&second) && queued==2);
}
''')

    def test_scan_queue_with_small_libc_heap(self):
        memory = (ROOT / 'systems/zephyr/core/aster_mem.h').read_text()
        kernel = memory[memory.index('static inline void *aster_net_stack_alloc'):
                        memory.index('#else', memory.index('static inline void *aster_net_stack_alloc'))]
        source = (ROOT / 'platform/esp32s3/wifi.c').read_text()
        start = source.index('static int queue_wifi_job_impl(')
        submit = source[start:source.index('static int queue_wifi_job(', start)]
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
#define K_FOREVER -1
#define K_KERNEL_STACK_RESERVED 0
#define K_KERNEL_STACK_LEN(n) (n)
#define Z_KERNEL_STACK_OBJ_ALIGN 16
#define K_PRIO_PREEMPT(n) (n)
#define ASTER_WIFI_SSID_MAX 32
enum { ASTER_PLAT_WIFI_OP_NONE, ASTER_PLAT_WIFI_OP_SCAN, ASTER_PLAT_WIFI_OP_CONNECT,
       ASTER_PLAT_WIFI_OP_HOTSPOT_START };
static _Alignas(16) uint8_t heap[82660];
static size_t left, starts, submissions;
static void *k_aligned_alloc(size_t align,size_t n) {
    assert(align==16);
    if(n>left)return NULL;
    left-=n;return heap+sizeof(heap)-4-left-n;
}
static void k_free(void *stack){assert(stack!=NULL);}
static void *aster_dram_alloc(size_t n){assert(n>7612);return NULL;}
static int job_mu, job_q, wifi_job, job_scan_n, job_last_result;
static bool job_q_up,job_busy,job_scan_valid;
static void *job_stack;
static uint32_t job_op;
static char job_ssid[33],job_psk[65];
static size_t job_psk_len;
static struct {char ssid[33],psk[65];} hotspot_profile;
static void k_mutex_lock(int *l,int t){assert(!*l && t==K_FOREVER);*l=1;}
static void k_mutex_unlock(int *l){assert(*l);*l=0;}
static void k_work_queue_start(int *q,void *p,size_t n,int prio,void *cfg){
    assert(q==&job_q && !((uintptr_t)p%16) && n==8192 && prio==12 && !cfg);starts++;
}
static int k_work_submit_to_queue(int *q,int *w){
    assert(q==&job_q && w==&wifi_job);submissions++;return 1;
}
''' + kernel + submit + r'''
int main(void){
    left=4096;
    assert(queue_wifi_job_impl(ASTER_PLAT_WIFI_OP_SCAN,NULL,NULL)==-ENOMEM);
    assert(!job_mu&&!job_q_up&&!job_busy&&!starts&&!submissions);
    left=sizeof(heap)-4;
    assert(!aster_dram_alloc(8192));
    assert(!queue_wifi_job_impl(ASTER_PLAT_WIFI_OP_SCAN,NULL,NULL));
    assert(job_busy&&job_op==ASTER_PLAT_WIFI_OP_SCAN&&starts==1&&submissions==1);
    assert(queue_wifi_job_impl(ASTER_PLAT_WIFI_OP_SCAN,NULL,NULL)==-EBUSY);
    job_busy=false;
    assert(!queue_wifi_job_impl(ASTER_PLAT_WIFI_OP_SCAN,NULL,NULL));
    assert(starts==1&&submissions==2&&left==sizeof(heap)-4-8192);
}
''')

    def test_idf_station_wait_releases_power_transition(self):
        source = (ROOT / 'systems/espidf/components/aster_connectivity/wifi_service.c').read_text()
        wait = source[source.index('static int wait_for_ipv4(void)'):
                      source.index('static int connect_ap(')]
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t TickType_t;
typedef uint32_t EventBits_t;
#define pdMS_TO_TICKS(ms) (ms)
#define pdFALSE 0
#define GOT_IP 1
#define STA_DOWN 4
#define ASTER_ESTATE -6
#define ASTER_ETIMEDOUT -8
#define ASTER_ECANCELLED -19
static int events;
static bool down;
static TickType_t start, now, close_after, ip_after;
static TickType_t xTaskGetTickCount(void) { return now; }
static bool aster_power_activity_closing(void) { return now-start >= close_after; }
static unsigned xEventGroupWaitBits(int handle, unsigned mask, int clear, int all, TickType_t delay) {
    assert(handle==events && mask==(GOT_IP|STA_DOWN) && !clear && !all && delay>0);
    if (down) return STA_DOWN;
    TickType_t elapsed=now-start;
    if (ip_after-elapsed<=delay) {
        now=start+ip_after;
        return GOT_IP;
    }
    now+=delay;
    return 0;
}
''' + wait + r'''
int main(void) {
    start=now=UINT32_MAX-25;
    close_after=UINT32_MAX;ip_after=350;
    assert(wait_for_ipv4()==0 && now-start==350);

    now=start;close_after=175;ip_after=UINT32_MAX;
    assert(wait_for_ipv4()==ASTER_ECANCELLED && now-start==200);

    now=start;close_after=0;
    assert(wait_for_ipv4()==ASTER_ECANCELLED && now==start);

    now=start;close_after=UINT32_MAX;
    assert(wait_for_ipv4()==ASTER_ETIMEDOUT && now-start==30000);
    start=now;down=true;
    assert(wait_for_ipv4()==ASTER_ESTATE && now==start);
}
''')

    def test_association_does_not_imply_ipv4(self):
        source = (ROOT / 'platform/esp32s3/wifi.c').read_text()
        helper = source[source.index('static int wifi_wait_ipv4(void)'):
                        source.index('static void wifi_handler(')]
        connect = source[source.index('int aster_plat_wifi_connect('):
                         source.index('int aster_plat_wifi_disconnect(')]
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#define ASTER_WIFI_SSID_MAX 32
#define NET_IPV4_ADDR_LEN 16
#define DHCP_TO_MS 15000
#define CONN_TO_MS 35000
#define WIFI_STATE_COMPLETED 1
#define WIFI_STATE_ASSOCIATED 2
#define WIFI_CHANNEL_ANY 0
#define WIFI_FREQ_BAND_2_4_GHZ 0
#define WIFI_MFP_OPTIONAL 0
#define WIFI_SECURITY_TYPE_NONE 0
#define WIFI_SECURITY_TYPE_PSK 1
#define CONN_WAIT_NONE 0
#define CONN_WAIT_CONNECT 1
#define NET_REQUEST_WIFI_CONNECT 1
#define WIFI_PROFILE_VERSION 1
#define WIFI_KV_ID "wifi"
#define WIFI_KV_KEY "profile"
#define K_FOREVER -1
#define K_NO_WAIT 0
#define K_MSEC(x) (x)
#define LOG_WRN(...) ((void)0)
typedef struct { int state;char ssid[33]; } aster_wifi_status_t;
typedef struct { uint32_t version,psk_len;char ssid[33],psk[65]; } wifi_profile_t;
struct wifi_connect_req_params { const uint8_t *ssid,*psk;int ssid_length,psk_length,channel,band,mfp,timeout,security; };
static int wifi_mu,dhcp_done,conn_done,conn_wait_kind,conn_status;
static void *iface;
static char req_ssid[33],req_psk[65];static unsigned req_psk_len;
static struct {int security;} scan_aps[1];
static int associated,radio_success,event_present,event_result,never_ip;
static int restarts,radio_calls,saves;
static int64_t now,ip_at;
static int wifi_ready(void) { return 0; }
static void k_mutex_lock(int *p,int t) {(void)t;assert(!*p);*p=1;}
static void k_mutex_unlock(int *p) {assert(*p);*p=0;}
static void atomic_set(int *p,int n) {*p=n;}
static int64_t k_uptime_get(void) {return now;}
static void fill_ip(char *out,size_t cap) { assert(cap>=16);strcpy(out,associated&&now>=ip_at?"10.0.0.2":""); }
static void net_dhcpv4_restart(void *i) { (void)i;restarts++;ip_at=never_ip?INT64_MAX:now+500; }
static int k_sem_take(int *p,int timeout) {
 if(!timeout)return -EAGAIN;
 if(p==&conn_done&&event_present)return 0;
 now+=timeout;return -EAGAIN;
}
static int aster_plat_wifi_status(aster_wifi_status_t *out) {
 out->state=associated?WIFI_STATE_COMPLETED:0;strcpy(out->ssid,"test-ap");return 0;
}
static int aster_plat_wifi_disconnect(void) {associated=0;return 0;}
static int scan_find(const char *s) {(void)s;return -1;}
static int sta_security(int a,int *b) {*b=a;return 0;}
static int net_mgmt(int op,void *i,void *params,size_t n) {
 (void)op;(void)i;(void)params;(void)n;radio_calls++;associated=radio_success;
 conn_status=event_result;return 0;
}
static int aster_kv_set(const char *id,const char *key,const void *p,size_t n) {
 (void)id;(void)key;(void)p;(void)n;saves++;return 0;
}
''' + helper + connect + r'''
static void reset(void) {
 wifi_mu=associated=restarts=radio_calls=saves=never_ip=event_present=event_result=0;
 now=0;ip_at=INT64_MAX;radio_success=1;
}
int main(void) {
 reset();associated=1;
 assert(!aster_plat_wifi_connect("test-ap","testpass"));
 assert(restarts==1&&radio_calls==0&&saves==0&&now==500);
 reset(); /* Driver associated but completion event did not arrive. */
 assert(!aster_plat_wifi_connect("test-ap","testpass"));
 assert(restarts==1&&radio_calls==1&&saves==1&&now==35500);
 reset();associated=1;never_ip=1;
 assert(aster_plat_wifi_connect("test-ap","testpass")==-ETIMEDOUT);
 assert(restarts==1&&radio_calls==0&&saves==0&&now==15000);
 reset();associated=1;ip_at=0;
 assert(!aster_plat_wifi_connect("test-ap","testpass"));assert(!restarts&&!radio_calls&&!saves);
 reset();radio_success=0;event_present=1;event_result=-EACCES;
 assert(aster_plat_wifi_connect("test-ap","testpass")==-EACCES);
 assert(!restarts&&radio_calls==1&&!saves);
 return 0;
}
''')

    def test_scan_security_and_join_policy_agree(self):
        import re
        source = (ROOT / 'platform/esp32s3/wifi.c').read_text()
        helpers = source[source.index('static int sta_security('):
                         source.index('uint32_t aster_plat_wifi_state_class(')]
        names = sorted(set(re.findall(r'WIFI_SECURITY_TYPE_[A-Z0-9_]+', helpers)))
        prefix = '#include <stdint.h>\n#include <assert.h>\n#include <errno.h>\n'
        prefix += 'enum wifi_security_type {' + ','.join(names) + '};\n'
        classes = ['OPEN', 'PERSONAL', 'ENTERPRISE', 'WEP', 'OTHER']
        prefix += ''.join('#define ASTER_PLAT_WIFI_SECURITY_' + name + ' ' + str(i) + '\n' for i, name in enumerate(classes))
        run_c(prefix + helpers + r'''
int main(void) {
 enum wifi_security_type mode;
 assert(aster_plat_wifi_security_class(WIFI_SECURITY_TYPE_UNKNOWN)==ASTER_PLAT_WIFI_SECURITY_PERSONAL);
 assert(!sta_security(WIFI_SECURITY_TYPE_UNKNOWN,&mode)&&mode==WIFI_SECURITY_TYPE_PSK);
 assert(aster_plat_wifi_security_class(WIFI_SECURITY_TYPE_PSK)==ASTER_PLAT_WIFI_SECURITY_PERSONAL);
 assert(aster_plat_wifi_security_class(WIFI_SECURITY_TYPE_NONE)==ASTER_PLAT_WIFI_SECURITY_OPEN);
 assert(!sta_security(WIFI_SECURITY_TYPE_NONE,&mode)&&mode==WIFI_SECURITY_TYPE_NONE);
 assert(aster_plat_wifi_security_class(WIFI_SECURITY_TYPE_EAP)==ASTER_PLAT_WIFI_SECURITY_ENTERPRISE);
 assert(sta_security(WIFI_SECURITY_TYPE_EAP,&mode)==-ENOTSUP);
 assert(aster_plat_wifi_security_class(WIFI_SECURITY_TYPE_WEP)==ASTER_PLAT_WIFI_SECURITY_WEP);
 assert(sta_security(WIFI_SECURITY_TYPE_WEP,&mode)==-ENOTSUP);
 assert(!sta_security(WIFI_SECURITY_TYPE_SAE,&mode)&&mode==WIFI_SECURITY_TYPE_SAE);
 return 0;
}
''')
