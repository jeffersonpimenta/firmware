#include "IrrigationSim.h"
#ifdef IRRIGATION_SIM
#include "../SimRadio.h"
#include "MeshTypes.h"
#include "NodeDB.h"
#include "PortduinoGPIO.h"
#include "http/HTTPServer.hpp"
#include "modules/irrigation/IrrigationModule.h"
#include "modules/irrigation/IrrigationPortalEndpoints.h"
#include "modules/irrigation/IrrigationWebEndpoints.h"
#include "modules/irrigation/MqttLink.h"
#include "modules/irrigation/ServicePortalEndpoints.h"
#include <algorithm>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define SIM_ASAN 1
#include <sanitizer/lsan_interface.h>
extern "C" { // GCC has the functions but not their header, <sanitizer/allocator_interface.h>
size_t __sanitizer_get_current_allocated_bytes(void);
size_t __sanitizer_get_heap_size(void);
}
#else
#define SIM_ASAN 0
#endif

// Protocol: text lines, times in microseconds of farm time.
//   bench -> node   T now | F t khz snr rssi hex | I t pin level | A t pin value | V t centivolts | H t method url body|- |
//                   C t khz end (carrier heard until) | S t | X t writes | D t full |
//                   N t state session (MQTT connection, MqttLink::State) | M t cid hex (MQTT request) |
//                   G horizon (runs until then)
//   node -> bench   B (booted, wants T) | P t pin level | F t khz airtime_ms hex | h t status hex|- | s t json | R t (rebooting)
//   |
//                   N t host port user pass (MQTT connects) | N t - (MQTT is off) | M t S|A cid|- hex (summary, answer) |
//                   K t (power cut by X) | E t (reached the horizon)

extern "C" {
int __real_gettimeofday(struct timeval *, void *);
time_t __real_time(time_t *);
int __real_usleep(useconds_t);
size_t __real_fwrite(const void *, size_t, size_t, FILE *);
int __real_rename(const char *, const char *);
}
bool __real__ZN11concurrency20BinarySemaphorePosix4takeEj(void *self, uint32_t msec) __asm__(
    "__real__ZN11concurrency20BinarySemaphorePosix4takeEj");
void __real__Z6rebootv() __asm__("__real__Z6rebootv");

// ---------------------------------------------------------------------------
// Heap accounting: what the firmware holds now and at most, without the bench's own (static) buffers.
// ---------------------------------------------------------------------------
static size_t heapNow, heapPeak, heapLargest;
static uint32_t heapBlocks;

#if !SIM_ASAN
extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void *__libc_realloc(void *, size_t);
void __libc_free(void *);
}
static void *took(void *p, size_t asked)
{
    if (p) {
        heapNow += malloc_usable_size(p);
        heapBlocks++;
        if (heapNow > heapPeak)
            heapPeak = heapNow;
        if (asked > heapLargest)
            heapLargest = asked;
    }
    return p;
}
static void gave(void *p)
{
    if (p) {
        heapNow -= malloc_usable_size(p);
        heapBlocks--;
    }
}
extern "C" void *malloc(size_t n)
{
    return took(__libc_malloc(n), n);
}
extern "C" void *calloc(size_t a, size_t b)
{
    return took(__libc_calloc(a, b), a * b);
}
extern "C" void *realloc(void *p, size_t n)
{
    const size_t before = p ? malloc_usable_size(p) : 0;
    void *q = __libc_realloc(p, n);
    if (q || n == 0) {
        if (p) {
            heapNow -= before;
            heapBlocks--;
        }
        took(q, n);
    }
    return q;
}
extern "C" void free(void *p)
{
    gave(p);
    __libc_free(p);
}
#endif

namespace irrigationSim
{
namespace
{
constexpr size_t IN_CAP = 512 * 1024, OUT_CAP = 512 * 1024, ARG_CAP = 256 * 1024;
struct Event {
    uint64_t t;
    char kind;
    size_t off; // arguments in args[], NUL terminated
};
char in[IN_CAP], out[OUT_CAP], args[ARG_CAP], page[160 * 1024];
uint8_t scratch[64 * 1024];
size_t inLen, outLen, argLen;
Event inbox[256];
size_t inboxN;

int fd = -1;
bool started;
uint64_t now, horizon, bootAt, carrierEnd;
uint32_t bootMillis;           // millis() at boot, to start close to its 49.7 day wrap
int64_t epoch0 = 1893456000LL; // farm time 0 = 2030-01-01T00:00:00Z, later than any build
uint16_t vbat;
int analog[64];
bool diskFull = false;   // every file write fails
int32_t writesLeft = -1; // -1 = no limit; at 0 the power is cut inside the next file write

struct Timer {
    uint64_t at;
    void (*cb)(void *);
    void *arg;
} timers[4];

constexpr size_t STACK_WATCH = 48 * 1024;
size_t stackUsed;
char *stackTop;

void die(const char *why)
{
    fprintf(stderr, "irrigation sim: %s\n", why);
    _exit(97);
}

void flushOut()
{
    for (size_t off = 0; off < outLen;) {
        ssize_t n = write(fd, out + off, outLen - off);
        if (n <= 0)
            _exit(0); // the bench is gone
        off += (size_t)n;
    }
    outLen = 0;
}

void emit(const char *fmt, ...)
{
    if (outLen > OUT_CAP - 4096)
        flushOut();
    va_list ap;
    va_start(ap, fmt);
    outLen += (size_t)vsnprintf(out + outLen, OUT_CAP - outLen, fmt, ap);
    va_end(ap);
}

void emitHex(const uint8_t *p, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    if (n * 2 + 4096 > OUT_CAP)
        die("message too long");
    if (outLen + n * 2 + 2 > OUT_CAP)
        flushOut();
    for (size_t i = 0; i < n; i++) {
        out[outLen++] = digits[p[i] >> 4];
        out[outLen++] = digits[p[i] & 15];
    }
}

size_t unhex(const char *s, uint8_t *dst, size_t cap)
{
    auto v = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    size_t n = 0;
    for (; s[0] && s[1] && s[0] != ' ' && n < cap; s += 2)
        dst[n++] = (uint8_t)(v(s[0]) << 4 | v(s[1]));
    return n;
}

void handleLine(char *line)
{
    char *rest = nullptr;
    const char kind = line[0];
    const uint64_t t = strtoull(line + 1, &rest, 10);
    if (kind == 'T') {
        now = bootAt = t;
        started = true;
    } else if (kind == 'G') {
        horizon = t;
    } else {
        const size_t n = strlen(rest) + 1;
        if (inboxN == 0)
            argLen = 0;
        if (inboxN == sizeof(inbox) / sizeof(inbox[0]) || argLen + n > ARG_CAP)
            die("too many pending events");
        memcpy(args + argLen, rest, n);
        inbox[inboxN++] = {t, kind, argLen};
        argLen += n;
    }
}

// Blocks until the bench grants more time.
void waitGrant()
{
    flushOut();
    for (bool granted = false; !granted;) {
        ssize_t n = read(fd, in + inLen, IN_CAP - 1 - inLen);
        if (n <= 0) { // the bench closed the farm
#if SIM_ASAN
            __lsan_do_leak_check(); // exits with an error if something leaked
#endif
            _exit(0);
        }
        inLen += (size_t)n;
        size_t from = 0;
        for (size_t i = 0; i < inLen; i++) {
            if (in[i] != '\n')
                continue;
            in[i] = 0;
            granted |= in[from] == 'G';
            handleLine(in + from);
            from = i + 1;
        }
        memmove(in, in + from, inLen - from);
        inLen -= from;
        if (inLen >= IN_CAP - 1)
            die("line too long");
    }
}

bool start()
{
    if (started)
        return true;
    static bool tried;
    if (tried)
        return false;
    tried = true;
    const char *s = getenv("IRRIGATION_SIM_FD");
    if (!s)
        return false;
    fd = atoi(s);
    if ((s = getenv("IRRIGATION_SIM_MILLIS")))
        bootMillis = (uint32_t)strtoul(s, nullptr, 10);
    if ((s = getenv("IRRIGATION_SIM_VBAT")))
        vbat = (uint16_t)atoi(s);
    emit("B 0\n");
    waitGrant();
    return started;
}

#if !SIM_ASAN
// Paints the unused stack below the main loop, then finds how deep the calls since then reached.
__attribute__((noinline)) void watchStack()
{
    volatile char *here = (volatile char *)__builtin_frame_address(0) - 512;
    static bool painted;
    if (painted) {
        const volatile char *p = here - STACK_WATCH;
        while (p < here && *p == 0x5A)
            p++;
        const size_t used = (size_t)(stackTop - (const char *)p);
        if (used > stackUsed)
            stackUsed = used;
    }
    for (size_t i = 1; i <= STACK_WATCH; i++)
        here[-(ptrdiff_t)i] = 0x5A;
    painted = true;
}
#endif

void stat()
{
#if SIM_ASAN
    heapNow = heapPeak = __sanitizer_get_current_allocated_bytes();
#endif
    emit("s %llu {\"node\":%u,\"heap\":%u,\"peak\":%u,\"blocks\":%u,\"largest\":%u,\"stack\":%u,\"module\":%u,\"millis\":%lu}\n",
         (unsigned long long)now, nodeDB ? (unsigned)nodeDB->getNodeNum() : 0u, (unsigned)heapNow, (unsigned)heapPeak,
         (unsigned)heapBlocks, (unsigned)heapLargest, (unsigned)stackUsed, (unsigned)sizeof(IrrigationModule), millis());
    heapPeak = heapNow;
    heapLargest = 0;
}

void http(char *a)
{
    using namespace httpsserver;
    static HTTPServer *server;
    if (!server) {
        server = new HTTPServer;
        registerIrrigationHandlers(server);
        registerIrrigationPortalHandlers(server);
        registerIrrigationServicePortalHandlers(server);
    }
    char *save = nullptr;
    const char *method = strtok_r(a, " ", &save), *url = strtok_r(nullptr, " ", &save), *body = strtok_r(nullptr, " ", &save);
    if (!method || !url || !body)
        die("bad request line");
    const size_t n = body[0] == '-' ? 0 : unhex(body, scratch, sizeof(scratch));
    std::string path = url;
    ResourceParameters params;
    const size_t q = path.find('?');
    if (q != std::string::npos) {
        std::string query = path.substr(q + 1);
        path.resize(q);
        while (!query.empty()) {
            const size_t amp = query.find('&');
            const std::string kv = query.substr(0, amp);
            const size_t eq = kv.find('=');
            params.query[kv.substr(0, eq)] = eq == std::string::npos ? "" : kv.substr(eq + 1);
            query = amp == std::string::npos ? "" : query.substr(amp + 1);
        }
    }
    HTTPHeaders headers;
    headers.set("Host", "irrigacao.local");
    if (n)
        headers.set("Content-Length", std::to_string(n));
    HTTPResponse res(page, sizeof(page));
    if (ResourceNode *node = server->resolve(method, path)) {
        HTTPRequest req(nullptr, &headers, node, method, &params, url);
        req.setBody(scratch, n);
        server->handle(req, res);
    } else {
        res.setStatusCode(404);
    }
    emit("h %llu %u ", (unsigned long long)now, res.status);
    if (res.len)
        emitHex(reinterpret_cast<const uint8_t *>(page), res.len);
    else
        emit("-");
    emit("\n");
}

// MQTT connection: the bench is the server and decides when the gateway is connected.
struct {
    MqttConfig config;
    bool ask;   // tell the bench about `config`
    bool moved; // the bench changed state and session
    uint8_t state;
    uint32_t session;
    struct {
        char cid[17];
        size_t len;
        char *data;
    } in[8]; // as many as the queue of the board
    size_t inN;
} mqtt;

void mqttClear()
{
    while (mqtt.inN)
        free(mqtt.in[--mqtt.inN].data);
}

uint32_t kiloHertz(float mhz)
{
    return (uint32_t)lroundf(mhz * 1000.0f);
}

bool sameChannel(uint32_t khz)
{
    return SimRadio::instance && kiloHertz(SimRadio::instance->getFreq()) == khz;
}

void dispatch(char kind, char *a)
{
    switch (kind) {
    case 'F': {
        char *p = a;
        const bool tuned = sameChannel(strtoul(p, &p, 10));
        const float snr = strtof(p, &p);
        const long rssi = strtol(p, &p, 10);
        while (*p == ' ')
            p++;
        uint8_t frame[256];
        const size_t n = unhex(p, frame, sizeof(frame));
        if (tuned)
            SimRadio::instance->receiveFrame(frame, n, snr, (int32_t)rssi);
        break;
    }
    case 'I':
    case 'A': {
        char *p = a;
        const long pin = strtol(p, &p, 10), value = strtol(p, &p, 10);
        if (pin < 0 || pin >= 64)
            die("bad pin");
        if (kind == 'A')
            analog[pin] = (int)value;
        else
            setInput((uint8_t)pin, value != 0);
        break;
    }
    case 'V':
        vbat = (uint16_t)atoi(a);
        break;
    case 'C': {
        char *p = a;
        if (sameChannel(strtoul(p, &p, 10)))
            carrierEnd = std::max<uint64_t>(carrierEnd, strtoull(p, nullptr, 10));
        break;
    }
    case 'D':
        diskFull = atoi(a) != 0;
        break;
    case 'X':
        writesLeft = atoi(a);
        break;
    case 'S':
        stat();
        break;
    case 'H':
        http(a);
        break;
    case 'N': {
        char *p = a;
        mqtt.state = (uint8_t)strtoul(p, &p, 10);
        mqtt.session = strtoul(p, nullptr, 16);
        mqtt.moved = true;
        mqttClear();
        break;
    }
    case 'M': {
        while (*a == ' ')
            a++;
        char *body = strchr(a, ' ');
        if (!body || body - a != 16)
            die("bad MQTT request");
        if (!mqtt.session || mqtt.inN == sizeof(mqtt.in) / sizeof(mqtt.in[0]))
            break; // lost, as on the board
        auto &m = mqtt.in[mqtt.inN];
        memcpy(m.cid, a, 16);
        m.cid[16] = 0;
        m.len = unhex(body + 1, scratch, sizeof(scratch));
        if (!(m.data = (char *)malloc(m.len + 1)))
            break;
        memcpy(m.data, scratch, m.len);
        mqtt.inN++;
        break;
    }
    default:
        die("unknown event");
    }
}

// Moves the clock to `target`, running timers and bench events on the way. Pins, sensors and power cuts act at any
// wait; radio and HTTP only when the main loop is idle, which they also wake.
void sleepUntil(uint64_t target, bool idle)
{
    for (;;) {
        Timer *tm = nullptr;
        for (auto &x : timers)
            if (x.cb && (!tm || x.at < tm->at))
                tm = &x;
        size_t e = 0;
        while (e < inboxN && !idle && !strchr("IAVXC", inbox[e].kind))
            e++;
        const uint64_t tEvent = e < inboxN ? inbox[e].t : UINT64_MAX, tTimer = tm ? tm->at : UINT64_MAX;
        const uint64_t next = std::min(target, std::min(tEvent, tTimer));
        if (next > horizon) {
            if (now < horizon)
                now = horizon;
#if !SIM_ASAN
            if (idle)
                watchStack();
#endif
            emit("E %llu\n", (unsigned long long)now);
            waitGrant();
            continue;
        }
        if (now < next)
            now = next;
        if (tTimer == next) {
            auto cb = tm->cb;
            tm->cb = nullptr;
            cb(tm->arg);
        } else if (tEvent == next) {
            const Event ev = inbox[e];
            memmove(inbox + e, inbox + e + 1, (inboxN - e - 1) * sizeof(Event));
            inboxN--;
            dispatch(ev.kind, args + ev.off);
            if (idle)
                return;
        } else {
            return;
        }
    }
}

class Pin : public GPIOPin
{
  public:
    explicit Pin(uint8_t n) : GPIOPin(n, "Sim") { setSilent(); }
    void writePin(PinStatus s) override
    {
        GPIOPin::writePin(s);
        if (level != (int)s)
            emit("P %llu %u %u\n", (unsigned long long)now, (unsigned)getPinNum(), (unsigned)s);
        level = (int)s;
    }
    int analogRead() override { return analog[getPinNum()]; }
    PinStatus input = HIGH;

  protected:
    PinStatus readPinHardware() override { return input; }

  private:
    int level = -1;
};
Pin *simPins[64];
} // namespace

void setInput(uint8_t pin, bool high)
{
    if (simPins[pin])
        simPins[pin]->input = high ? HIGH : LOW;
}

void setup()
{
    for (uint8_t i = 0; i < 64; i++)
        gpioBind(simPins[i] = new Pin(i));
    stackTop = (char *)__builtin_frame_address(0);
}

void transmit(const uint8_t *frame, size_t len, uint32_t airtimeMs, float mhz)
{
    emit("F %llu %u %u ", (unsigned long long)now, (unsigned)kiloHertz(mhz), (unsigned)airtimeMs);
    emitHex(frame, len);
    emit("\n");
}

bool channelBusy()
{
    return now < carrierEnd;
}

uint16_t batteryCentiV()
{
    return vbat;
}

bool startTimer(void (*cb)(void *), void *arg, uint64_t us)
{
    for (auto &x : timers)
        if (!x.cb) {
            x = {now + us, cb, arg};
            return true;
        }
    return false;
}

// One file operation. At the programmed one the power goes: nothing after it reaches the disk.
void fileOp()
{
    if (writesLeft > 0 && --writesLeft == 0) {
        emit("K %llu\n", (unsigned long long)now);
        flushOut();
        _exit(0);
    }
}
} // namespace irrigationSim

using namespace irrigationSim;

// ---------------------------------------------------------------------------
// Clock and waits (linked with -Wl,--wrap)
// ---------------------------------------------------------------------------
extern "C" int __wrap_gettimeofday(struct timeval *tv, void *tz)
{
    if (!start())
        return __real_gettimeofday(tv, tz);
    now++; // a loop that polls the clock without waiting still ends
    const uint64_t us = (uint64_t)epoch0 * 1000000u + now;
    tv->tv_sec = (time_t)(us / 1000000u);
    tv->tv_usec = (suseconds_t)(us % 1000000u);
    return 0;
}
extern "C" time_t __wrap_time(time_t *out)
{
    if (!start())
        return __real_time(out);
    const time_t t = (time_t)(epoch0 + (int64_t)(now / 1000000u));
    if (out)
        *out = t;
    return t;
}
extern "C" unsigned long __wrap_millis(void)
{
    start();
    now++;
    return (uint32_t)((now - bootAt) / 1000u) + bootMillis; // 32 bits, as on the ESP32
}
extern "C" unsigned long __wrap_micros(void)
{
    start();
    now++;
    return (uint32_t)(now - bootAt);
}
extern "C" int __wrap_usleep(useconds_t us)
{
    if (!start())
        return __real_usleep(us);
    sleepUntil(now + us, false);
    return 0;
}
// The wait of the main loop.
bool __wrap_semTake(void *self, uint32_t msec) __asm__("__wrap__ZN11concurrency20BinarySemaphorePosix4takeEj");
bool __wrap_semTake(void *self, uint32_t msec)
{
    if (!start())
        return __real__ZN11concurrency20BinarySemaphorePosix4takeEj(self, msec);
    if (__real__ZN11concurrency20BinarySemaphorePosix4takeEj(self, 0))
        return true;
    sleepUntil(now + (uint64_t)msec * 1000u, true);
    return __real__ZN11concurrency20BinarySemaphorePosix4takeEj(self, 0);
}
void __wrap_rebootNode() __asm__("__wrap__Z6rebootv");
void __wrap_rebootNode()
{
    if (started) {
        emit("R %llu\n", (unsigned long long)now);
        flushOut();
    }
    __real__Z6rebootv();
}
extern "C" size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    if (f == stdout || f == stderr)
        return __real_fwrite(p, size, n, f);
    if (diskFull)
        return 0;
    if (writesLeft == 1) { // half of the last block reaches the disk
        __real_fwrite(p, 1, size * n / 2, f);
        fflush(f);
    }
    fileOp();
    return __real_fwrite(p, size, n, f);
}
extern "C" int __wrap_rename(const char *a, const char *b)
{
    fileOp();
    return __real_rename(a, b);
}

// ---------------------------------------------------------------------------
// MQTT connection of the gateway (on the board: MqttLink.cpp over esp-mqtt)
// ---------------------------------------------------------------------------
void MqttLink::configure(const MqttConfig &c, uint32_t)
{
    mqtt.config = c;
    mqtt.ask = true;
    mqtt.moved = false;
    mqttClear();
    sessionId = 0;
    st = c.enabled ? State::WAIT_CLOCK : State::OFF;
    stSinceMs = millis();
    if (!c.enabled)
        emit("N %llu -\n", (unsigned long long)now);
}
// The simulator has no Wi-Fi: only the clock can hold the connection back.
void MqttLink::tick(bool, bool clockOk)
{
    if (!mqtt.ask || !mqtt.config.enabled || !clockOk)
        return;
    mqtt.ask = false;
    st = State::CONNECTING;
    stSinceMs = millis();
    emit("N %llu %s %u %s %s\n", (unsigned long long)now, mqtt.config.host, mqtt.config.port, mqtt.config.user, mqtt.config.pass);
}
bool MqttLink::receive(Message &out)
{
    if (mqtt.moved) { // the gateway sees the new session before anything that came with it
        mqtt.moved = false;
        st = (State)mqtt.state;
        stSinceMs = millis();
        sessionId = mqtt.session;
        return false;
    }
    if (!mqtt.inN)
        return false;
    memcpy(out.cid, mqtt.in[0].cid, sizeof(out.cid));
    session(out.session);
    out.len = mqtt.in[0].len;
    out.data = mqtt.in[0].data;
    memmove(mqtt.in, mqtt.in + 1, --mqtt.inN * sizeof(mqtt.in[0]));
    return true;
}
void MqttLink::freeMessage(Message &m)
{
    free(m.data);
    m.data = nullptr;
}
bool MqttLink::send(Topic t, const char *cid, const char *data, size_t len)
{
    if (!sessionId.load() || mqtt.moved)
        return false;
    emit("M %llu %c %s ", (unsigned long long)now, t == Topic::SUMMARY ? 'S' : 'A', cid[0] ? cid : "-");
    emitHex((const uint8_t *)data, len);
    emit("\n");
    return true;
}

// Parts of the module that need the ESP32 bootloader.
bool IrrigationModule::portalOtaArm(const IrrigationWeb::OtaArmReq &)
{
    return false;
}
void IrrigationModule::portalFillOtaStatus(IrrigationWeb::OtaStatusCtx &) {}
#endif
