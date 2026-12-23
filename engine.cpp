#include "core.h"
#include "sine_table.h"
#include <opxy/math/Q31.hpp>

// Tattva: four elements (wind, rain, surf, fire) whose movement sets off
// chimes tuned to the notes you hold. Controls:
//   0 Gust   1 Rain   2 Surf   3 Fire      levels; each grows wilder as it rises (Gust is the wind)
//   4 Type   chime / bell / glass
//   5 Catch  how readily the elements set off the chimes
//   6 Ring   short ping to long natural decay
//   7 Chimes chime volume
// Fixed point only: the OP-XY build has no 64-bit or floating-point runtime.
namespace tattva {
namespace {
using opxy::i32;
using opxy::u32;
using opxy::q31::multiply;

const u32 rate = 44100;

template <class T> inline u32 next_random(T& v) {
    u32 x = v.random ? v.random : 0x2545f491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    v.random = x;
    return x;
}
template <class T> inline i32 noise(T& v) { return static_cast<i32>(next_random(v)) >> 16; }  // Q15 white noise
inline u32 amount(i32 control) { return control <= 0 ? 0u : static_cast<u32>(control) >> 16; }  // 0..32767
template <class T> inline u32 chance(T& v) { return next_random(v) >> 17; }  // 0..32767

// sin of a phase in turns (u32 = one full turn), 0..1/4 turn only, Q16.
inline u32 quarter(u32 phase) {
    const u32 position = phase >> 12;  // 1/4 turn = 2^30 -> 2^18 steps of 1/256 table entry
    const u32 index = position >> 8, fraction = position & 255u;
    if (index >= 1024u) return 65535u;
    const u32 a = quarter_sine[index], b = quarter_sine[index + 1];
    return a + (((b - a) * fraction) >> 8);
}
// Full-turn sine, Q15 signed.
inline i32 sine(u32 phase) {
    const u32 q = phase >> 30, within = phase & 0x3fffffffu;
    u32 s = q & 1u ? quarter(0x40000000u - within) : quarter(within);
    if (s > 65535u) s = 65535u;
    const i32 value = static_cast<i32>(s >> 1);
    return q & 2u ? -value : value;
}

// --- chimes -----------------------------------------------------------------
// Partials as (ratio Q12, decay in ms at Ring = default, amplitude Q15).
struct Partial { u32 ratio, decay_ms; i32 amplitude; };
// Wind-chime tube (free-free bar): 1, 2.756, 5.404, with the
// fundamental doubled a hair sharp so it beats slowly like real metal.
const Partial tube[chime_modes] = {{4096, 2800, 16384}, {4103, 2600, 12000}, {11289, 1400, 9000}, {22135, 600, 5000}};
// Small bell: hum, prime, tierce, quint, nominal.
const Partial bell[chime_modes] = {{2048, 5000, 7000}, {4096, 6000, 12000}, {4846, 3500, 7500}, {8192, 2000, 8000}};
// Glass: brighter, faster, slightly stretched partials (played an octave up).
const Partial glass[chime_modes] = {{4096, 1800, 16384}, {4102, 1700, 9000}, {9503, 1000, 9000}, {17408, 600, 5000}};

void strike(Voice& v, u32 pitch, u32 type, i32 hardness, i32 ring) {
    const Partial* partials = type == 1 ? bell : type == 2 ? glass : tube;
    if (type == 2) pitch = pitch < 0x80000000u ? pitch << 1 : pitch;
    ++v.next_slot;  // counts strikes
    // The same tube, still ringing? Then this hit adds to its ring instead of
    // starting over: a real chime keeps sounding while it is struck again.
    Chime* c = nullptr;
    for (u32 i = 0; i < chime_slots; ++i)
        if (v.chimes[i].count && v.chimes[i].pitch == pitch && v.chimes[i].type == type) { c = &v.chimes[i]; break; }
    const bool again = c != nullptr;
    if (!c) {
        // A free slot, else the chime with the least ring left.
        u32 slot = 0, least = 0xffffffffu;
        for (u32 i = 0; i < chime_slots; ++i) {
            u32 left = 0;
            for (u32 k = 0; k < v.chimes[i].count; ++k) if (v.chimes[i].modes[k].life > left) left = v.chimes[i].modes[k].life;
            if (left < least) { least = left; slot = i; }
        }
        c = &v.chimes[slot];
        c->pitch = pitch;
        c->type = type;
        c->spread = 4096u - 10u + (chance(v) * 20u >> 15);  // +-4 cents, fixed for this tube
        c->count = 0;
    }
    // RING: 0.15x .. 1.75x of each partial's natural decay.
    const u32 ring_scale = 4915u + (amount(ring) * 52428u >> 15);  // Q15
    Mode fresh[chime_modes];
    u32 used = 0;
    for (u32 k = 0; k < chime_modes; ++k) {
        const Partial& p = partials[k];
        const u32 ratio = p.ratio * c->spread >> 12;                  // Q12
        const u32 ceiling = 1932735283u;                              // 0.45 of a turn: below Nyquist
        if ((pitch >> 12) >= ceiling / ratio) continue;
        const u32 phase = (pitch >> 12) * ratio;                      // turns per sample
        // Decay time in samples, then r = 1 - 1/tau (Q30).
        u32 tau = (p.decay_ms * ring_scale >> 15) * (rate / 1000u);
        if (tau < 200u) tau = 200u;
        const i32 r = static_cast<i32>(0x40000000u - 0x40000000u / tau);
        // cos w = 1 - 2 sin^2(w/2): exact enough at low pitches.
        const u32 s = quarter(phase >> 1);                            // sin(w/2), Q16
        const i32 cosine = static_cast<i32>(0x40000000u - ((s * s) >> 1));  // Q30
        Mode& m = fresh[used++];
        m.id = k;
        m.b1 = multiply(r, cosine) << 1;                              // 2 r cos w, Q29
        m.a2 = multiply(r, r);                                        // r^2, Q29
        // Start the sine: y1 = A sin w, y2 = 0.
        const u32 half_cos = quarter(0x40000000u - (phase >> 1));     // cos(w/2), Q16
        const i32 sin_w = static_cast<i32>((s >> 1) * (half_cos >> 1) >> 13);  // Q16
        // Harder strikes bring out the upper partials.
        i32 amplitude = p.amplitude;
        if (k >= 2) amplitude = static_cast<i32>(static_cast<u32>(amplitude) * (8192u + (static_cast<u32>(hardness) >> 1)) >> 15);
        amplitude = static_cast<i32>(static_cast<u32>(amplitude) * static_cast<u32>(hardness) >> 15);
        m.y1 = amplitude * (sin_w >> 4) >> 3;                         // peak = amplitude << 9
        m.y2 = 0;
        // It rings until it is about 43 dB below the loudest possible strike,
        // then stops: soft hits and quiet upper partials stop sooner, loud
        // ones ring out fully (at most 5 time constants, as before).
        u32 a = static_cast<u32>(amplitude < 0 ? -amplitude : amplitude), halvings = 0;
        while (a > 215u && halvings < 16u) { a >>= 1; ++halvings; }        // log2(amplitude / floor)
        u32 tenths = halvings * 7u;                                       // x ln 2, in tenths of a time constant
        if (tenths > 50u) tenths = 50u;
        m.life = tau * tenths / 10u;
    }
    // A new hit on a ringing tube: the resonators are linear, so the new ring
    // simply adds to what is still sounding (kept within range).
    if (again) {
        for (u32 j = 0; j < used; ++j)
            for (u32 k = 0; k < c->count; ++k)
                if (c->modes[k].id == fresh[j].id) {
                    i32 y1 = fresh[j].y1 + c->modes[k].y1, y2 = c->modes[k].y2;
                    const i32 limit = 1 << 25;
                    while (y1 > limit || y1 < -limit || y2 > limit || y2 < -limit) { y1 >>= 1; y2 >>= 1; }
                    fresh[j].y1 = y1; fresh[j].y2 = y2;
                }
    }
    for (u32 j = 0; j < used; ++j) c->modes[j] = fresh[j];
    c->count = used;
    if (hardness > v.click) v.click = hardness;  // a short burst of noise for the strike itself
}

inline bool has_free_slot(const Voice& v) {
    for (u32 i = 0; i < chime_slots; ++i) if (!v.chimes[i].count) return true;
    return false;
}

// A chime from the held notes, sometimes an octave up.
// The tubes: each held note and its octave, in pitch order. Returns how many.
u32 tubes(const Voice& v, const Shared& shared, u32* out) {
    u32 n = 0;
    for (u32 i = 0; i < held_slots; ++i)
        if (shared.owners[i]) {
            out[n++] = shared.pitches[i];
            if (shared.pitches[i] < 0x40000000u) out[n++] = shared.pitches[i] << 1;
        }
    if (!n) { out[n++] = v.pitch; if (v.pitch < 0x40000000u) out[n++] = v.pitch << 1; }
    for (u32 i = 1; i < n; ++i)  // insertion sort: at most 16
        for (u32 j = i; j > 0 && out[j - 1] > out[j]; --j) { const u32 t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
    return n;
}

// The clapper's next tube: mostly a neighbour of the last one it hit.
u32 next_tube(Voice& v, const Shared& shared) {
    u32 list[2 * held_slots];
    const u32 n = tubes(v, shared, list);
    u32 at = v.run_tube < n ? v.run_tube : (chance(v) * n) >> 15;
    const u32 roll = chance(v);
    if (n > 1) {
        if (roll < 13107u) at = at + 1 < n ? at + 1 : at - 1;        // 40%: the next tube up
        else if (roll < 26214u) at = at > 0 ? at - 1 : at + 1;       // 40%: the next tube down
        else at = (chance(v) * n) >> 15;                            // 20%: a swing across
    }
    v.run_tube = at;
    return list[at];
}

u32 pick_pitch(Voice& v, const Shared& shared) {
    u32 options[held_slots], n = 0;
    for (u32 i = 0; i < held_slots; ++i)
        if (shared.owners[i]) options[n++] = shared.pitches[i];
    u32 pitch = n ? options[(chance(v) * n) >> 15] : v.pitch;
    if (chance(v) < 8192u && pitch < 0x40000000u) pitch <<= 1;
    return pitch;
}

u32 pick_type(Voice&, i32 type_control) {
    const u32 type = amount(type_control) * 3u >> 15;  // chime, bell, glass
    return type > 2u ? 2u : type;
}
}

inline void initialize(Voice& v, Shared&, opxy::u32 owner) {
    v = Voice();
    v.random = 0x9e3779b9u ^ (owner * 0x85ebca6bu);
    if (!v.random) v.random = 1;
}

inline void start(Voice& v, Shared& shared, opxy::u32 owner) {
    v.started = 1;
    bool playing = false;
    for (u32 i = 0; i < held_slots; ++i) {
        if (shared.owners[i] == owner) shared.owners[i] = 0;
        if (shared.owners[i]) playing = true;
    }
    // A note on a silent track brings the weather in; while playing, it carries on.
    if (!playing) {
        Weather& w = shared.weather;
        w.swell = 0;
        if (!w.gust) { w.gust = 8192; w.gust_target = 16384; }
        if (!w.wave_step) w.wave_phase = 0x80000000u;  // waves start from a trough
    }
    for (u32 i = 0; i < held_slots; ++i)
        if (!shared.owners[i]) { shared.owners[i] = owner; shared.pitches[i] = v.pitch; shared.starts[i] = ++shared.serial; break; }
}

inline void destroy(Voice&, Shared& shared, opxy::u32 owner) {
    for (u32 i = 0; i < held_slots; ++i) if (shared.owners[i] == owner) shared.owners[i] = 0;
}

inline void render(Voice& v, Shared& shared, opxy::u32 owner, opxy::Output output,
                   opxy::Parameters parameters, opxy::Pitch pitch) {
    v.pitch = pitch[0];
    u32 lead = 0, newest = 0;
    for (u32 i = 0; i < held_slots; ++i) {
        if (shared.owners[i] == owner) shared.pitches[i] = v.pitch;
        if (shared.owners[i] && (!lead || shared.starts[i] - newest < 0x80000000u)) { lead = shared.owners[i]; newest = shared.starts[i]; }
    }
    // The newest note leads the elements, so a chord does not stack the
    // weather; the voice it takes over from fades its weather out instead of
    // stopping, and the other voices ring chimes handed to them.
    const bool leads = lead == owner || !lead;
    if (!leads && shared.queued && has_free_slot(v)) {
        const StrikeRequest r = shared.queue[--shared.queued];
        strike(v, r.pitch, r.type, r.hardness, parameters[6]);
    }

    // One weather for the track, played by the leading voice: it swells in
    // over about 0.8 s when the track starts and then carries on from note to note.
    Weather& w = shared.weather;
    if (leads) { w.swell += 95u; if (w.swell > 65536u) w.swell = 65536u; }
    const bool weather = leads && w.swell > 0u;
    const u32 wind = weather ? amount(parameters[0]) : 0u, rain = weather ? amount(parameters[1]) : 0u;
    const u32 surf = weather ? amount(parameters[2]) : 0u, fire = weather ? amount(parameters[3]) : 0u;
    const u32 catch_amount = amount(parameters[5]);
    const i32 ring = parameters[6];
    const i32 chime_level = parameters[7] < 0 ? 0 : parameters[7];

    // The first block of a note strikes the note's own chime.
    if (v.started) {
        v.started = 0;
        strike(v, v.pitch, pick_type(v, parameters[4]), 20000, ring);
    }

    const i32 swell = static_cast<i32>(w.swell >> 1);  // Q15

    // WIND: slow gusts that build and fade over a few seconds, with quicker
    // flutter on top; wilder (wider range) as Gust rises. Only advanced while playing.
    if (leads) {
        if (!w.gust_blocks) {
            const i32 width = 12000 + static_cast<i32>(wind * 5 >> 3);
            w.gust_target = 16384 - (width >> 1) + static_cast<i32>(chance(w) * static_cast<u32>(width) >> 15);
            w.gust_blocks = 1000u + (chance(w) * 1800u >> 15);  // 1.5..4 s
        } else {
            --w.gust_blocks;
        }
        if (!w.flutter_blocks) {
            w.flutter_target = static_cast<i32>(chance(w)) - 16384;
            w.flutter_blocks = 60u + (chance(w) * 160u >> 15);  // 90..330 ms
        } else {
            --w.flutter_blocks;
        }
        w.gust += (w.gust_target - w.gust) >> 9;
        w.flutter += (w.flutter_target - w.flutter) >> 5;
    }
    i32 g = w.gust + (w.flutter * (4000 + static_cast<i32>(wind >> 3)) >> 15);
    g = g < 0 ? 0 : g > 32767 ? 32767 : g;
    const i32 g2 = g * g >> 15;

    // SURF: a wave roughly every 5..7 s; the crest is ((1 - cos) / 2)^3.
    if (!w.wave_step) w.wave_step = 13500u + (chance(w) * 6000u >> 15);  // one wave every 5..7 s
    const i32 c = (32768 - sine(w.wave_phase + 0x40000000u)) >> 1;  // (1 - cos)/2, Q15
    const i32 crest = (c * c >> 15) * c >> 15;
    const i32 surf_cut = 330 + (crest * 4915 >> 15);
    const i32 surf_gain = static_cast<i32>(surf) * (4915 + crest) >> 15;
    w.fizz += (crest - w.fizz) >> 7;  // the fizzing retreat trails the crest

    // How strongly the elements are pushing the chimes this block.
    // Strikes per second: wind gusts, wave crests, plus raindrops and pops below.
    u32 push = leads ? (wind * static_cast<u32>(g2) >> 15) * 9u + (surf * static_cast<u32>(crest) >> 15) * 10u : 0u;  // Q15 strikes/s
    v.pending += ((push >> 4) * catch_amount >> 11) / 1032u;  // clapper runs owed (~3 hits each), Q16

    i32 rain_taps = 0, fire_pops = 0, tap_strength = 0;
    const unsigned frames = opxy::block_frames;
    i32 bed[opxy::block_frames], noise_block[opxy::block_frames];
    for (unsigned i = 0; i < frames; ++i) bed[i] = 0;
    const bool elements = wind || rain || surf || fire;
    if (elements || v.click)
    {
        if (weather) for (unsigned i = 0; i < frames; ++i) noise_block[i] = noise(w);
        else for (unsigned i = 0; i < frames; ++i) noise_block[i] = noise(v);
    }

    // Each element runs over the whole block in its own loop, and only when
    // turned up. State lives in locals inside each loop, gains use the
    // one-instruction Q31 multiply and constant gains use shifts, and the darker elements (gust's whoosh, the sea's body) run at
    // half rate with linear interpolation: they carry nothing up there.
    if (wind) {
        // A whoosh whose pitch follows the gust (about 250 to 1800 Hz), and in
        // strong gusts a faint whistle a little higher. State-variable filters
        // at half rate, so their coefficients are doubled.
        const i32 body_f = (250 + (g2 * 1550 >> 15)) * 9334 >> 10;      // 2 sin(pi fc / (fs/2)), Q15
        const i32 whistle_f = (750 + (g * 1700 >> 15)) * 9334 >> 10;
        const i32 body_gain = (static_cast<i32>(wind) * (5000 + g) >> 15) * 23 >> 5;     // level matched to full rate
        const i32 whistle_gain = ((static_cast<i32>(wind) * g2 >> 15) * g2 >> 15) * 23 >> 5;
        const bool whistle = whistle_gain >= 256;  // below about -42 dB it is lost under the whoosh: skip it
        i32 bl = w.body_low, bb = w.body_band, sl = w.whistle_low, sb = w.whistle_band, last = w.wind_last;
        for (unsigned i = 0; i < frames; i += 2) {
            const i32 n = noise_block[i];
            bl += multiply(bb, body_f << 16);
            bb += multiply((n >> 1) - bl - (bb + (bb >> 2) + (bb >> 5)), body_f << 16);   // damping ~1.28
            i32 y = multiply((bb + (bl >> 2)) << 1, body_gain << 16);
            if (whistle) {
                sl += multiply(sb, whistle_f << 16);
                sb += multiply((n >> 4) - sl - ((sb >> 4) + (sb >> 7) + (sb >> 9)), whistle_f << 16);  // ~0.072
                y += multiply(sb, whistle_gain << 16);
            }
            bed[i] += (last + y) >> 1;
            bed[i + 1] += y;
            last = y;
        }
        w.body_low = bl; w.body_band = bb; w.whistle_low = sl; w.whistle_band = sb; w.wind_last = last;
    }
    if (rain) {
        const i32 gain = static_cast<i32>(rain) * 3;
        const u32 mean = 110u + ((32767u - rain) * 2000u >> 15);
        i32 low = w.rain_low, lp = w.rain_lp, drop = w.drop, decay = w.drop_decay;
        u32 wait = w.drop_wait;
        for (unsigned i = 0; i < frames; ++i) {
            const i32 n = noise_block[i];
            low += (n - low) >> 6;
            const i32 d = (n - low) - lp;
            lp += (d >> 2) + (d >> 5) + (d >> 6);  // ~0.3
            i32 r = lp >> 3;  // soft hiss
            if (!wait) {
                // A drop: random size, bigger ones rarer. Up to ~400 a second.
                const i32 size = static_cast<i32>(chance(w));
                drop = (size * size >> 15) * size >> 15;
                decay = 26000 + static_cast<i32>(chance(w) * 5000u >> 15);
                wait = (chance(w) * mean >> 14) + 1u;
                if (drop > 20000) { ++rain_taps; if (drop > tap_strength) tap_strength = drop; }
            } else {
                --wait;
            }
            if (drop) {
                r += multiply(n, drop << 15);
                drop = multiply(drop, decay << 16);
            }
            bed[i] += multiply(r << 2, gain << 14);
        }
        w.rain_low = low; w.rain_lp = lp; w.drop = drop; w.drop_decay = decay; w.drop_wait = wait;
    }
    if (surf) {
        // The sea's body at half rate (cut doubled), with a gentle ~150 Hz
        // high-pass to take out the boom; its fizz at full rate, only while
        // the wave's retreat makes it audible.
        i32 lp = w.surf_lp, low = w.surf_low, last = w.surf_last, hp = w.bed_low;
        const i32 cut = surf_cut << 1;
        const i32 fizz_gain = w.fizz * static_cast<i32>(surf) >> 15;
        const bool fizz = fizz_gain >= 64;
        for (unsigned i = 0; i < frames; i += 2) {
            const i32 n = noise_block[i];
            lp += multiply(n - lp, cut << 16);
            i32 y = multiply(lp << 2, surf_gain << 15) * 5 >> 3;  // level matched to full rate
            const i32 d = (y << 8) - hp;
            hp += (d >> 5) + (d >> 7) + (d >> 8);    // ~150 Hz at half rate
            y -= hp >> 8;
            bed[i] += (last + y) >> 1;
            bed[i + 1] += y;
            last = y;
        }
        if (fizz) {
            for (unsigned i = 0; i < frames; ++i) {
                const i32 n = noise_block[i];
                low += (n - low) >> 3;
                bed[i] += multiply(n - low, fizz_gain << 14);
            }
        }
        w.surf_lp = lp; w.surf_low = low; w.surf_last = last; w.bed_low = hp;
        w.wave_phase += w.wave_step * frames;
    }
    if (fire) {
        // A campfire: tiny sharp crackles in bursts, and now and then a bigger
        // pop. No roar or hiss.
        const i32 gain = static_cast<i32>(fire) * 3 >> 1;
        const u32 mean = 900u + ((32767u - fire) * 9000u >> 15);
        i32 hp = w.fire_lp, crack = w.crack, decay = w.crack_decay;
        u32 wait = w.crack_wait, cluster = w.crack_cluster;
        for (unsigned i = 0; i < frames; ++i) {
            if (!wait) {
                const i32 size = static_cast<i32>(chance(w));
                const bool pop = size > 31000;  // about 1 in 20 is a pop
                crack = pop ? 22000 + (size - 31000) * 6 : 3000 + ((size * size >> 15) * 14000 >> 15);
                decay = pop ? 30500 : 22000 + static_cast<i32>(chance(w) * 5000u >> 15);
                if (pop) { ++fire_pops; if (crack > tap_strength) tap_strength = crack; }
                if (cluster) { --cluster; wait = 120u + (chance(w) * 900u >> 15); }
                else {
                    cluster = chance(w) < 16000u ? 2u + (chance(w) * 6u >> 15) : 0u;
                    wait = (chance(w) * mean >> 14) + 1u;
                }
            } else {
                --wait;
            }
            if (crack) {
                const i32 c = multiply(noise_block[i], crack << 16);
                const i32 d = c - hp;
                hp += (d >> 2) + (d >> 5);  // ~0.28
                bed[i] += multiply((c - hp) << 4, gain << 14);  // sharp, bright click
                crack = multiply(crack, decay << 16);
            }
        }
        w.fire_lp = hp; w.crack = crack; w.crack_decay = decay; w.crack_wait = wait; w.crack_cluster = cluster;
    }

    // Chimes: each partial rings over the whole block in a tight loop.
    i32 ringing[opxy::block_frames];
    for (unsigned i = 0; i < frames; ++i) ringing[i] = 0;
    for (u32 s = 0; s < chime_slots; ++s) {
        Chime& ch = v.chimes[s];
        // Two partials per pass, so the multiplier is never waiting on one chain.
        u32 k = 0;
        for (; k + 1 < ch.count; k += 2) {
            Mode& m = ch.modes[k];
            Mode& n = ch.modes[k + 1];
            i32 y1 = m.y1, y2 = m.y2, z1 = n.y1, z2 = n.y2;
            const i32 b1 = m.b1, a2 = m.a2, c1 = n.b1, c2 = n.a2;
            for (unsigned i = 0; i < frames; ++i) {
                const i32 y = (multiply(b1, y1) - multiply(a2, y2)) << 2;
                const i32 z = (multiply(c1, z1) - multiply(c2, z2)) << 2;
                y2 = y1; y1 = y;
                z2 = z1; z1 = z;
                ringing[i] += (y + z) >> 10;
            }
            m.y1 = y1; m.y2 = y2; n.y1 = z1; n.y2 = z2;
        }
        if (k < ch.count) {
            Mode& m = ch.modes[k];
            i32 y1 = m.y1, y2 = m.y2;
            const i32 b1 = m.b1, a2 = m.a2;
            for (unsigned i = 0; i < frames; ++i) {
                const i32 y = (multiply(b1, y1) - multiply(a2, y2)) << 2;
                y2 = y1;
                y1 = y;
                ringing[i] += y >> 10;
            }
            m.y1 = y1; m.y2 = y2;
        }
        // A partial that has died away swaps with the last one and stops.
        for (u32 k = 0; k < ch.count; ++k) {
            Mode& m = ch.modes[k];
            if (m.life > frames) m.life -= frames;
            else { m = ch.modes[--ch.count]; --k; }
        }
    }
    if (v.click) {
        for (unsigned i = 0; i < frames && v.click; ++i) {
            ringing[i] += multiply(noise_block[i], v.click << 14);
            v.click = multiply(v.click, 21000 << 16);
        }
    }

    const bool full_swell = swell >= 32767;  // the weather is fully in: skip its fade
    for (unsigned i = 0; i < frames; ++i) {
        const i32 sum = (full_swell ? bed[i] : multiply(bed[i], swell << 16)) + multiply(ringing[i], chime_level);  // Q15
        i32 out = (sum << 14) + (sum << 13);  // x1.5 of half scale
        const i32 cap = 0x3cccccc0;  // 0.95 of full scale after << 1
        if (out > cap) out = cap; else if (out < -cap) out = -cap;
        output[i] = out << 1;
    }

    // Raindrops tap and fire pops clink, more readily with CATCH.
    // About 1 in 20 big drops and 1 in 5 big pops at full CATCH (leading voice only).
    if (!leads) { rain_taps = 0; fire_pops = 0; }
    v.taps += static_cast<u32>(rain_taps) * (catch_amount / 10u);
    v.taps += static_cast<u32>(fire_pops) * (catch_amount * 2u / 5u);
    // Requests no other voice took (a single note, or every voice busy) come back.
    if (leads && shared.queued && has_free_slot(v)) {
        const StrikeRequest r = shared.queue[--shared.queued];
        strike(v, r.pitch, r.type, r.hardness, ring);
    }
    const u32 type_now = pick_type(v, parameters[4]);
    // A gust (or a wave) swings the clapper into a short, uneven run of hits on
    // neighbouring tubes, strongest first.
    if (v.pending >= 65536u && !v.run_left) {
        v.pending -= 65536u;
        const u32 strength = push > 98304u ? 3u : push > 32768u ? 2u : 1u;
        v.run_left = 1u + strength + (chance(v) * (strength + 1u) >> 15);  // 2..7 hits
        v.run_wait = 0;
        v.run_hard = 15000 + static_cast<i32>(strength) * 5000 + static_cast<i32>(chance(v) >> 3);
        v.run_tube = 0xffffffffu;
    }
    if (v.pending > 3u * 65536u) v.pending = 3u * 65536u;  // never a pile-up
    u32 hits = 0;
    i32 hardness[2];
    u32 pitches[2], types[2];
    if (v.run_left) {
        if (!v.run_wait) {
            --v.run_left;
            i32 h = v.run_hard * (19661 + static_cast<i32>(chance(v) * 13106u >> 15)) >> 15;  // 0.6..1.0
            if (h > 32767) h = 32767;
            hardness[hits] = h; pitches[hits] = next_tube(v, shared); types[hits] = pick_type(v, parameters[4]); ++hits;
            v.run_hard = v.run_hard * 26000 >> 15;            // later hits are softer
            v.run_wait = 3u + (chance(v) * 12u >> 15);        // 70..300 ms apart
        } else {
            --v.run_wait;
        }
    }
    if (v.taps >= 65536u) {
        v.taps -= 65536u;
        if (v.taps > 2u * 65536u) v.taps = 0;
        i32 h = (tap_strength > 12000 ? tap_strength : 12000) - 3000 + static_cast<i32>(chance(v) >> 3);
        if (h > 32767) h = 32767;
        hardness[hits] = h; pitches[hits] = pick_pitch(v, shared); types[hits] = type_now; ++hits;
    }
    for (u32 i = 0; i < hits; ++i) {
        // Ring it here if a slot is free or the tube is already ringing here,
        // else hand it to another voice, else replace this voice's quietest chime.
        bool here = has_free_slot(v);
        for (u32 s = 0; s < chime_slots && !here; ++s)
            here = v.chimes[s].count && v.chimes[s].pitch == (types[i] == 2u && pitches[i] < 0x80000000u ? pitches[i] << 1 : pitches[i]);
        if (!here && shared.queued < queue_slots) {
            StrikeRequest& r = shared.queue[shared.queued++];
            r.pitch = pitches[i]; r.type = types[i]; r.hardness = hardness[i];
        } else {
            strike(v, pitches[i], types[i], hardness[i], ring);
        }
    }
}
}
