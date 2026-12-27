/*
 * WPA2-PSK for the virtual access point and the virtual station.
 *
 * Does what a WPA2 router (or a phone that joins the chip's soft-AP) does: the
 * RSN element in beacon / probe response / association request, the 4-way
 * handshake (IEEE 802.11i: PBKDF2, PRF-384, HMAC-SHA1 MIC, AES key wrap) and
 * the CCMP header of data frames. The password is really checked.
 * The data itself is not encrypted: on the chip the MAC hardware does that (the
 * driver sends and gets clear text with a CCMP header), and both ends of this
 * "air" are in this program.
 * Not simulated: WPA3 / PMF, WPA1 (TKIP), WPA2-Enterprise, group key renewal.
 *
 * Ported from wpa.cpp of the Electronics Tree ESP32-S3 engine.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/guest-random.h"
#include "qemu/timer.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "crypto/aes.h"
#include "e8link.h"
#include "esp8266_host.h"
#include "esp8266_link.h"
#include "esp_wifi_packet.h"
#include "esp_wifi_wpa.h"

enum { HDR = IEEE80211_HEADER_SIZE, FCS = 4, LLC = 8, CCMP_HDR = 8, CCMP_MIC = 8 };
enum { FC_TODS = 1, FC_FROMDS = 2, FC_PROTECTED = 0x40 };
/* key information of an EAPOL-Key frame (version 2: HMAC-SHA1 + AES wrap) */
enum { KI_VER2 = 2, KI_PAIRWISE = 8, KI_INSTALL = 0x40, KI_ACK = 0x80,
       KI_MIC = 0x100, KI_SECURE = 0x200, KI_ENC = 0x1000 };
enum { KEY_FIXED = 95, EAPOL_HDR = 4 };
#define MS 1000000LL
#define ROOM (sizeof(((mac80211_frame *)0)->data_and_fcs))

static const uint8_t ap_mac[6] = { 0x10, 0x01, 0x00, 0xc4, 0x0a, 0x56 };
static const uint8_t rsn_ap[22] = {
    0x30, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0,
    0, 0x0f, 0xac, 2, 0, 0 };                       /* CCMP, CCMP, PSK */

typedef struct Link {
    char ssid[33];
    int ssid_len;
    uint8_t aa[6], spa[6];                          /* access point, station */
    uint8_t pmk[32], ptk[60], anonce[32], snonce[32];
    bool pmk_ok;
    uint64_t replay, pn, gpn;
    uint16_t seq;
} Link;

typedef struct Pending {
    int64_t at;
    int tries;
    mac80211_frame *f;
} Pending;

static struct {
    char pass[65];
    EspWifiNetState *net;
    QEMUTimer *timer;
    GQueue out, held;           /* Pending: made here / station data on hold */
    int64_t last_send;
    /* the virtual access point: the chip is the station */
    struct { Link l; enum { AP_IDLE, AP_WAIT2, AP_WAIT4, AP_OPEN } st;
             int tries; int64_t next; uint8_t gtk[16]; bool wrong; } ap;
    /* the virtual station: the chip is the soft-AP */
    struct { Link l; enum { STA_IDLE, STA_HANDSHAKE, STA_OPEN } st;
             bool rsn, usable, told; uint8_t ie[22]; int msg1; } sta;
} W;

static void wifi_says(int code, const char *text)
{
    warn_report("Wi-Fi: %s", text);
    e8_push(E32_EV_WIFI, 0, code, 0, 0);
}

/* ---- crypto ---- */

static void hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data,
                      size_t len, uint8_t out[20])
{
    GHmac *h = g_hmac_new(G_CHECKSUM_SHA1, key, key_len);
    gsize n = 20;

    g_hmac_update(h, data, len);
    g_hmac_get_digest(h, out, &n);
    g_hmac_unref(h);
}

/* AES key wrap (RFC 3394), n = multiple of 8; out = n + 8 bytes */
static void aes_wrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)
{
    AES_KEY k;
    uint8_t b[16];
    uint64_t t = 1;

    AES_set_encrypt_key(kek, 128, &k);
    memset(b, 0xa6, 8);
    memcpy(out + 8, in, n);
    for (int j = 0; j < 6; j++) {
        for (size_t i = 8; i <= n; i += 8, t++) {
            uint8_t c[16];

            memcpy(b + 8, out + i, 8);
            AES_encrypt(b, c, &k);
            memcpy(b, c, 16);
            for (int s = 0; s < 8; s++) {
                b[7 - s] ^= (uint8_t)(t >> (8 * s));
            }
            memcpy(out + i, b + 8, 8);
        }
    }
    memcpy(out, b, 8);
}

/* pairwise master key; 64 hex digits = the key itself */
static void make_pmk(Link *l)
{
    size_t len = strlen(W.pass);

    if (l->pmk_ok) {
        return;
    }
    l->pmk_ok = true;
    if (len == 64) {
        for (int i = 0; i < 32; i++) {
            l->pmk[i] = g_ascii_xdigit_value(W.pass[2 * i]) << 4 |
                        g_ascii_xdigit_value(W.pass[2 * i + 1]);
        }
        return;
    }
    for (int block = 1; block <= 2; block++) {      /* PBKDF2, 4096 rounds */
        uint8_t salt[36], u[20], sum[20];

        memcpy(salt, l->ssid, l->ssid_len);
        memcpy(salt + l->ssid_len, (uint8_t[]){ 0, 0, 0, block }, 4);
        hmac_sha1((uint8_t *)W.pass, len, salt, l->ssid_len + 4, u);
        memcpy(sum, u, 20);
        for (int i = 1; i < 4096; i++) {
            hmac_sha1((uint8_t *)W.pass, len, u, 20, u);
            for (int j = 0; j < 20; j++) {
                sum[j] ^= u[j];
            }
        }
        memcpy(l->pmk + 20 * (block - 1), sum, block == 1 ? 20 : 12);
    }
}

/* pairwise transient key: 0-15 for the MIC, 16-31 for the key wrap */
static void make_ptk(Link *l, const uint8_t *snonce, uint8_t ptk[60])
{
    static const char label[] = "Pairwise key expansion";   /* 22 + 0 byte */
    bool a = memcmp(l->aa, l->spa, 6) < 0, n = memcmp(l->anonce, snonce, 32) < 0;
    uint8_t d[100];

    memcpy(d, label, 23);
    memcpy(d + 23, a ? l->aa : l->spa, 6);
    memcpy(d + 29, a ? l->spa : l->aa, 6);
    memcpy(d + 35, n ? l->anonce : snonce, 32);
    memcpy(d + 67, n ? snonce : l->anonce, 32);
    for (int i = 0; i < 3; i++) {
        d[99] = i;
        hmac_sha1(l->pmk, 32, d, 100, ptk + 20 * i);
    }
}

/* ---- frames ---- */

static unsigned get16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static void put16(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; }

/* The frame got a new content: new length (without check sum) + check sum */
static void finish(mac80211_frame *f, int len)
{
    f->frame_length = len;
    insertCRC(f);
}

static bool is_eapol(const mac80211_frame *f)
{
    const uint8_t *d = f->data_and_fcs;

    return f->frame_length >= HDR + LLC + EAPOL_HDR && d[0] == 0xaa &&
           d[6] == 0x88 && d[7] == 0x8e;
}

/* element of a management frame, first one at ofs of the body; NULL: none */
static uint8_t *find_ie(mac80211_frame *f, int ofs, int id)
{
    uint8_t *d = f->data_and_fcs;
    int len = (int)f->frame_length - HDR;

    while (ofs + 2 <= len && ofs + 2 + d[ofs + 1] <= len) {
        if (d[ofs] == id) {
            return d + ofs;
        }
        ofs += 2 + d[ofs + 1];
    }
    return NULL;
}

/* only for frames with a check sum (to the chip) */
static void add_ie(mac80211_frame *f, const uint8_t *ie, int n)
{
    int len = f->frame_length - FCS;

    memcpy((uint8_t *)f + len, ie, n);
    finish(f, len + n);
}

static bool protect(Link *l, mac80211_frame *f, bool group)
{
    uint64_t pn = group ? ++l->gpn : ++l->pn;
    int body = (int)f->frame_length - HDR - FCS;
    uint8_t *d = f->data_and_fcs;

    if (body < 0 || body + CCMP_HDR + CCMP_MIC + FCS > ROOM) {
        return false;
    }
    memmove(d + CCMP_HDR, d, body);
    d[0] = pn;
    d[1] = pn >> 8;
    d[2] = 0;
    d[3] = 0x20 | (group ? 0x40 : 0);
    for (int i = 0; i < 4; i++) {
        d[4 + i] = pn >> (16 + 8 * i);
    }
    memset(d + CCMP_HDR + body, 0, CCMP_MIC);
    f->frame_control.flags |= FC_PROTECTED;
    finish(f, HDR + CCMP_HDR + body + CCMP_MIC);
    return true;
}

static void arm(void)
{
    int64_t at = INT64_MAX;
    Pending *p = g_queue_peek_head(&W.out);

    if (p) {
        at = p->at;
    } else if (W.sta.st == STA_OPEN && !g_queue_is_empty(&W.held)) {
        at = W.last_send + 20 * MS;
    }
    if (W.ap.st == AP_WAIT2 || W.ap.st == AP_WAIT4) {
        at = MIN(at, W.ap.next);
    }
    if (at != INT64_MAX) {
        timer_mod(W.timer, MAX(at, getQemu_ns() + 1000));
    } else {
        timer_del(W.timer);
    }
}

static mac80211_frame *new_frame(Link *l, bool to_ap, int type, int sub)
{
    mac80211_frame *f = g_malloc0(sizeof(*f));

    f->frame_control.type = type;
    f->frame_control.sub_type = sub;
    if (type == IEEE80211_TYPE_DATA) {
        f->frame_control.flags = to_ap ? FC_TODS : FC_FROMDS;
    }
    memcpy(f->destination_address, to_ap ? l->aa : l->spa, 6);
    memcpy(f->source_address, to_ap ? l->spa : l->aa, 6);
    memcpy(f->bssid_address, l->aa, 6);
    f->sequence_control.sequence_number = l->seq++;
    f->signal_strength = -25;
    return f;
}

static void post(mac80211_frame *f, int len, int64_t at)
{
    Pending *p = g_new0(Pending, 1);

    finish(f, len);
    p->f = f;
    p->at = at;
    g_queue_push_tail(&W.out, p);
}

static void send_key(Link *l, bool to_ap, unsigned info, uint64_t replay,
                     const uint8_t *nonce, const uint8_t *data, int data_len,
                     int64_t at)
{
    mac80211_frame *f = new_frame(l, to_ap, IEEE80211_TYPE_DATA,
                                  IEEE80211_TYPE_DATA_SUBTYPE_DATA);
    uint8_t *e = f->data_and_fcs + LLC, *k = e + EAPOL_HDR;

    memcpy(f->data_and_fcs, (uint8_t[]){ 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e }, LLC);
    e[0] = to_ap ? 1 : 2;
    e[1] = 3;                                       /* EAPOL-Key */
    put16(e + 2, KEY_FIXED + data_len);
    k[0] = 2;                                       /* RSN key descriptor */
    put16(k + 1, info);
    put16(k + 3, to_ap ? 0 : 16);
    stq_be_p(k + 5, replay);
    if (nonce) {
        memcpy(k + 13, nonce, 32);
    }
    if (!to_ap && (info & KI_ENC)) {
        for (int i = 0; i < 6; i++) {
            k[61 + i] = l->gpn >> (8 * i);
        }
    }
    put16(k + 93, data_len);
    if (data_len) {
        memcpy(k + KEY_FIXED, data, data_len);
    }
    if (info & KI_MIC) {
        uint8_t mic[20];

        hmac_sha1(l->ptk, 16, e, EAPOL_HDR + KEY_FIXED + data_len, mic);
        memcpy(k + 77, mic, 16);
    }
    post(f, HDR + LLC + EAPOL_HDR + KEY_FIXED + data_len, at);
}

static bool mic_ok(const uint8_t *ptk, const uint8_t *e, int len)
{
    g_autofree uint8_t *c = g_memdup2(e, len);
    uint8_t mic[20];

    memset(c + EAPOL_HDR + 77, 0, 16);
    hmac_sha1(ptk, 16, c, len, mic);
    return !memcmp(mic, e + EAPOL_HDR + 77, 16);
}

/* ---- access point side ---- */

static void send_msg1(int64_t at)
{
    send_key(&W.ap.l, false, KI_VER2 | KI_PAIRWISE | KI_ACK, ++W.ap.l.replay,
             W.ap.l.anonce, NULL, 0, at);
}

static void send_msg3(int64_t at)
{
    uint8_t kd[48] = { 0 }, wrapped[56];

    memcpy(kd, rsn_ap, 22);
    memcpy(kd + 22, (uint8_t[]){ 0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0 }, 8);  /* group key 1 */
    memcpy(kd + 30, W.ap.gtk, 16);
    kd[46] = 0xdd;                                  /* padding */
    aes_wrap(W.ap.l.ptk + 16, kd, 48, wrapped);
    send_key(&W.ap.l, false, KI_VER2 | KI_PAIRWISE | KI_INSTALL | KI_ACK |
             KI_MIC | KI_SECURE | KI_ENC, ++W.ap.l.replay, W.ap.l.anonce,
             wrapped, 56, at);
}

static void ap_start(const uint8_t *station)
{
    int64_t now = getQemu_ns();

    memcpy(W.ap.l.aa, ap_mac, 6);
    memcpy(W.ap.l.spa, station, 6);
    make_pmk(&W.ap.l);
    qemu_guest_getrandom_nofail(W.ap.l.anonce, 32);
    qemu_guest_getrandom_nofail(W.ap.gtk, 16);
    W.ap.l.pn = W.ap.l.gpn = 0;
    W.ap.wrong = false;
    W.ap.st = AP_WAIT2;
    W.ap.tries = 1;
    W.ap.next = now + 1000 * MS;
    send_msg1(now + 10 * MS);
}

/* No good answer 4 times: as a router, deauthentication with reason 15 */
static void ap_give_up(void)
{
    mac80211_frame *f = new_frame(&W.ap.l, false, IEEE80211_TYPE_MGT,
                                  IEEE80211_TYPE_MGT_SUBTYPE_DEAUTHENTICATION);

    f->data_and_fcs[0] = 15;
    post(f, HDR + 2, getQemu_ns());
    W.ap.st = AP_IDLE;
    W.net->ap_state = Esp32_WLAN__STATE_NOT_AUTHENTICATED;
}

/* The key descriptor of an EAPOL-Key frame from the chip; NULL: not whole */
static const uint8_t *key_frame(const mac80211_frame *f, const uint8_t **e, int *n)
{
    const uint8_t *p = f->data_and_fcs + LLC;

    *n = EAPOL_HDR + get16(p + 2);
    *e = p;
    if (p[1] != 3 || *n < EAPOL_HDR + KEY_FIXED ||
        HDR + LLC + *n > f->frame_length || p[EAPOL_HDR] != 2) {
        return NULL;
    }
    return p + EAPOL_HDR;
}

static void ap_key(const mac80211_frame *f)
{
    const uint8_t *e, *k;
    int64_t now = getQemu_ns();
    unsigned info;
    int n;

    k = key_frame(f, &e, &n);
    if (!k || memcmp(f->source_address, W.ap.l.spa, 6)) {
        return;
    }
    info = get16(k + 1);
    if (!(info & KI_MIC) || (info & KI_ACK) || ldq_be_p(k + 5) > W.ap.l.replay) {
        return;
    }
    if (W.ap.st == AP_WAIT2 && !(info & KI_SECURE)) {
        uint8_t ptk[60];

        make_ptk(&W.ap.l, k + 13, ptk);
        if (!mic_ok(ptk, e, n)) {
            if (!W.ap.wrong) {
                wifi_says(E32_WIFI_WRONG_PASS, "the sketch uses a wrong password");
            }
            W.ap.wrong = true;      /* message 1 comes again, then give up */
            return;
        }
        memcpy(W.ap.l.ptk, ptk, 60);
        W.ap.st = AP_WAIT4;
        W.ap.tries = 1;
        W.ap.next = now + 1000 * MS;
        send_msg3(now + 2 * MS);
    } else if (W.ap.st == AP_WAIT4 && (info & KI_SECURE) && mic_ok(W.ap.l.ptk, e, n)) {
        W.ap.st = AP_OPEN;
    }
}

/* ---- station side ---- */

static void sta_key(const mac80211_frame *f)
{
    Link *l = &W.sta.l;
    const uint8_t *e, *k;
    int64_t now = getQemu_ns();
    unsigned info;
    int n;

    k = key_frame(f, &e, &n);
    if (!k) {
        return;
    }
    info = get16(k + 1);
    if (!(info & KI_ACK) || !(info & KI_PAIRWISE)) {
        return;                     /* group key messages: nothing to do */
    }
    if (!(info & KI_MIC)) {         /* message 1 */
        memcpy(l->anonce, k + 13, 32);
        qemu_guest_getrandom_nofail(l->snonce, 32);
        make_ptk(l, l->snonce, l->ptk);
        send_key(l, true, KI_VER2 | KI_PAIRWISE | KI_MIC, ldq_be_p(k + 5),
                 l->snonce, W.sta.ie, sizeof(W.sta.ie), now + 2 * MS);
        if (++W.sta.msg1 == 2) {
            wifi_says(E32_WIFI_AP_WRONG_PASS, "WIFIPASS is not the password of the soft-AP");
        }
    } else if (mic_ok(l->ptk, e, n)) {      /* message 3 */
        send_key(l, true, KI_VER2 | KI_PAIRWISE | KI_MIC | KI_SECURE,
                 ldq_be_p(k + 5), NULL, NULL, 0, now + 2 * MS);
        W.sta.st = STA_OPEN;
        W.sta.msg1 = 0;
        W.last_send = now;          /* the held frames go out after message 4 */
    }
}

static void clear_queue(GQueue *q)
{
    Pending *p;

    while ((p = g_queue_pop_head(q))) {
        g_free(p->f);
        g_free(p);
    }
}

/* The chip's soft-AP: name and security from its beacon */
static void learn_softap(mac80211_frame *f)
{
    uint8_t *name = find_ie(f, 12, 0), *rsn = find_ie(f, 12, 0x30);
    uint8_t *wpa = find_ie(f, 12, 0xdd);
    bool secret = f->beacon_info.capability & 0x10;
    int len = name ? MIN(name[1], 32) : 0;
    Link *l = &W.sta.l;

    if (len != l->ssid_len || (len && memcmp(l->ssid, name + 2, len)) ||
        memcmp(l->aa, f->source_address, 6)) {
        if (len) {
            memcpy(l->ssid, name + 2, len);
        }
        l->ssid_len = len;
        memcpy(l->aa, f->source_address, 6);
        l->pmk_ok = false;
        W.sta.told = false;
        W.sta.st = STA_IDLE;
    }
    W.sta.rsn = secret && (rsn || wpa);
    W.sta.usable = false;
    if (rsn && rsn[1] >= 18) {
        const uint8_t *p = rsn + 4, *end = rsn + 2 + rsn[1];
        bool ccmp = false, psk = false, pmf;
        int c;

        memcpy(W.sta.ie, rsn_ap, sizeof(W.sta.ie));
        memcpy(W.sta.ie + 4, p, 4);         /* the soft-AP's group cipher */
        p += 4;
        for (c = p[0], p += 2; c > 0 && p + 4 <= end; c--, p += 4) {
            ccmp |= p[3] == 4;
        }
        if (p + 2 <= end) {
            for (c = p[0], p += 2; c > 0 && p + 4 <= end; c--, p += 4) {
                psk |= p[3] == 2;
            }
        }
        pmf = p + 2 <= end && (p[0] & 0x40);
        W.sta.usable = ccmp && psk && !pmf;
    }
    if (W.sta.rsn && !W.sta.told && (!W.pass[0] || !W.sta.usable)) {
        W.sta.told = true;
        if (!W.pass[0]) {
            wifi_says(E32_WIFI_AP_NEEDS_PASS, "the soft-AP has a password, WIFIPASS is empty");
        } else {
            wifi_says(E32_WIFI_AP_SECURITY, "security type of the soft-AP not simulated");
        }
    }
}

/* ---- both directions ---- */

static bool deliver(mac80211_frame *f)
{
    return W.net->ops->receive_frame(W.net->opaque, f, f->frame_length,
                                     f->signal_strength);
}

static void wpa_timer(void *opaque)
{
    int64_t now = getQemu_ns();
    Pending *p = g_queue_peek_head(&W.out);
    GQueue *q = NULL;

    if (p && now >= p->at) {
        q = &W.out;
    } else if (!p && W.sta.st == STA_OPEN && now - W.last_send >= 20 * MS &&
               (p = g_queue_peek_head(&W.held))) {
        q = &W.held;
        if (!p->tries) {
            protect(&W.sta.l, p->f, false);
        }
    }
    if (q) {
        /* no receive buffer now: again a little later */
        if (deliver(p->f) || ++p->tries > 20) {
            g_queue_pop_head(q);
            g_free(p->f);
            g_free(p);
            W.last_send = now;
        } else if (q == &W.out) {
            p->at = now + 2 * MS;
        } else {
            W.last_send = now - 18 * MS;
        }
    }
    if ((W.ap.st == AP_WAIT2 || W.ap.st == AP_WAIT4) && now >= W.ap.next) {
        if (++W.ap.tries > 4) {
            ap_give_up();
        } else {
            W.ap.next = now + 1000 * MS;
            if (W.ap.st == AP_WAIT2) {
                send_msg1(now);
            } else {
                send_msg3(now);
            }
        }
    }
    arm();
}

void esp_wpa_set_password(const char *pass)
{
    pstrcpy(W.pass, sizeof(W.pass), pass);
}

void esp_wpa_reset(EspWifiNetState *s)
{
    W.net = s;
    if (!W.timer) {
        W.timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wpa_timer, NULL);
    }
    timer_del(W.timer);
    clear_queue(&W.out);
    clear_queue(&W.held);
    W.ap.st = AP_IDLE;
    W.sta.st = STA_IDLE;
    W.sta.rsn = W.sta.usable = W.sta.told = false;
    W.sta.msg1 = 0;
    W.sta.l.ssid_len = 0;
    W.sta.l.pmk_ok = false;
}

bool esp_wpa_from_chip(EspWifiNetState *s, mac80211_frame *f)
{
    int sub = f->frame_control.sub_type, flags = f->frame_control.flags;
    bool to_ap, to_sta, keep = true;

    if (f->frame_control.type == IEEE80211_TYPE_MGT) {
        bool bye = sub == IEEE80211_TYPE_MGT_SUBTYPE_DEAUTHENTICATION ||
                   sub == IEEE80211_TYPE_MGT_SUBTYPE_DISASSOCIATION;

        if (sub == IEEE80211_TYPE_MGT_SUBTYPE_BEACON) {
            learn_softap(f);
        }
        if ((bye || sub == IEEE80211_TYPE_MGT_SUBTYPE_AUTHENTICATION) &&
            !memcmp(f->destination_address, ap_mac, 6)) {
            W.ap.st = AP_IDLE;
        }
        if (bye && W.sta.st != STA_IDLE && !memcmp(f->source_address, W.sta.l.aa, 6)) {
            W.sta.st = STA_IDLE;
            clear_queue(&W.held);
        }
        if (sub == IEEE80211_TYPE_MGT_SUBTYPE_ASSOCIATION_RESP && W.sta.rsn &&
            !memcmp(f->source_address, W.sta.l.aa, 6) &&
            !f->data_and_fcs[2] && !f->data_and_fcs[3]) {
            W.sta.st = STA_HANDSHAKE;
        }
        return true;
    }
    if (f->frame_control.type != IEEE80211_TYPE_DATA) {
        return true;
    }
    to_ap = (flags & 3) == FC_TODS && W.pass[0] && !memcmp(f->destination_address, ap_mac, 6);
    to_sta = (flags & 3) == FC_FROMDS && W.sta.rsn && !memcmp(f->source_address, W.sta.l.aa, 6);
    if ((!to_ap && !to_sta) || (sub & 4)) {         /* sub & 4: no data */
        return true;
    }
    if (flags & FC_PROTECTED) {
        int body = (int)f->frame_length - HDR - CCMP_HDR;

        if (body < 0 || (to_ap ? W.ap.st != AP_OPEN && W.ap.st != AP_WAIT4 :
                                 W.sta.st != STA_OPEN)) {
            return false;
        }
        memmove(f->data_and_fcs, f->data_and_fcs + CCMP_HDR, body);
        memset(f->data_and_fcs + body, 0, CCMP_HDR);
        f->frame_length -= CCMP_HDR;
        f->frame_control.flags &= ~FC_PROTECTED;
    } else if (!is_eapol(f)) {
        return false;               /* clear data in a protected network */
    }
    if (is_eapol(f)) {
        if (to_ap) {
            ap_key(f);
        } else {
            sta_key(f);
        }
        arm();
        keep = false;
    }
    return keep;
}

bool esp_wpa_to_chip(EspWifiNetState *s, mac80211_frame *f)
{
    int sub = f->frame_control.sub_type;
    bool from_ap = W.pass[0] && !memcmp(f->source_address, ap_mac, 6);

    if (f->frame_control.type == IEEE80211_TYPE_MGT) {
        if (from_ap && (sub == IEEE80211_TYPE_MGT_SUBTYPE_BEACON ||
                        sub == IEEE80211_TYPE_MGT_SUBTYPE_PROBE_RESP)) {
            uint8_t *name = find_ie(f, 12, 0);

            if (name && !W.ap.l.ssid_len) {
                W.ap.l.ssid_len = MIN(name[1], 32);
                memcpy(W.ap.l.ssid, name + 2, W.ap.l.ssid_len);
            }
            f->beacon_info.capability |= 0x10;      /* privacy */
            add_ie(f, rsn_ap, sizeof(rsn_ap));
        } else if (from_ap && sub == IEEE80211_TYPE_MGT_SUBTYPE_ASSOCIATION_RESP) {
            f->data_and_fcs[0] |= 0x10;
            finish(f, f->frame_length - FCS);
            ap_start(f->destination_address);
            arm();
        } else if (sub == IEEE80211_TYPE_MGT_SUBTYPE_ASSOCIATION_REQ &&
                   W.sta.rsn && !memcmp(f->destination_address, W.sta.l.aa, 6)) {
            if (!W.pass[0] || !W.sta.usable) {
                return false;
            }
            memcpy(W.sta.l.spa, f->source_address, 6);
            make_pmk(&W.sta.l);
            W.sta.l.pn = 0;
            W.sta.msg1 = 0;
            f->data_and_fcs[0] |= 0x10;
            add_ie(f, W.sta.ie, sizeof(W.sta.ie));
        }
        return true;
    }
    if (f->frame_control.type != IEEE80211_TYPE_DATA) {
        return true;
    }
    if (from_ap && !(f->frame_control.flags & FC_TODS)) {
        return W.ap.st == AP_OPEN &&
               protect(&W.ap.l, f, f->destination_address[0] & 1);
    }
    if (W.sta.rsn && (W.sta.st != STA_IDLE ||
                      !memcmp(f->destination_address, W.sta.l.aa, 6))) {
        if (W.sta.st == STA_OPEN && g_queue_is_empty(&W.held)) {
            return protect(&W.sta.l, f, false);
        }
        if (g_queue_get_length(&W.held) < 16) {
            Pending *p = g_new0(Pending, 1);

            p->f = g_memdup2(f, sizeof(*f));
            g_queue_push_tail(&W.held, p);
            arm();
        }
        return false;
    }
    return true;
}
