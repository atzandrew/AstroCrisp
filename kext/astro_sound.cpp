// SPDX-License-Identifier: MIT
/* The Astro's speakers and microphones as two sound devices of macOS. macOS mixes; clip() writes the result straight into the ring that the chip's audio block
 * (afe_hw.hpp) reads on its own and sends to the codec, and convert() reads the ring that the block fills. Each ring interrupts four times a round, and the
 * interrupt tells macOS when a round began. The block has power while one of the two runs. How an IOAudioDevice and an IOAudioEngine are made here is Malum's
 * hdmi_audio_engine.cpp, as are the volume steps, the dither and the rounding.
 *
 * The codec is in the power chip, which this driver may not write to yet (kCodecAllowed): until then the stream runs as it should, nothing is heard, and macOS
 * gets no microphones. Only with astro_sound=1 in the boot-args. With astro_sound=2 the block records what it plays, without the codec: the driver compares
 * that by itself at the start, and macOS gets the microphones, which then hear what macOS plays. */
#include "astro_sound.hpp"
#include "afe_hw.hpp"
#include "astro_addresses.h"
#include "codec_mt6359.hpp"
#include "hdmi_audio_calc.hpp"
#include "irq_kernel.hpp"
#include "platform_helpers.hpp"

namespace astro {
using namespace malum;
namespace calc = malum::hdmi_audio::calc;
namespace {

constexpr bool kCodecAllowed = false;

/* As in IOAudioTypes.h */
struct SampleRate {
    uint32_t hz, fraction;
};
struct StreamFormat {
    uint32_t channels, format, numbers;
    uint8_t bits, width, high_aligned, little_endian, mixable, pad[3];
    uint32_t tag;
};
constexpr StreamFormat kFormats[] = {{2u, 0x6c70636du, 0x73696e74u, 24u, 32u, 1u, 1u, 1u, {}, 0u}, {2u, 0x6c70636du, 0x73696e74u, 16u, 16u, 1u, 1u, 1u, {}, 0u}};
constexpr uint32_t kBuiltIn = 0x626c746eu, kOutput = 0x6f757470u;                             /* 'bltn', 'outp' */
constexpr uint32_t kSpeaker = 0x6973706bu, kHeadphones = 0x6864706eu;                         /* 'ispk', 'hdpn' */
constexpr uint32_t kSpeakerTerminal = 0x301u, kMicrophoneTerminal = 0x201u;                   /* a stream's IOAudioStreamTerminalType */
constexpr uint32_t kDeviceBytes = 0xe0u, kEngineBytes = 0x118u, kStreamBytes = 0x150u;
constexpr uint32_t kSlotConvertInput = kpi::kSlotAudioClip + 2u;

constexpr uint32_t kFrames = 16384u, kPeriod = kFrames / 4u, kRingBytes = kFrames * 8u;
constexpr uint32_t kAhead = 512u;       /* how far macOS keeps away from the block's position; 11 ms */
constexpr uint32_t kRamp = 256u;        /* frames for a change of volume */
constexpr uint32_t kStartVolume = 120u; /* of 176: -21 dB. macOS remembers the user's */
constexpr uint32_t kNotes = 64u;
constexpr uint32_t kAmplifierPin = 30u, kLinkPin = 214u;

/* What plays, and what records */
struct Side {
    bool plays = false;
    const sound::Port *port = nullptr;
    platform::UncachedDmaRegion memory;
    void *device = nullptr, *engine = nullptr;
    IOAudioStream *stream = nullptr;
    uint32_t hz = 48000u, format = 0u;

    /* With the lock, which also keeps the interrupt away from a block without power */
    bool running = false;
    sound::Stream now{};
    sound::Ring ring{};
    uint64_t began = 0u, seen = 0u, stamped = 0u;
    uint32_t interrupts = 0u;
    struct {
        uint32_t us, frame;
    } notes[kNotes]{}; /* the first interrupts of a stream, for the log */
    uint32_t pieces = 0u, next = 0u, jumps = 0u; /* what macOS wrote or read: how often, where it goes on, how often it did not go on there */
    int32_t closest = 0;                        /* the fewest frames between it and the block */
    struct {
        uint32_t us;
        int32_t by, away;
    } jump[8]{};
};

struct Sound {
    sound::Afe<MmioRegion> afe{};
    MmioRegion pins;
    IOService *nub = nullptr;
    IOLock *power = nullptr; /* around starting and stopping, which sleep */
    uint32_t users = 0u, lines = 0u;
    bool loop = false;
    Side sides[2]{}, &play = sides[0], &record = sides[1];
    uint32_t gain = 0u, muted = 0u, applied = 0u, outlet = kSpeaker; /* the gains are 16.16 */
    uint64_t dither = calc::kDitherSeed;
    KernelWait lock{};
} *s;

/* The compiler has no <new> here */
struct Here {};
} // namespace
} // namespace astro
void *operator new(size_t, void *at, astro::Here) noexcept { return at; }
namespace astro {
namespace {

Side *side_of(const void *engine) noexcept { return engine && engine == s->play.engine ? &s->play : engine && engine == s->record.engine ? &s->record : nullptr; }

uint64_t ns_of(uint64_t ticks) noexcept {
    uint64_t ns = 0u;
    kpi_absolutetime_to_nanoseconds(ticks, &ns);
    return ns;
}
uint64_t ticks_of(uint64_t ns) noexcept {
    uint64_t t = 0u;
    kpi_nanoseconds_to_absolutetime(ns, &t);
    return t;
}

/* ---- The codec and the amplifier ---- */

struct PowerChip {
    bool read(uint16_t, uint16_t &) noexcept { return kCodecAllowed; }
    bool write(uint16_t, uint16_t) noexcept { return kCodecAllowed; }
    void wait(uint16_t us) noexcept { kpi_IODelay(us); }
};

/* The speakers' own amplifier behind the codec's headphone outputs: off for headphones */
void amplifier(bool on) noexcept {
    if constexpr (!kCodecAllowed) return;
    s->pins.wr32(0x100u + kAmplifierPin / 32u * 16u + (on ? 4u : 8u), 1u << kAmplifierPin % 32u);
}

/* The link's clock, sync and two data lines */
void link_pins(bool on) noexcept {
    for (uint32_t pin = kLinkPin; pin < kLinkPin + 4u; ++pin) {
        const uint32_t reg = 0x300u + pin / 8u * 16u, shift = pin % 8u * 4u;
        s->pins.wr32(reg + 8u, 15u << shift);
        if (on) s->pins.wr32(reg + 4u, 1u << shift);
    }
}

bool codec_start() noexcept {
    if constexpr (!kCodecAllowed) return false;
    PowerChip chip;
    link_pins(true);
    if (!sound::codec::run(chip, sound::codec::kInit) || !sound::codec::run(chip, sound::codec::kStart)) return false;
    amplifier(s->outlet == kSpeaker);
    return true;
}

void codec_stop() noexcept {
    if constexpr (!kCodecAllowed) return;
    PowerChip chip;
    amplifier(false);
    (void)sound::codec::run(chip, sound::codec::kStop);
    link_pins(false);
}

/* ---- The streams ---- */

void moved_on(Side &d, uint64_t now) noexcept {
    const uint32_t frame = s->afe.frame(*d.port, d.now);
    const auto began = d.ring.interrupt(frame, ns_of(now - d.seen) * d.now.hz / 1000000000u);
    d.seen = now;
    if (d.interrupts < kNotes) d.notes[d.interrupts] = {uint32_t(ns_of(now - d.began) / 1000u), frame};
    ++d.interrupts;
    for (uint32_t i = began.rounds; i--;) {
        uint64_t at = now - ticks_of((uint64_t(i) * d.now.frames + began.ago) * 1000000000u / d.now.hz);
        if (at <= d.stamped) at = d.stamped + 1u;
        d.stamped = at;
        if (d.engine) kpi_IOAudioEngine_takeTimeStamp(d.engine, true, &at);
    }
}

/* macOS writes or reads `frames` from `first` on, which should be where it stopped, ahead of what plays or behind what records */
void touched(Side &d, uint32_t first, uint32_t frames) noexcept {
    const bool held = s->lock.lock();
    if (d.running) {
        const int32_t half = int32_t(kFrames / 2u);
        const auto near = [&](uint32_t from, uint32_t to) { return int32_t((to + kFrames + kFrames / 2u - from) % kFrames) - half; };
        const uint32_t at = s->afe.frame(*d.port, d.now);
        const int32_t away = d.plays ? near(at, first) : near((first + frames) % kFrames, at), by = near(d.next, first);
        if (!d.pieces || away < d.closest) d.closest = away;
        if (d.pieces && by) {
            if (d.jumps < 8u) d.jump[d.jumps] = {uint32_t(ns_of(kpi_mach_absolute_time() - d.began) / 1000u), by, away};
            ++d.jumps;
        }
        ++d.pieces;
        d.next = (first + frames) % kFrames;
    }
    s->lock.unlock(held);
}

void on_interrupt(OSObject *, void *, IOService *, int) {
    const uint64_t now = kpi_mach_absolute_time();
    const bool held = s->lock.lock();
    if (s->play.running || s->record.running) {
        const uint32_t came = s->afe.take_interrupts();
        for (Side &d : s->sides)
            if (d.running && came & d.port->interrupt) moved_on(d, now);
    }
    s->lock.unlock(held);
}

/* The block for one side more, or less */
bool power_for_one_more() noexcept {
    if (s->users++) return true;
    const auto r = s->afe.power_up();
    if (r == sound::Result::Ok && s->afe.open(s->loop)) return true;
    klog("[ASTRO-SOUND] the audio block does not start: error %u, power %x\n", unsigned(r), s->afe.power.rd32(0x354));
    if (r == sound::Result::Ok) (void)s->afe.power_down();
    --s->users;
    return false;
}
void power_for_one_less() noexcept {
    if (--s->users) return;
    s->afe.close();
    const auto r = s->afe.power_down();
    if (r != sound::Result::Ok) klog("[ASTRO-SOUND] the power does not go off: error %u, state %x\n", unsigned(r), s->afe.power.rd32(0x354));
}

/* Against the interrupt. The two sides, which share registers, are kept apart by Sound::power */
template <class Work> auto locked(Work work) noexcept {
    const bool held = s->lock.lock();
    const auto result = work();
    s->lock.unlock(held);
    return result;
}

bool start_stream(Side &d) noexcept {
    const platform::ScopedIoLock power(s->power);
    if (d.running || !power_for_one_more()) return false;
    mem_zero(reinterpret_cast<void *>(d.memory.uncached_va), kRingBytes);
    platform::dsb_sy();
    d.now = {d.memory.phys, kFrames, 2u * kFormats[d.format].width / 8u, kPeriod, d.hz};
    if (!locked([&] { return s->afe.prepare(*d.port, d.now); })) {
        klog("[ASTRO-SOUND] this stream is not possible\n");
        power_for_one_less();
        return false;
    }
    if (d.plays) {
        s->afe.dac(d.hz);
        (void)codec_start();
    } else if (!s->loop)
        s->afe.adc();
    return locked([&] {
        d.ring = {kFrames, kPeriod};
        d.interrupts = d.pieces = d.jumps = 0u;
        d.began = d.seen = d.stamped = kpi_mach_absolute_time();
        if (d.engine) kpi_IOAudioEngine_takeTimeStamp(d.engine, false, &d.began);
        d.running = true;
        s->afe.go(*d.port);
        return true;
    });
}

/* How much later than the earliest one the interrupts came, and how far the position was beyond theirs */
void report(const Side &d, uint64_t took) noexcept {
    if (s->lines >= 100u) return;
    ++s->lines;
    const uint32_t count = d.interrupts < kNotes ? d.interrupts : kNotes;
    int first = 0, latest = 0;
    uint32_t least = ~0u, most = 0u, late = 0u;
    const auto off = [&](uint32_t i) { return int(int64_t(d.notes[i].us) - int64_t(uint64_t(i + 1u) * kPeriod * 1000000u / d.now.hz)); };
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t beyond = d.notes[i].frame % kPeriod;
        if (!i || off(i) < first) first = off(i);
        if (!i || off(i) > latest) latest = off(i);
        if (beyond < least) least = beyond;
        if (beyond > most) most = beyond;
    }
    for (uint32_t i = 0u; i < count; ++i) late += off(i) > first + 100;
    klog("[ASTRO-SOUND] %s %llu ms at %u Hz, %u bytes a frame: %llu frames, %u interrupts of %u, %llu rounds; first %u: %d to %d us late, %u over 100 us, position %u to %u beyond\n",
         d.plays ? "played" : "recorded", took / 1000000u, d.now.hz, d.now.frame_bytes, d.ring.total, d.interrupts, kPeriod, d.ring.rounds, count, first, latest, late, least, most);
    if (!d.pieces) return;
    klog("[ASTRO-SOUND] macOS: %u pieces, at the closest %d frames away, %u jumps\n", d.pieces, d.closest, d.jumps);
    for (uint32_t i = 0u; i < d.jumps && i < 8u; ++i) klog("[ASTRO-SOUND] jump after %u us by %d frames, then %d away\n", d.jump[i].us, d.jump[i].by, d.jump[i].away);
}

void stop_stream(Side &d) noexcept {
    const platform::ScopedIoLock power(s->power);
    if (!d.running) return;
    const uint64_t took = locked([&] {
        const uint64_t now = kpi_mach_absolute_time();
        d.ring.advance(s->afe.frame(*d.port, d.now), ns_of(now - d.seen) * d.now.hz / 1000000000u);
        s->afe.stop(*d.port);
        d.running = false;
        return ns_of(now - d.began);
    });
    if (d.plays) {
        codec_stop();
        s->afe.dac_off();
    } else
        s->afe.adc_off();
    power_for_one_less();
    report(d, took);
}

uint32_t position(Side &d) noexcept {
    return locked([&] { return d.running ? s->afe.frame(*d.port, d.now) : 0u; });
}

/* Plays a pattern that no two frames share, records it, and compares. True if every frame came back as it went */
bool try_loop(uint32_t hz, uint32_t format) noexcept {
    Side &p = s->play, &r = s->record;
    p.hz = r.hz = hz;
    p.format = r.format = format;
    if (!start_stream(p)) return false;
    const bool wide = kFormats[format].width == 32u;
    auto *out = reinterpret_cast<volatile uint32_t *>(p.memory.uncached_va);
    const auto *in = reinterpret_cast<const volatile uint32_t *>(r.memory.uncached_va);
    for (uint32_t i = 0u; i < kFrames; ++i)
        if (wide) {
            out[2u * i] = (i + 1u) << 8 | 0x01000000u;
            out[2u * i + 1u] = (i + 1u) << 8 | 0x82000000u;
        } else
            out[i] = (i + 1u) | (0xffffu ^ (i + 1u)) << 16;
    platform::dsb_sy();
    kpi_IOSleep(20u);
    bool good = start_stream(r);
    if (good) {
        kpi_IOSleep(500u); /* more than a round of either */
        stop_stream(r);
        const uint32_t from = 1000u, count = 8000u; /* away from where the rounds and the stream meet */
        const uint32_t first = wide ? (in[2u * from] >> 8 & 0xffffu) : in[from] & 0xffffu;
        uint32_t same = 0u;
        for (uint32_t i = 0u; i < count; ++i) {
            const uint32_t n = (first - 1u + i) % kFrames + 1u, at = from + i;
            same += wide ? in[2u * at] == (n << 8 | 0x01000000u) && in[2u * at + 1u] == (n << 8 | 0x82000000u) : in[at] == (n | (0xffffu ^ n) << 16);
        }
        good = same == count;
        klog("[ASTRO-SOUND] loop at %u Hz, %u bits: %u of %u frames as they were; the first: %x %x %x %x\n", hz, kFormats[format].bits, same, count, in[wide ? 2u * from : from],
             in[(wide ? 2u * from : from) + 1u], in[(wide ? 2u * from : from) + 2u], in[(wide ? 2u * from : from) + 3u]);
    }
    stop_stream(p);
    return good;
}

/* ---- What macOS calls ---- */

/* An engine class for each side: macOS tells devices apart by the class name of their engine */
CustomMetaClass g_device_meta{}, g_engine_metas[2]{};
uint64_t *g_device_table = nullptr, *g_engine_tables[2]{};

OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
const OSMetaClass *device_meta(void *) noexcept { return g_device_meta.as_meta(); }
template <int kSide> const OSMetaClass *engine_meta(void *) noexcept { return g_engine_metas[kSide].as_meta(); }
void device_gone(void *self) noexcept {
    kpi_IOAudioDevice_dtor(self);
    kpi_IOFreeData(self, kDeviceBytes);
}
void engine_gone(void *self) noexcept {
    kpi_IOAudioEngine_dtor(self);
    kpi_IOFreeData(self, kEngineBytes);
}

int32_t on_volume(OSObject *, IOAudioControl *, int32_t, int32_t value) noexcept {
    if (value < 0 || value > 176) return kIOReturnBadArgument;
    __atomic_store_n(&s->gain, calc::volume_gain(uint32_t(value)), __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}
int32_t on_mute(OSObject *, IOAudioControl *, int32_t, int32_t value) noexcept {
    __atomic_store_n(&s->muted, value != 0, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}

void add_control(void *engine, IOAudioControl *control, int32_t (*handler)(OSObject *, IOAudioControl *, int32_t, int32_t) noexcept) noexcept {
    if (!control) return;
    kpi_IOAudioControl_setValueChangeHandler(control, handler, reinterpret_cast<OSObject *>(engine));
    if (kpi_IOAudioEngine_addDefaultAudioControl(engine, control) != kIOReturnSuccess) klog("[ASTRO-SOUND] a control is missing\n");
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(control));
}

const _IOAudioStreamFormat *apple(const StreamFormat &f) noexcept { return reinterpret_cast<const _IOAudioStreamFormat *>(&f); }
const _IOAudioSampleRate *apple(const SampleRate &r) noexcept { return reinterpret_cast<const _IOAudioSampleRate *>(&r); }

/* The speakers and the headphones are on the same outputs. macOS does not learn here yet if something is plugged in */
int32_t on_outlet(OSObject *, IOAudioControl *, int32_t, int32_t value) noexcept {
    if (uint32_t(value) != kSpeaker && uint32_t(value) != kHeadphones) return kIOReturnBadArgument;
    const platform::ScopedIoLock power(s->power);
    s->outlet = uint32_t(value);
    if (s->play.running) amplifier(s->outlet == kSpeaker);
    return kIOReturnSuccess;
}

IOAudioControl *outlets() noexcept {
    const auto create = reinterpret_cast<IOAudioControl *(*)(int32_t, uint32_t, const char *, uint32_t)>(ASTRO_OUTPUT_SELECTOR);
    const auto add = reinterpret_cast<int32_t (*)(IOAudioControl *, int32_t, const char *)>(ASTRO_ADD_SELECTION);
    IOAudioControl *control = create(int32_t(kSpeaker), 0u, "All", 2u);
    if (control) {
        (void)add(control, int32_t(kSpeaker), "Speakers");
        (void)add(control, int32_t(kHeadphones), "Headphones");
    }
    return control;
}

bool engine_init(void *self, IOService *provider) noexcept {
    Side *d = side_of(self);
    if (!d || !kpi_IOAudioEngine_initHardware(self, provider)) return false;
    kpi_IOAudioEngine_setDescription(self, d->plays ? "Astro Slide Speakers" : "Astro Slide Microphones");
    const SampleRate rate{d->hz, 0u};
    kpi_IOAudioEngine_setSampleRate(self, apple(rate));
    kpi_IOAudioEngine_setNumSampleFramesPerBuffer(self, kFrames);
    kpi_IOAudioEngine_setSampleOffset(self, kAhead);

    IOAudioStream *stream = kpi_IOAudioStream_alloc(&kpi_gMetaClass_IOAudioStream);
    if (!stream || !kpi_IOAudioStream_initWithAudioEngine(stream, reinterpret_cast<IOAudioEngine *>(self), d->plays ? 0u : 1u, 1u, d->plays ? "Speakers" : "Microphones", nullptr))
        return false;
    kpi_IOAudioStream_setSampleBuffer(stream, reinterpret_cast<void *>(d->memory.uncached_va), kRingBytes);
    for (const StreamFormat &f : kFormats)
        for (const sound::Rate &r : sound::kRates) {
            if (!d->plays && r.hz != 48000u) continue;
            const SampleRate hz{r.hz, 0u};
            kpi_IOAudioStream_addAvailableFormat(stream, apple(f), apple(hz), apple(hz), nullptr, 0u);
        }
    kpi_IOAudioStream_setFormat(stream, apple(kFormats[d->format]), false);
    (void)kpi_IORegistryEntry_setPropU64(stream, "IOAudioStreamTerminalType", d->plays ? kSpeakerTerminal : kMicrophoneTerminal, 32u);
    if (kpi_IOAudioEngine_addAudioStream(self, stream) != kIOReturnSuccess) return false;
    d->stream = stream;
    if (!d->plays) return true; /* their gain is the codec's */

    s->gain = s->applied = calc::volume_gain(kStartVolume);
    add_control(self, kpi_IOAudioLevelControl_createVolumeControl(int32_t(kStartVolume), 0, 176, -4340226 /* -66.2 dB */, 0, 0u, "All", 0u, kOutput), on_volume);
    add_control(self, kpi_IOAudioToggleControl_createMuteControl(false, 0u, "All", 1u, kOutput), on_mute);
    add_control(self, outlets(), on_outlet);
    return true;
}

int32_t engine_start(void *self) noexcept {
    Side *d = side_of(self);
    if (!d) return kIOReturnBadArgument;
    if (d->running) return kIOReturnBusy;
    if (d->plays) s->applied = 0u; /* fades in */
    return start_stream(*d) ? kIOReturnSuccess : kIOReturnIOError;
}
int32_t engine_stop(void *self) noexcept {
    if (Side *d = side_of(self)) stop_stream(*d);
    return kIOReturnSuccess;
}
uint32_t engine_frame(void *self) noexcept {
    Side *d = side_of(self);
    return d ? position(*d) : 0u;
}
bool engine_no_intervals(void *) noexcept { return false; }

bool same(const StreamFormat &a, const StreamFormat &b) noexcept {
    return a.channels == b.channels && a.format == b.format && a.numbers == b.numbers && a.bits == b.bits && a.width == b.width && a.high_aligned == b.high_aligned &&
           a.little_endian == b.little_endian;
}

int32_t change_format(void *self, const _IOAudioStreamFormat *format, const _IOAudioSampleRate *rate) noexcept {
    Side *d = side_of(self);
    if (!d) return kIOReturnBadArgument;
    uint32_t which = d->format, hz = d->hz;
    if (format) {
        for (which = 0u; which < 2u; ++which)
            if (same(*reinterpret_cast<const StreamFormat *>(format), kFormats[which])) break;
        if (which == 2u) return kIOReturnUnsupported;
    }
    if (rate) {
        const auto *r = reinterpret_cast<const SampleRate *>(rate);
        if (r->fraction || !sound::find_rate(r->hz) || (!d->plays && r->hz != 48000u)) return kIOReturnUnsupported;
        hz = r->hz;
    }
    if (which == d->format && hz == d->hz) return kIOReturnSuccess;
    if (d->running) return kIOReturnBusy; /* macOS pauses the engine first */
    d->format = which;
    d->hz = hz;
    return kIOReturnSuccess;
}
int32_t engine_format(void *self, IOAudioStream *, const _IOAudioStreamFormat *format, const _IOAudioSampleRate *rate) noexcept { return change_format(self, format, rate); }
int32_t engine_format_extended(void *self, IOAudioStream *, const _IOAudioStreamFormat *format, const void *, const _IOAudioSampleRate *rate) noexcept {
    return change_format(self, format, rate);
}

int32_t engine_clip(void *, const void *mix, void *samples, uint32_t first, uint32_t frames, const _IOAudioStreamFormat *format, IOAudioStream *stream) noexcept {
    const StreamFormat &f = kFormats[s->play.format];
    if (!mix || samples != reinterpret_cast<void *>(s->play.memory.uncached_va) || stream != s->play.stream || !format || !same(*reinterpret_cast<const StreamFormat *>(format), f) ||
        first >= kFrames || frames > kFrames - first)
        return kIOReturnBadArgument;
    touched(s->play, first, frames);
    const uint32_t gain = __atomic_load_n(&s->muted, __ATOMIC_ACQUIRE) ? 0u : __atomic_load_n(&s->gain, __ATOMIC_ACQUIRE);
    auto *wide = static_cast<volatile uint32_t *>(samples) + (f.width == 32u ? 2u * first : first); /* a frame of 16 bits is one word */
    (void)calc::convert_mix(static_cast<const calc::mix_word *>(mix) + 2u * first, frames, 2u, f.bits, s->applied, gain, frames < kRamp ? frames : kRamp, s->dither,
                            [&](uint32_t, const int32_t *out) noexcept {
                                if (f.width == 32u) {
                                    *wide++ = uint32_t(out[0]) << 8;
                                    *wide++ = uint32_t(out[1]) << 8;
                                } else
                                    *wide++ = (uint32_t(out[0]) & 0xffffu) | uint32_t(out[1]) << 16;
                            });
    if (frames) s->applied = gain;
    platform::dsb_sy();
    return kIOReturnSuccess;
}

int32_t engine_convert(void *, const void *samples, void *to, uint32_t first, uint32_t frames, const _IOAudioStreamFormat *format, IOAudioStream *stream) noexcept {
    const StreamFormat &f = kFormats[s->record.format];
    if (!to || samples != reinterpret_cast<void *>(s->record.memory.uncached_va) || stream != s->record.stream || !format ||
        !same(*reinterpret_cast<const StreamFormat *>(format), f) || first >= kFrames || frames > kFrames - first)
        return kIOReturnBadArgument;
    touched(s->record, first, frames);
    auto *out = static_cast<uint32_t *>(to);
    const auto *in = static_cast<const volatile uint32_t *>(samples) + (f.width == 32u ? 2u * first : first);
    for (uint32_t i = 0u; i < frames; ++i)
        if (f.width == 32u) {
            *out++ = sound::float_of(int32_t(*in++) >> 8);
            *out++ = sound::float_of(int32_t(*in++) >> 8);
        } else {
            const uint32_t both = *in++;
            *out++ = sound::float_of(int32_t(both << 16) >> 8);
            *out++ = sound::float_of(int32_t(both & 0xffff0000u) >> 8);
        }
    return kIOReturnSuccess;
}

bool device_init(void *self, IOService *provider) noexcept {
    Side &d = self == s->play.device ? s->play : s->record;
    if (!kpi_IOAudioDevice_initHardware(self, provider)) return false;
    kpi_IOAudioDevice_setDeviceName(self, d.plays ? "Astro Slide Speakers" : "Astro Slide Microphones");
    kpi_IOAudioDevice_setManufacturerName(self, "Planet Computers");
    kpi_IOAudioDevice_setDeviceModelName(self, "MT6873 AFE, MT6359P");
    kpi_IOAudioDevice_setDeviceTransportType(self, kBuiltIn);
    void *engine = kpi_IOMallocData(kEngineBytes);
    if (!engine) return false;
    mem_zero(engine, kEngineBytes);
    const uint32_t which = d.plays ? 0u : 1u;
    kpi_IOAudioEngine_ctor(engine, g_engine_metas[which].as_meta());
    install_vptr(engine, g_engine_tables[which]);
    kpi_OSMetaClass_instanceConstructed(g_engine_metas[which].as_meta());
    d.engine = engine; /* engine_init() looks for it */
    const bool good = kpi_IOAudioEngine_init(engine, nullptr) && kpi_IOAudioDevice_activateAudioEngine(self, reinterpret_cast<IOAudioEngine *>(engine)) == kIOReturnSuccess;
    if (!good) d.engine = nullptr;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(engine)); /* the device keeps it */
    return good;
}

bool make_classes() noexcept {
    if (kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudioFamily")) return false;
    if (kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioDevice) != kDeviceBytes || kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioEngine) != kEngineBytes ||
        kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAudioStream) != kStreamBytes)
        return false;
    void *load = kpi_OSMetaClass_preModLoad("com.apple.iokit.IOAudioFamily");
    if (!load) return false;
    const bool classes = g_device_meta.init("AstroSoundDevice", &kpi_gMetaClass_IOAudioDevice, kDeviceBytes, no_factory) &&
                         g_engine_metas[0].init("AstroSpeakerEngine", &kpi_gMetaClass_IOAudioEngine, kEngineBytes, no_factory) &&
                         g_engine_metas[1].init("AstroMicrophoneEngine", &kpi_gMetaClass_IOAudioEngine, kEngineBytes, no_factory);
    kpi_OSMetaClass_postModLoad(load);
    g_device_table = clone_vtable(kpi_vtable_IOAudioDevice, kpi::kVtableSlotsIOAudioDevice);
    for (uint64_t *&table : g_engine_tables) table = clone_vtable(kpi_vtable_IOAudioEngine, kpi::kVtableSlotsIOAudioEngine);
    if (!classes || !g_device_table || !g_engine_tables[0] || !g_engine_tables[1]) return false;
    set_vslot(g_device_table, kpi::kSlotDtorD0, device_gone);
    set_vslot(g_device_table, kpi::kSlotGetMetaClass, device_meta);
    set_vslot(g_device_table, kpi::kSlotAudioDeviceInitHardware, device_init);
    for (uint64_t *table : g_engine_tables) {
        set_vslot(table, kpi::kSlotDtorD0, engine_gone);
        set_vslot(table, kpi::kSlotAudioFormat, engine_format);
        set_vslot(table, kpi::kSlotAudioFormatExtended, engine_format_extended);
        set_vslot(table, kpi::kSlotAudioEngineInitHardware, engine_init);
        set_vslot(table, kpi::kSlotAudioCurrentFrame, engine_frame);
        set_vslot(table, kpi::kSlotAudioStartEngine, engine_start);
        set_vslot(table, kpi::kSlotAudioStopEngine, engine_stop);
        set_vslot(table, kpi::kSlotAudioClip, engine_clip);
        set_vslot(table, kpi::kSlotAudioHiRes, engine_no_intervals);
        set_vslot(table, kSlotConvertInput, engine_convert);
    }
    set_vslot(g_engine_tables[0], kpi::kSlotGetMetaClass, engine_meta<0>);
    set_vslot(g_engine_tables[1], kpi::kSlotGetMetaClass, engine_meta<1>);
    return true;
}

bool publish(Side &d) noexcept {
    void *device = kpi_IOMallocData(kDeviceBytes);
    if (!device) return false;
    mem_zero(device, kDeviceBytes);
    kpi_IOAudioDevice_ctor(device, g_device_meta.as_meta());
    install_vptr(device, g_device_table);
    kpi_OSMetaClass_instanceConstructed(g_device_meta.as_meta());
    d.device = device;
    auto *service = static_cast<IOService *>(device);
    const bool attached = kpi_IOAudioDevice_init(device, nullptr) && kpi_IOService_attach(service, s->nub);
    if (!attached || !kpi_IOAudioDevice_start(device, s->nub)) {
        d.device = d.engine = nullptr;
        if (attached) kpi_IOService_detach(service, s->nub);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(device));
        return false;
    }
    kpi_IOService_registerService(service, 0u);
    return true;
}

} // namespace

bool start_sound() noexcept {
    uint32_t enable = 0u;
    if (!kpi_PE_parse_boot_argn("astro_sound", &enable, sizeof(enable)) || !enable || enable > 2u) return false;
    IORegistryEntry *node = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/afe"); /* only there on the Astro */
    if (!node) return false;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(node));
    s = static_cast<Sound *>(kpi_IOMallocData(sizeof(Sound))); /* stays: macOS may keep the devices */
    if (!s) return false;
    new (s, Here{}) Sound;
    s->power = kpi_IOLockAlloc();
    if (!s->power || !s->lock.init()) return false;
    auto &afe = s->afe;
    if (!afe.top.map(sound::kTopPa, 0x1000u) || !afe.infra.map(sound::kInfraPa, 0x1000u) || !afe.power.map(sound::kPowerPa, 0x1000u) || !afe.regs.map(sound::kAfePa, 0x1000u) ||
        !s->pins.map(0x10005000ull, 0x1000u))
        return false;
    afe.delay_us = kpi_IODelay;
    s->play.plays = true;
    s->play.port = &sound::kPlay;
    s->record.port = &sound::kRecord;
    /* The rings are ordinary memory without a cache, because macOS clears them with instructions that device memory does not take */
    for (Side &d : s->sides)
        if (!d.memory.alloc_combined(kRingBytes, 16384u) || reinterpret_cast<void *>(d.memory.uncached_va) != kpi_IOBufferMemoryDescriptor_getBytesNoCopy(d.memory.desc)) {
            klog("[ASTRO-SOUND] no memory without a cache\n");
            return false;
        }
    klog("[ASTRO-SOUND] audio block: power %x %x %x, protection %x, clocks %x %x %x %x; amplifier pin %s\n", afe.power.rd32(0x354), afe.power.rd32(0x16c), afe.power.rd32(0x170),
         afe.infra.rd32(0x724), afe.infra.rd32(0x94), afe.infra.rd32(0xac), afe.top.rd32(0x80), afe.top.rd32(0x90), s->pins.rd32(0x100) & 1u << kAmplifierPin ? "high" : "low");
    /* Off, however Linux has left it */
    auto r = afe.power_up();
    if (r == sound::Result::Ok) {
        klog("[ASTRO-SOUND] it was at %x\n", afe.regs.rd32(0x10));
        afe.stop(sound::kPlay);
        afe.stop(sound::kRecord);
        afe.converters = 3u;
        afe.dac_off();
        afe.adc_off();
        afe.close();
        r = afe.power_down();
    }
    if (r != sound::Result::Ok) {
        klog("[ASTRO-SOUND] no audio block: error %u, power %x\n", unsigned(r), afe.power.rd32(0x354));
        return false;
    }
    s->nub = take_interrupt("/arm-io/afe", 0, on_interrupt, nullptr);
    if (!s->nub) {
        klog("[ASTRO-SOUND] no interrupt\n");
        return false;
    }
    s->loop = enable == 2u;
    if (s->loop) {
        (void)try_loop(44100u, 1u);
        (void)try_loop(48000u, 0u);
    }
    const bool speakers = make_classes() && publish(s->play), microphones = speakers && (kCodecAllowed || s->loop) && publish(s->record);
    klog("[ASTRO-SOUND] %s, %s; codec %s\n", speakers ? "speakers offered to macOS" : "macOS does not take the speakers",
         microphones ? "microphones too" : "no microphones", kCodecAllowed ? "on" : "off: this driver may not write to the power chip, so nothing is heard");
    return speakers;
}

} // namespace astro
