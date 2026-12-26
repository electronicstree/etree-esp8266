/*
 * etree-rom: replacement for the boot ROM of the ESP8266, for the ESP8266 machine in QEMU.
 * Our own code, written from public headers (Arduino core, ESP8266_RTOS_SDK, Apache-2.0) and from what the
 * functions return; it contains no code of Espressif's mask ROM. The radio functions do nothing: the radio is simulated.
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define AT(section_) __attribute__((section(section_), used))
typedef uint8_t u8;
typedef uint32_t u32;
typedef void (*fn_t)();

/* ---- data at fixed addresses ---- */
typedef struct { u32 id, chip_size, block_size, sector_size, page_size, status_mask; } flash_t;
AT(".fix.c718") flash_t rom_flash = { 0x1640ef, 0x400000, 0x10000, 0x1000, 0x100, 0xffff };
AT(".fix.c714") flash_t *flashchip = &rom_flash;
AT(".fix.d848") const char digits_low[20] = "0123456789abcdef";
AT(".fix.d85c") const char digits_up[20] = "0123456789ABCDEF";
AT(".fix.d870") const char null_text[8] = "<null>";
#define EXC_TABLE ((fn_t *)0x3fffc000)
#define C_TABLE   ((fn_t *)0x3fffc100)
#define idle_cb   (*(void (**)(void *))0x3fffdcb0)
#define idle_arg  (*(void **)0x3fffdcb4)
#define user_start (*(void (**)(void))0x3fffdcd0)
typedef struct {
    u32 baud, bits, parity, exist_parity, stop, flow;
    u32 rx_size; u8 *rx_buf, *rx_w, *rx_r; u32 trig, rx_state;
    u32 tx_size; u8 *tx_buf; u32 rcv_state, received, uart;
} uart_dev_t;
#define dev (*(uart_dev_t *)0x3fffde10)

static struct { fn_t f; void *arg; } isr[16];
typedef struct { u32 sig, par; } event_t;
static struct { void (*f)(event_t *); event_t *q; u8 len, put, get, n; } task[33];
static void (*putc1)(char), (*putc2)(char);
static u32 ticks_us;

static inline u32 lock(void) { u32 ps; __asm__ volatile("rsil %0, 15" : "=a"(ps) :: "memory"); return ps; }
static inline void unlock(u32 ps) { __asm__ volatile("wsr %0, ps; rsync" :: "a"(ps) : "memory"); }

/* ---- memory and text ---- */
void *memcpy(void *d, const void *s, size_t n)
{
    u8 *a = d; const u8 *b = s;
    if (!(((u32)a ^ (u32)b) & 3)) {
        while (n && ((u32)a & 3)) { *a++ = *b++; n--; }
        for (; n >= 4; n -= 4, a += 4, b += 4) *(u32 *)a = *(const u32 *)b;
    }
    while (n--) *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    u8 *a = d; const u8 *b = s;
    if (a <= b || a >= b + n) return memcpy(d, s, n);
    a += n; b += n;
    if (!(((u32)a ^ (u32)b) & 3)) {
        while (n && ((u32)a & 3)) { *--a = *--b; n--; }
        for (; n >= 4; n -= 4) { a -= 4; b -= 4; *(u32 *)a = *(const u32 *)b; }
    }
    while (n--) *--a = *--b;
    return d;
}
void *memset(void *d, int c, size_t n)
{
    u8 *a = d; u32 v = (u8)c * 0x01010101u;
    while (n && ((u32)a & 3)) { *a++ = c; n--; }
    for (; n >= 4; n -= 4, a += 4) *(u32 *)a = v;
    while (n--) *a++ = c;
    return d;
}
int memcmp(const void *x, const void *y, size_t n)
{
    const u8 *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
void bzero(void *d, size_t n) { memset(d, 0, n); }
size_t strlen(const char *s) { const char *p = s; while (*p) p++; return p - s; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (u8)*a - (u8)*b; }
int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) if (*a != *b || !*a) return (u8)*a - (u8)*b;
    return 0;
}
char *strcpy(char *d, const char *s) { char *p = d; while ((*p++ = *s++)) { } return d; }
char *strncpy(char *d, const char *s, size_t n)
{
    char *p = d;
    while (n && *s) { *p++ = *s++; n--; }
    while (n--) *p++ = 0;
    return d;
}
char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (;; h++) { if (!strncmp(h, n, l)) return (char *)h; if (!*h) return NULL; }
}
void *ets_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *ets_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
void *ets_memset(void *d, int c, size_t n) { return memset(d, c, n); }
int ets_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
void ets_bzero(void *d, size_t n) { memset(d, 0, n); }
size_t ets_strlen(const char *s) { return strlen(s); }
int ets_strcmp(const char *a, const char *b) { return strcmp(a, b); }
int ets_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
char *ets_strcpy(char *d, const char *s) { return strcpy(d, s); }
char *ets_strncpy(char *d, const char *s, size_t n) { return strncpy(d, s, n); }
char *ets_strstr(const char *h, const char *n) { return strstr(h, n); }
void *xthal_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *xthal_bcopy(const void *s, void *d, size_t n) { return memmove(d, s, n); }
u32 roundup2(u32 x, u32 y) { return (x + y - 1) & ~(y - 1); }
u32 multofup(u32 x, u32 y) { return (x + y - 1) / y; }
static u32 seed = 1;
void srand(u32 s) { seed = s; }
int rand(void) { seed = seed * 1103515245 + 12345; return (seed >> 1) & 0x7fffffff; }

/* ---- 64-bit division ---- */
static uint64_t divide(uint64_t n, uint64_t d, uint64_t *rest)
{
    uint64_t q = 0, r = 0;
    if (!(n >> 32) && !(d >> 32)) {
        q = (u32)n / (u32)d; r = (u32)n % (u32)d;
    } else if (!(d >> 16)) {
        u32 v = d, x = 0;                       /* four digits of 16 bits */
        for (int i = 48; i >= 0; i -= 16) {
            x = x << 16 | ((u32)(n >> i) & 0xffff);
            q = q << 16 | x / v; x %= v;
        }
        r = x;
    } else {
        for (int i = 63; i >= 0; i--) {
            u32 top = r >> 63;
            r = r << 1 | ((n >> i) & 1);
            if (top || r >= d) { r -= d; q |= 1ull << i; }
        }
    }
    if (rest) *rest = r;
    return q;
}
uint64_t __udivdi3(uint64_t n, uint64_t d) { return divide(n, d, NULL); }
uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; divide(n, d, &r); return r; }
int64_t __divdi3(int64_t n, int64_t d)
{
    uint64_t q = divide(n < 0 ? -(uint64_t)n : n, d < 0 ? -(uint64_t)d : d, NULL);
    return (n < 0) != (d < 0) ? -q : q;
}
uint64_t __umulsidi3(u32 a, u32 b);
uint64_t __muldi3(uint64_t a, uint64_t b)
{
    return __umulsidi3(a, b) + ((uint64_t)((u32)(a >> 32) * (u32)b + (u32)a * (u32)(b >> 32)) << 32);
}

/* ---- interrupts ---- */
void rom_interrupts(void *frame)
{
    for (;;) {
        u32 on, st;
        __asm__ volatile("rsr %0, interrupt" : "=a"(st));
        __asm__ volatile("rsr %0, intenable" : "=a"(on));
        st &= on & 0x3fff;                      /* 14 is the NMI */
        if (!st) return;
        int n = 13;
        while (!(st >> n)) n--;
        __asm__ volatile("wsr %0, intclear" :: "a"(1u << n));
        if (isr[n].f) isr[n].f(isr[n].arg, frame);
    }
}
u32 _xtos_ints_on(u32 m)
{
    u32 ps = lock(), v;
    __asm__ volatile("rsr %0, intenable" : "=a"(v));
    __asm__ volatile("wsr %0, intenable; rsync" :: "a"(v | m));
    unlock(ps); return v;
}
u32 _xtos_ints_off(u32 m)
{
    u32 ps = lock(), v;
    __asm__ volatile("rsr %0, intenable" : "=a"(v));
    __asm__ volatile("wsr %0, intenable; rsync" :: "a"(v & ~m));
    unlock(ps); return v;
}
fn_t _xtos_set_interrupt_handler_arg(int n, fn_t f, void *arg)
{
    if ((u32)n > 15) return NULL;
    u32 ps = lock(); fn_t old = isr[n].f;
    isr[n].f = f; isr[n].arg = f ? arg : (void *)n;
    unlock(ps); return old;
}
fn_t _xtos_set_interrupt_handler(int n, fn_t f) { return _xtos_set_interrupt_handler_arg(n, f, (void *)n); }
void ets_isr_attach(int n, fn_t f, void *arg) { _xtos_set_interrupt_handler_arg(n, f, arg); }
void ets_isr_mask(u32 m) { _xtos_ints_off(m); }
void ets_isr_unmask(u32 m) { _xtos_ints_on(m); }
u32 _xtos_set_vpri(u32 v) { return v; }

void _xtos_p_none(void); void _xtos_c_wrapper_handler(void); void _xtos_unhandled_exception(void);
void _xtos_l1int_handler(void); void _xtos_syscall_handler(void); void _xtos_cause3_handler(void);
/* the tables hold the official addresses: sketches compare with them */
#define A_P_NONE ((fn_t)0x4000dbf8)
#define A_WRAP   ((fn_t)0x40000598)
#define A_UNHAND ((fn_t)0x4000dc44)
fn_t _xtos_set_exception_handler(int n, fn_t f)
{
    if ((u32)n > 63) return NULL;
    u32 ps = lock(); fn_t old = C_TABLE[n];
    C_TABLE[n] = f ? f : A_P_NONE;
    EXC_TABLE[n] = f && f != A_P_NONE ? A_WRAP : A_UNHAND;
    unlock(ps); return old == A_P_NONE ? NULL : old;
}

/* ---- tasks: never interrupted by another task, the highest priority first ---- */
int ets_task(void (*f)(event_t *), u8 prio, event_t *q, u8 len)
{
    if (prio > 32) return 1;
    u32 ps = lock();
    task[prio].f = f; task[prio].q = q; task[prio].len = len;
    task[prio].put = task[prio].get = task[prio].n = 0;
    unlock(ps); return 0;
}
int ets_post(u8 prio, u32 sig, u32 par)
{
    u32 ps = lock(); int r = 1;
    if (prio <= 32 && task[prio].n < task[prio].len) {
        event_t *e = &task[prio].q[task[prio].put];
        e->sig = sig; e->par = par;
        if (++task[prio].put == task[prio].len) task[prio].put = 0;
        task[prio].n++; r = 0;
    }
    unlock(ps); return r;
}
void ets_set_idle_cb(void (*f)(void *), void *arg) { idle_cb = f; idle_arg = arg; }
void ets_run(void)
{
    for (;;) {
        int p = 32; event_t *e;
        __asm__ volatile("rsil a2, 3" ::: "a2", "memory");
        while (p >= 0 && !task[p].n) p--;
        if (p < 0) {
            if (idle_cb) idle_cb(idle_arg);
            __asm__ volatile("waiti 0" ::: "memory");
            continue;
        }
        e = &task[p].q[task[p].get];
        if (++task[p].get == task[p].len) task[p].get = 0;
        task[p].n--;
        __asm__ volatile("rsil a2, 0" ::: "a2", "memory");
        task[p].f(e);
    }
}

/* ---- time, reset ---- */
u32 xthal_get_ccount(void);
void ets_update_cpu_frequency(u32 t) { ticks_us = t; }
u32 ets_get_cpu_frequency(void) { return ticks_us; }
void ets_delay_us(u32 us) { u32 t = xthal_get_ccount(), n = us * ticks_us; while (xthal_get_ccount() - t < n) { } }
u32 rtc_get_reset_reason(void) { return REG(0x60000714) & 15; }
void software_reset(void) { REG(0x60000700) |= 0x80000000; for (;;) { } }
static u32 wdt_was;
#define WDT 0x60000900
void ets_wdt_disable(void) { u32 v = REG(WDT); if (v & 1) wdt_was = v; REG(WDT + 0x14) = 0x73; REG(WDT) = v & ~1u; }
void ets_wdt_enable(void) { REG(WDT + 0x14) = 0x73; if (wdt_was) REG(WDT) = wdt_was; }
void ets_wdt_restore(void) { ets_wdt_enable(); }
u32 ets_wdt_get_mode(void) { return REG(WDT) & 1; }

/* ---- UART ---- */
#define U(n, r) REG(0x60000000 + (n) * 0xf00 + (r))
void rom_uart_div_modify(u8 n, u32 div)
{
    U(n, 0x14) = div;
    U(n, 0x20) |= 3 << 17; U(n, 0x20) &= ~(3u << 17);
}
void uartAttach(void)
{
    memset(&dev, 0, sizeof(dev));
    dev.baud = 115200; dev.bits = 3; dev.stop = 1; dev.trig = 1;
}
void Uart_Init(u8 n)
{
    if (!n) { REG(0x60000818) = REG(0x60000818) & ~0x130u; REG(0x60000814) = (REG(0x60000814) & ~0x130u) | 0x80; }
    rom_uart_div_modify(n, 80000000 / 115200);  /* the ROM expects a 40 MHz crystal: 74880 baud with 26 MHz */
    U(n, 0x20) = 3 << 2 | 1 << 4;               /* 8N1 */
    U(n, 0x10) = 0x1ff; U(n, 0x0c) = 0;
    U(n, 0x24) = 1 | 16 << 8;
}
void uart_buff_switch(u8 n) { dev.uart = n; if (!n) { U(0, 0x20) |= 1 << 17; U(0, 0x20) &= ~(1u << 17); } }
int uart_tx_one_char(u8 c)
{
    int n = dev.uart ? 1 : 0;
    while (((U(n, 0x1c) >> 16) & 0xff) >= 126) { }
    U(n, 0) = c;
    return 0;
}
int uart_rx_one_char(u8 *c) { if (!(U(0, 0x1c) & 0xff)) return 1; *c = U(0, 0); return 0; }
int uart_rx_one_char_block(void) { u8 c; while (uart_rx_one_char(&c)) { } return c; }
int uart_rx_readbuff(void *b, u8 *c) { return uart_rx_one_char(c); }
void uart_rx_intr_handler(void *b) { U(0, 0x10) = 0x1ff; }
int UartRxString(u8 *s, u8 max)
{
    u8 *p = s;
    for (;;) { u8 c = uart_rx_one_char_block(); if (c == '\r' || c == '\n') { *p = 0; return 0; } if (p < s + max - 1) *p++ = c; }
}
int uart_baudrate_detect(u8 n, u8 async) { return 0; }
void *GetUartDevice(void) { return &dev; }
void ets_putc(char c) { uart_tx_one_char(c); }
int ets_getc(void) { u8 c; return uart_rx_one_char(&c) ? 0 : c; }
void ets_uart_putc1(char c)
{
    if (c == '\r') return;
    if (c == '\n') uart_tx_one_char('\r');
    uart_tx_one_char(c);
}

/* ---- printing ---- */
void ets_install_putc1(void (*f)(char)) { putc1 = f; }
void ets_install_putc2(void (*f)(char)) { putc2 = f; }
void ets_install_uart_printf(void) { putc1 = ets_uart_putc1; }
void ets_write_char(char c) { if (putc1) putc1(c); if (putc2) putc2(c); }
/* like the original: %d %u %x %X %p %c %s %S, l and ll, width, '-' and '0'; a precision only selects zeros as fill,
 * everything else is printed as it is */
int ets_vprintf(void (*put)(char), const char *f, va_list ap)
{
    int count = 0;
    #define OUT(c_) do { put(c_); count++; } while (0)
    for (; *f; f++) {
        char tmp[24], pad = ' '; const char *s = tmp; int n = 0, width = 0, left = 0, neg = 0, big = 0;
        if (*f != '%') { OUT(*f); continue; }
        f++;
        if (*f == '-') { left = 1; f++; }
        if (*f == '0') { pad = '0'; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
        if (*f == '.') { pad = '0'; f++; while (*f >= '0' && *f <= '9') f++; }
        if (*f == 'l') { f++; if (*f == 'l') { big = 1; f++; } }
        if (!*f) break;
        if (*f == 'c') { OUT(va_arg(ap, int)); continue; }
        if (*f == 's' || *f == 'S') {
            s = va_arg(ap, const char *);
            if (!s) s = null_text;
            n = strlen(s);
        } else if (*f == 'd' || *f == 'u' || *f == 'x' || *f == 'X' || *f == 'p') {
            int sig = *f == 'd', p = sizeof(tmp);
            u32 base = sig || *f == 'u' ? 10 : 16;
            const char *dig = *f == 'X' ? digits_up : digits_low;
            uint64_t v = big ? va_arg(ap, uint64_t) : sig ? (uint64_t)(int64_t)va_arg(ap, int) : va_arg(ap, u32);
            if (sig && (int64_t)v < 0) { neg = 1; v = -v; }
            if (*f == 'p') { width = 8; pad = '0'; left = 0; put('0'); put('x'); }
            do {
                if (v >> 32) { uint64_t r; v = divide(v, base, &r); tmp[--p] = dig[r]; }
                else { u32 w = v; tmp[--p] = dig[w % base]; v = w / base; }
            } while (v);
            s = tmp + p; n = sizeof(tmp) - p;
        } else if (*f == '%') { put('%'); continue; }
        else { OUT('%'); OUT(*f); continue; }
        int fill = width - n - neg;
        if (left) pad = ' ';
        if (neg && pad == '0') OUT('-');
        if (!left) while (fill-- > 0) OUT(pad);
        if (neg && pad != '0') OUT('-');
        while (n--) OUT(*s++);
        if (left) while (fill-- > 0) OUT(' ');
    }
    return count;
}
int ets_printf(const char *f, ...) { va_list ap; va_start(ap, f); int n = ets_vprintf(ets_write_char, f, ap); va_end(ap); return n; }
int ets_uart_printf(const char *f, ...) { va_list ap; va_start(ap, f); int n = ets_vprintf(ets_uart_putc1, f, ap); va_end(ap); return n; }

/* ---- flash ---- */
#define SPI 0x60000200
#define CMD REG(SPI)
static void spi_cmd(u32 c) { CMD = c; while (CMD) { } }
static void spi_idle(void) { while (REG(SPI + 0xf8)) { } }
int SPI_read_status(flash_t *c, u32 *st)
{
    u32 v;
    do { REG(SPI + 0x10) = 0; spi_cmd(1 << 27); v = REG(SPI + 0x10) & c->status_mask; } while (v & 1);
    *st = v; return 0;
}
int Wait_SPI_Idle(flash_t *c) { u32 st; spi_idle(); return SPI_read_status(c, &st); }
int SPI_write_enable(flash_t *c)
{
    u32 st = 0;
    Wait_SPI_Idle(c); spi_cmd(1 << 30);
    for (int i = 0; i < 1000 && !(st & 2); i++) SPI_read_status(c, &st);
    return 0;
}
int SPI_write_status(flash_t *c, u32 v) { Wait_SPI_Idle(c); REG(SPI + 0x10) = v; spi_cmd(1 << 26); return 0; }
int Enable_QMode(flash_t *c) { SPI_write_enable(c); SPI_write_status(c, 0x200); return Wait_SPI_Idle(c); }
int SPIUnlock(void) { SPI_write_enable(flashchip); return SPI_write_status(flashchip, 0); }
int SPILock(void) { SPI_write_enable(flashchip); return SPI_write_status(flashchip, 0x1c); }
int SPIRead(u32 addr, void *dst, u32 size)
{
    u8 *d = dst; flash_t *c = flashchip;
    if (addr + size > c->chip_size || addr + size < addr) return 1;
    Wait_SPI_Idle(c);
    while (size) {
        u32 n = size > 32 ? 32 : size;
        REG(SPI + 4) = (addr & 0xffffff) | n << 24; spi_cmd(1u << 31);
        for (u32 i = 0; i < n; i += 4) {
            u32 v = REG(SPI + 0x40 + i);
            if (!((u32)d & 3) && n - i >= 4) *(u32 *)(d + i) = v;
            else for (u32 k = 0; k < 4 && i + k < n; k++) d[i + k] = v >> (8 * k);
        }
        addr += n; d += n; size -= n;
    }
    return 0;
}
int SPIWrite(u32 addr, const void *src, u32 size)
{
    const u8 *s = src; flash_t *c = flashchip;
    if (addr + size > c->chip_size || addr + size < addr) return 1;
    while (size) {
        u32 n = c->page_size - (addr & (c->page_size - 1));
        if (n > 32) n = 32;
        if (n > size) n = size;
        SPI_write_enable(c);
        for (u32 i = 0; i < n; i += 4) {
            u32 v = 0xffffffff;
            if (!((u32)s & 3) && n - i >= 4) v = *(const u32 *)(s + i);
            else for (u32 k = 0; k < 4 && i + k < n; k++) v = (v & ~(0xffu << (8 * k))) | (u32)s[i + k] << (8 * k);
            REG(SPI + 0x40 + i) = v;
        }
        REG(SPI + 4) = (addr & 0xffffff) | n << 24; spi_cmd(1 << 25);
        Wait_SPI_Idle(c);
        addr += n; s += n; size -= n;
    }
    return 0;
}
static int erase(u32 addr, u32 cmd) { flash_t *c = flashchip; SPI_write_enable(c); REG(SPI + 4) = addr & 0xffffff; spi_cmd(cmd); return Wait_SPI_Idle(c); }
int SPIEraseSector(u32 n) { return n >= flashchip->chip_size / flashchip->sector_size ? 1 : erase(n * flashchip->sector_size, 1 << 24); }
int SPIEraseBlock(u32 n)
{
    u32 k = flashchip->block_size / flashchip->sector_size;
    for (u32 i = 0; i < k; i++) if (SPIEraseSector(n * k + i)) return 1;
    return 0;
}
int SPIEraseArea(u32 addr, u32 size)
{
    u32 s = flashchip->sector_size;
    for (u32 a = addr / s; a < (addr + size + s - 1) / s; a++) if (SPIEraseSector(a)) return 1;
    return 0;
}
int SPIEraseChip(void) { return SPIEraseArea(0, flashchip->chip_size); }
int SPIParamCfg(u32 id, u32 chip, u32 block, u32 sector, u32 page, u32 mask)
{
    flash_t f = { id, chip, block, sector, page, mask };
    *flashchip = f; return 0;
}
int SPIReadModeCnfig(int mode)
{
    static const u32 bits[] = { 1 << 24 | 1 << 13, 1 << 20 | 1 << 13, 1 << 23 | 1 << 13, 1 << 14 | 1 << 13, 1 << 13, 0 };
    REG(SPI + 8) = (REG(SPI + 8) & ~(1u << 24 | 1 << 23 | 1 << 20 | 1 << 14 | 1 << 13)) | bits[(u32)mode > 5 ? 5 : mode];
    return 0;
}
void SelectSpiFunction(void)
{
    for (u32 a = 0x6000081c; a <= 0x60000830; a += 4) REG(a) = (REG(a) & ~0x130u) | 1 << 4;
}
void spi_flash_attach(void) { SelectSpiFunction(); REG(SPI + 0x1c) |= 1 << 5 | 1 << 4; }
#define CACHE REG(0x3ff0000c)
void Cache_Read_Disable(void) { CACHE &= ~(1u << 8); spi_idle(); REG(SPI + 8) &= ~(1u << 17); }
void Cache_Read_Enable(u8 map, u8 p, u8 v)
{
    CACHE &= ~(1u << 8); spi_idle();
    CACHE |= 1; while (!(CACHE & 2)) { }        /* empty the cache */
    CACHE &= ~1u;
    CACHE = (CACHE & ~(7u << 16 | 3u << 24)) | (u32)(p & 7) << 16 | (map == 0 ? 1u << 26 : map == 1 ? 1u << 25 : 1u << 24);
    if (v) REG(0x3ff00024) |= 3 << 3; else REG(0x3ff00024) = (REG(0x3ff00024) & ~(3u << 3)) | 1 << 4;
    REG(SPI + 8) |= 1 << 17; CACHE |= 1 << 8;
}

/* ---- pins ---- */
#define GPIO 0x60000300
void gpio_output_set(u32 set, u32 clr, u32 en, u32 dis)
{
    REG(GPIO + 4) = set; REG(GPIO + 8) = clr; REG(GPIO + 0x10) = en; REG(GPIO + 0x14) = dis;
}
u32 gpio_input_get(void) { return REG(GPIO + 0x18); }
void gpio_register_set(u32 r, u32 v) { REG(GPIO + r) = v; }
u32 gpio_register_get(u32 r) { return REG(GPIO + r); }
u32 gpio_intr_pending(void) { return REG(GPIO + 0x1c); }
void gpio_intr_ack(u32 m) { REG(GPIO + 0x24) = m; }
#define PINREG(i) REG(GPIO + 0x28 + 4 * (i))
void gpio_pin_intr_state_set(u32 i, u32 st) { u32 ps = lock(); PINREG(i) = (PINREG(i) & ~(7u << 7)) | st << 7; unlock(ps); }
void gpio_pin_wakeup_enable(u32 i, u32 st)
{
    u32 ps = lock();
    if (st == 4 || st == 5) PINREG(i) = (PINREG(i) & ~(7u << 7)) | st << 7 | 1 << 10;
    unlock(ps);
}
void gpio_pin_wakeup_disable(void) { u32 ps = lock(); for (int i = 0; i < 16; i++) PINREG(i) &= ~(7u << 7 | 1u << 10); unlock(ps); }
static void (*gpio_cb)(u32, void *); static void *gpio_arg;
static void gpio_isr(void *a) { u32 m = gpio_intr_pending(); if (gpio_cb) gpio_cb(m, gpio_arg); else gpio_intr_ack(m); }
void gpio_init(void) { ets_isr_attach(4, (fn_t)gpio_isr, NULL); _xtos_ints_on(1 << 4); }
void gpio_intr_handler_register(void (*f)(u32, void *), void *arg) { gpio_cb = f; gpio_arg = arg; }

/* ---- DMA descriptor lists ---- */
typedef struct lldesc { u32 size : 12, length : 12, offset : 5, sosf : 1, eof : 1, owner : 1; u8 *buf; struct lldesc *next; } lldesc_t;
u32 lldesc_build_chain(u8 *desc, u32 desclen, u8 *buf, u32 buflen, u32 blksz, u8 full, lldesc_t **head, lldesc_t **tail)
{
    lldesc_t *d = (lldesc_t *)desc; u32 n = buflen / blksz;
    for (u32 i = 0; i < n; i++) {
        d[i].size = blksz; d[i].length = full ? blksz : 0; d[i].sosf = 0; d[i].eof = 0; d[i].owner = 1;
        d[i].buf = buf + i * blksz; d[i].next = i + 1 < n ? &d[i + 1] : NULL;
    }
    *head = d; *tail = n ? &d[n - 1] : NULL;
    return n;
}
lldesc_t *lldesc_num2link(lldesc_t *h, u32 n) { while (--n && h) h = h->next; return h; }
lldesc_t *lldesc_set_owner(lldesc_t *h, u32 n, u8 owner) { lldesc_t *l = h; for (; n && h; n--, h = h->next) { h->owner = owner; l = h; } return l; }

/* ---- radio ---- */
#define I2C(host) REG(0x60000d00 + 4 * (host))
static void i2c_wait(u32 h) { while (I2C(h) & (1 << 25)) { } }
u32 rom_i2c_readReg(u8 block, u8 host, u8 reg)
{
    i2c_wait(host); I2C(host) = block | (u32)reg << 8; i2c_wait(host);
    return (I2C(host) >> 16) & 0xff;
}
void rom_i2c_writeReg(u8 block, u8 host, u8 reg, u8 data)
{
    i2c_wait(host); I2C(host) = block | (u32)reg << 8 | (u32)data << 16 | 1 << 24; i2c_wait(host);
}
u32 rom_i2c_readReg_Mask(u8 block, u8 host, u8 reg, u8 msb, u8 lsb)
{
    return (rom_i2c_readReg(block, host, reg) >> lsb) & ((1u << (msb - lsb + 1)) - 1);
}
void rom_i2c_writeReg_Mask(u8 block, u8 host, u8 reg, u8 msb, u8 lsb, u8 data)
{
    u32 m = ((1u << (msb - lsb + 1)) - 1) << lsb;
    rom_i2c_writeReg(block, host, reg, (rom_i2c_readReg(block, host, reg) & ~m) | (((u32)data << lsb) & m));
}
u32 rom_radio_none(void) { return 0; }
int rom_mhz2ieee(int f, int flags)
{
    if (f == 2484) return 14;
    return f >= 2407 && f < 2484 ? (f - 2407) / 5 : -1;
}
extern u32 phy_table[];
u32 *phy_get_romfuncs(void) { return phy_table; }

/* ---- start ---- */
void rom_fatal(u32 cause, u32 pc)
{
    putc1 = ets_uart_putc1;
    ets_printf("\nROM: exception %d at 0x%08x\n", cause, pc);
    for (;;) __asm__ volatile("waiti 15");
}
void rom_missing_c(u32 addr)
{
    ets_uart_printf("\nROM: function 0x%08x is not part of etree-rom, the sketch stops here\n", addr);
    for (;;) __asm__ volatile("waiti 15");
}
void ets_set_user_start(void (*f)(void)) { user_start = f; }
int boot_from_flash(void)
{
    struct { u8 magic, segments, mode, size; u32 entry; } h;
    struct { u32 addr, len; } s;
    u32 pos = 8, w[64]; u8 sum = 0xef, stored;

    spi_flash_attach(); SPIReadModeCnfig(5);
    SPIRead(0, &h, 8);
    if (h.magic != 0xe9 || h.segments > 16) { ets_printf("no program in the flash (0x%02x)\n", h.magic); return 1; }
    for (int i = 0; i < h.segments; i++) {
        SPIRead(pos, &s, 8); pos += 8;
        ets_printf("load 0x%08x, len %d\n", s.addr, s.len);
        for (u32 o = 0; o < s.len;) {
            u32 n = s.len - o > sizeof(w) ? sizeof(w) : s.len - o;
            if (SPIRead(pos, w, n)) return 1;
            for (u32 k = 0; k < n; k++) sum ^= ((u8 *)w)[k];
            for (u32 k = 0; k < (n + 3) / 4; k++) REG(s.addr + o + 4 * k) = w[k];
            o += n; pos += n;
        }
    }
    SPIRead(pos | 15, &stored, 1);
    if (stored != sum) { ets_printf("csum err 0x%02x, 0x%02x\n", sum, stored); return 1; }
    ets_printf("csum 0x%02x\n", sum);
    user_start = (void (*)(void))h.entry;
    return 0;
}
void rom_main(void)
{
    for (int i = 0; i < 64; i++) { EXC_TABLE[i] = A_UNHAND; C_TABLE[i] = A_P_NONE; }
    EXC_TABLE[1] = (fn_t)0x4000dbe4; EXC_TABLE[4] = (fn_t)0x4000048c; EXC_TABLE[5] = (fn_t)0x4000dbe0;
    for (int i = 12; i < 16; i++) EXC_TABLE[i] = (fn_t)0x40000590;
    idle_cb = NULL; idle_arg = NULL; user_start = NULL; ticks_us = 40;
    uartAttach(); Uart_Init(0); ets_install_uart_printf();
    u32 strap = REG(GPIO + 0x18) >> 16;
    ets_printf("\n etree-rom 1.0,rst cause:%d, boot mode:(%d,%d)\n\n", rtc_get_reset_reason(), strap & 7, (strap >> 3) & 7);
    if ((strap & 7) == 1) ets_printf("waiting for host (GPIO0 is low: the download mode is not simulated)\n");
    else if ((strap & 3) != 3) ets_printf("no start from the flash with these levels of GPIO0, GPIO2 and GPIO15\n");
    else if (!boot_from_flash() && user_start) { user_start(); }
}
