#include "core.h"
#include "sine_table.h"
#include <opxy/q31.hpp>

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

inline u32 next_random(Voice& v) {
    u32 x = v.random;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    v.random = x;
    return x;
}
inline i32 noise(Voice& v) { return static_cast<i32>(next_random(v)) >> 16; }  // Q15 white noise
inline u32 amount(i32 control) { return control <= 0 ? 0u : static_cast<u32>(control) >> 16; }  // 0..32767
inline u32 chance(Voice& v) { return next_random(v) >> 17; }  // 0..32767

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
        m.life = tau * 5u;  // about -43 dB: let it ring out fully, then stop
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
    v.swell = 0;
    v.started = 1;
    v.gust = 8192;
    v.gust_target = 16384;
    v.gust_blocks = 0;
    v.wave_phase = 0x80000000u;  // waves start from a trough
    v.wave_step = 0;
    for (u32 i = 0; i < held_slots; ++i) if (shared.owners[i] == owner) shared.owners[i] = 0;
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

    // Elements swell in over about 0.8 s while this voice leads, and fade
    // out over about 1.4 s once a newer note takes over.
    if (leads) { v.swell += 95u; if (v.swell > 65536u) v.swell = 65536u; }
    else v.swell = v.swell > 47u ? v.swell - 47u : 0u;
    const bool weather = v.swell > 0u;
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

    const i32 swell = static_cast<i32>(v.swell >> 1);  // Q15

    // WIND: a new gust target every 0.3..1 s; wilder (wider range) as Wind rises.
    if (!v.gust_blocks) {
        const i32 width = 8192 + static_cast<i32>(wind * 3 >> 2);
        v.gust_target = 16384 - (width >> 1) + static_cast<i32>(chance(v) * static_cast<u32>(width) >> 15);
        v.gust_blocks = 200u + (chance(v) * 500u >> 15);
    } else {
        --v.gust_blocks;
    }
    v.gust += (v.gust_target - v.gust) >> 6;
    const i32 g = v.gust < 0 ? 0 : v.gust > 32767 ? 32767 : v.gust;
    const i32 g2 = g * g >> 15;
    const i32 wind_cut = 100 + (g2 * 1638 >> 15);           // one-pole coefficient, Q15
    const i32 wind_gain = static_cast<i32>(wind) * (6553 + g) >> 15;

    // SURF: a wave roughly every 5..7 s; the crest is ((1 - cos) / 2)^3.
    if (!v.wave_step) v.wave_step = 13500u + (chance(v) * 6000u >> 15);  // one wave every 5..7 s
    const i32 c = (32768 - sine(v.wave_phase + 0x40000000u)) >> 1;  // (1 - cos)/2, Q15
    const i32 crest = (c * c >> 15) * c >> 15;
    const i32 surf_cut = 330 + (crest * 4915 >> 15);
    const i32 surf_gain = static_cast<i32>(surf) * (4915 + crest) >> 15;
    v.fizz += (crest - v.fizz) >> 7;  // the fizzing retreat trails the crest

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
        for (unsigned i = 0; i < frames; ++i) noise_block[i] = noise(v);

    // Each element runs over the whole block in its own loop, and only when turned up.
    if (wind) {
        i32 lp1 = v.wind_lp1, lp2 = v.wind_lp2;
        for (unsigned i = 0; i < frames; ++i) {
            lp1 += (noise_block[i] - lp1) * wind_cut >> 15;
            lp2 += (lp1 - lp2) * wind_cut >> 15;
            bed[i] += lp2 * wind_gain >> 13;
        }
        v.wind_lp1 = lp1; v.wind_lp2 = lp2;
    }
    if (rain) {
        const i32 gain = static_cast<i32>(rain) * 3;
        for (unsigned i = 0; i < frames; ++i) {
            const i32 n = noise_block[i];
            v.rain_low += (n - v.rain_low) >> 6;
            v.rain_lp += ((n - v.rain_low) - v.rain_lp) * 9830 >> 15;
            i32 r = v.rain_lp * 4000 >> 15;  // soft hiss
            if (!v.drop_wait) {
                // A drop: random size, bigger ones rarer. Up to ~400 a second.
                const i32 size = static_cast<i32>(chance(v));
                v.drop = (size * size >> 15) * size >> 15;
                v.drop_decay = 26000 + static_cast<i32>(chance(v) * 5000u >> 15);
                const u32 mean = 110u + ((32767u - rain) * 2000u >> 15);
                v.drop_wait = (chance(v) * mean >> 14) + 1u;
                if (v.drop > 20000) { ++rain_taps; if (v.drop > tap_strength) tap_strength = v.drop; }
            } else {
                --v.drop_wait;
            }
            if (v.drop) {
                r += (n * v.drop) >> 16;
                v.drop = v.drop * v.drop_decay >> 15;
            }
            bed[i] += r * gain >> 15;
        }
    }
    if (surf) {
        i32 lp = v.surf_lp, low = v.surf_low;
        const i32 fizz_gain = v.fizz * static_cast<i32>(surf) >> 15;
        for (unsigned i = 0; i < frames; ++i) {
            const i32 n = noise_block[i];
            lp += (n - lp) * surf_cut >> 15;
            low += (n - low) >> 3;
            bed[i] += ((lp * surf_gain >> 14) * 3 >> 2) + ((n - low) * fizz_gain >> 17);
        }
        v.surf_lp = lp; v.surf_low = low;
        v.wave_phase += v.wave_step * frames;
    }
    if (fire) {
        const i32 gain = static_cast<i32>(fire) * 2;
        for (unsigned i = 0; i < frames; ++i) {
            const i32 n = noise_block[i];
            v.fire_low += (n - v.fire_low) >> 8;
            v.fire_lp += (n - v.fire_lp) >> 1;
            i32 f = (v.fire_low * 3) + ((n - v.fire_lp) >> 5);
            if (!v.crack_wait) {
                const i32 size = static_cast<i32>(chance(v));
                v.crack = (size * size >> 15) * (size >> 3) >> 12;  // mostly small, some big
                if (v.crack > 14000) { ++fire_pops; if (v.crack > tap_strength) tap_strength = v.crack; }
                if (v.crack_cluster) { --v.crack_cluster; v.crack_wait = 180u + (chance(v) * 700u >> 15); }
                else {
                    v.crack_cluster = chance(v) < 9830u ? 1u + (chance(v) * 4u >> 15) : 0u;
                    const u32 mean = 1100u + ((32767u - fire) * 8000u >> 15);
                    v.crack_wait = (chance(v) * mean >> 14) + 1u;
                }
            } else {
                --v.crack_wait;
            }
            if (v.crack) {
                f += (n * v.crack) >> 15;
                v.crack = v.crack * 24000 >> 15;
            }
            bed[i] += f * gain >> 15;
        }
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
            ringing[i] += noise_block[i] * v.click >> 17;
            v.click = v.click * 21000 >> 15;
        }
    }

    for (unsigned i = 0; i < frames; ++i) {
        const i32 sum = (bed[i] * swell >> 15) + multiply(ringing[i], chime_level);  // Q15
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
