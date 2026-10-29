#include "display.h"

// Tattva's screen, in greyscale: chimes hang from a bar and swing with the
// wind, flashing white when struck and fading as they ring, in front of the
// weather of each element turned up (rain streaks, wind drift, surf foam and
// rising sparks). The screen runs apart from the audio, so its strikes follow
// the same controls and notes rather than the exact audible ones.
namespace tattva {
namespace {
using namespace opxy::draw;
using opxy::i32;
using opxy::u32;

enum Kind : opxy::u8 { none = 0, wind_kind, rain_kind, surf_kind, fire_kind };

inline u32 roll(DisplayState& s) {
    u32 x = s.random ? s.random : 0x2545f491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s.random = x;
    return x;
}
inline i32 between(DisplayState& s, i32 low, i32 high) {  // inclusive range
    return low + static_cast<i32>((roll(s) >> 8) % static_cast<u32>(high - low + 1));
}
inline i32 level(i32 q31) { return q31 <= 0 ? 0 : static_cast<i32>(static_cast<u32>(q31) >> 21); }  // 0..1023

void spawn(DisplayState& s, Particle& p, Kind kind, bool anywhere) {
    p.kind = kind;
    p.life = static_cast<opxy::u8>(between(s, 120, 255));
    p.x = static_cast<opxy::i16>(between(s, -20, 480) * 8);
    switch (kind) {
    case wind_kind: p.y = static_cast<opxy::i16>(between(s, 44, 200) * 8); if (!anywhere) p.x = static_cast<opxy::i16>(-30 * 8); break;
    case rain_kind: p.y = static_cast<opxy::i16>((anywhere ? between(s, 44, 200) : between(s, 40, 50)) * 8); break;
    case surf_kind: p.y = static_cast<opxy::i16>(between(s, 194, 206) * 8); break;
    default:        p.y = static_cast<opxy::i16>((anywhere ? between(s, 120, 206) : between(s, 200, 207)) * 8); break;
    }
}
}

inline void display_reset(DisplayState& s) {
    s.header.reset();
    s.random = 0x2545f491u;
    s.gust = s.gust_target = 512;
    s.gust_time = 0;
    s.activity = 0;
    s.note_serial = 0;
    s.wave = 0;
    s.step_time = 0;
    for (u32 i = 0; i < display_chimes; ++i) {
        s.angle[i] = s.speed[i] = 0;
        s.turbulence[i] = s.turbulence_target[i] = 0;
        s.turbulence_time[i] = 0;
        s.flash[i] = 0;
    }
    for (u32 i = 0; i < display_particles; ++i) s.particles[i].kind = none;
}

inline void display(DisplayState& s, const Input& input, Frame& frame) {
    // Header: levels as amounts, the chime type by name.
    const char* const titles[8] = {"Gust", "Rain", "Surf", "Fire", "Type", "Catch", "Ring", "Chimes"};
    char values[8][header_capacity];
    for (u32 i = 0; i < 8; ++i) header_amount(values[i], header_capacity, input.slots[i]);
    {
        static const char* const types[3] = {"chime", "bell", "glass"};
        u32 t = (input.slots[4] <= 0 ? 0u : static_cast<u32>(input.slots[4]) >> 16) * 3u >> 15;
        copy(values[4], header_capacity, types[t > 2u ? 2u : t]);
    }
    page_header(s.header, input, frame, titles, values, node_header);

    const i32 dt = clamp(input.elapsed, 0, 102);  // Q10 seconds, at most 0.1 s per frame
    const bool calm = input.reduced_motion != 0;
    const i32 wind = level(input.slots[0]), rain = level(input.slots[1]);
    const i32 surf = level(input.slots[2]), fire = level(input.slots[3]);
    const i32 catch_ = level(input.slots[5]), ring = level(input.slots[6]);

    // Weather is shown while notes sound: in over 0.8 s, out over ~1.5 s.
    const bool held = input.held_notes > 0 && input.held_notes <= 128;
    s.activity = clamp(s.activity + (held ? dt * 1280 >> 10 : -(dt * 680 >> 10)), 0, 1024);

    // Gusts: a new target every 0.3..1 s, wider as Wind rises.
    s.gust_time -= dt;
    if (s.gust_time <= 0) {
        const i32 width = 256 + (wind * 3 >> 2);
        s.gust_target = 512 - width / 2 + between(s, 0, width);
        s.gust_time = between(s, 300, 1000);
    }
    s.gust += (s.gust_target - s.gust) * dt >> 9;
    const i32 g = clamp(s.gust, 0, 1023);
    const i32 blow = wind * g >> 10;  // 0..1023: how hard it is blowing now
    s.wave = (s.wave + static_cast<u32>(dt * 60 >> 10)) % 3600u;  // one wave every 6 s
    const i32 crest = (unit - sine(static_cast<i32>(s.wave) + 900)) >> 1;  // 0..1024

    // Strikes: a new note always rings; the elements ring more with CATCH.
    if (input.note_serial != s.note_serial) {
        s.note_serial = input.note_serial;
        s.flash[(roll(s) >> 8) % display_chimes] = 1024;
    }
    if (s.activity > 0) {
        // Chance this frame, per 1024: wind gusts, wave crests, rain and fire.
        const i32 drive = (blow * blow >> 10) * 9 + (surf * (crest * crest >> 10) >> 10) * 10 + rain + fire * 2;
        const i32 chance = (drive * catch_ >> 10) * dt >> 10 >> 2;
        if (static_cast<i32>((roll(s) >> 8) & 1023u) < chance * s.activity >> 10)
            s.flash[(roll(s) >> 8) % display_chimes] = 1024;
    }

    // Each chime's own turbulence: a new random push every 0.2..0.7 s, eased in.
    for (u32 k = 0; k < display_chimes; ++k) {
        s.turbulence_time[k] -= dt;
        if (s.turbulence_time[k] <= 0) {
            s.turbulence_target[k] = between(s, -1024, 1024);
            s.turbulence_time[k] = between(s, 200, 700);
        }
        s.turbulence[k] += (s.turbulence_target[k] - s.turbulence[k]) * dt >> 8;
    }

    // Pendulum physics in fixed 1/256 s steps, so the motion is smooth at any
    // frame rate. Longer (lower) tubes swing more slowly. The wind leans them
    // downwind and its turbulence keeps them moving out of step; a calm still
    // leaves a gentle drift.
    s.step_time += dt * 256;  // Q10 seconds -> 1/256 s steps, in Q10
    u32 steps = static_cast<u32>(s.step_time >> 10);
    s.step_time -= static_cast<i32>(steps) << 10;
    if (steps > 40u) steps = 40u;  // after a long pause, do not race to catch up
    static const i32 stiffness[display_chimes] = {11, 14, 17, 21, 25, 30};  // omega^2 per s^2
    const i32 breeze = 60 + blow;  // 0..1023 wind strength felt, with a faint drift when calm
    for (u32 n = 0; n < steps; ++n) {
        for (u32 k = 0; k < display_chimes; ++k) {
            // Push: a downwind lean of 0.4 plus turbulence of up to +-0.8 of the
            // wind, scaled so full Gust swings a tube by up to about 30 degrees.
            const i32 shove = 410 + (s.turbulence[k] * 820 >> 10);                  // Q10
            const i32 force = (breeze * shove >> 10) * 1250;                       // 1/256 tenth-degree per s^2
            const i32 accel = force - stiffness[k] * s.angle[k] - (s.speed[k] * 24 >> 4);
            s.speed[k] += accel >> 8;
            s.angle[k] += s.speed[k] >> 8;
        }
    }

    // Crossbar and chimes. Lower notes hang longer, as real tubes do.
    place(frame, node_bar, 0, 0, unit, 9, fill_and_stroke);
    const i32 fade_rate = 900 - (ring * 3 >> 2);  // Q10 per second: RING keeps the glow longer
    for (u32 k = 0; k < display_chimes; ++k) {
        const i32 x = 165 + static_cast<i32>(k) * 37;
        const i32 scale = unit - static_cast<i32>(k) * 90;
        s.flash[k] = clamp(s.flash[k] - (fade_rate * dt >> 10), 0, 1024);
        const u32 shade = 7u + static_cast<u32>(s.flash[k] * 8 >> 10);  // grey 7 .. white 15
        const i32 tenths = calm ? 0 : clamp(s.angle[k] >> 8, -450, 450);
        place(frame, node_chime + k, x * unit, 52 * unit, scale, shade, fill_and_stroke);
        turn(frame, node_chime + k, rotation(tenths < 0 ? tenths + 3600 : tenths));
    }

    // Weather particles, shared out among the elements turned up.
    const i32 a = s.activity;
    // Wind has no particles of its own: it shows in how hard the chimes swing.
    u32 counts[5] = {0, 0, static_cast<u32>(rain * 40 >> 10),
                     static_cast<u32>(surf * 18 >> 10), static_cast<u32>(fire * 24 >> 10)};
    u32 at = 0;
    for (u32 kind = 1; kind <= 4; ++kind) {
        for (u32 n = 0; n < counts[kind] && at < display_particles; ++n, ++at) {
            Particle& p = s.particles[at];
            if (p.kind != kind) spawn(s, p, static_cast<Kind>(kind), true);
            i32 x = p.x, y = p.y;  // 1/8 px
            i32 angle = 0, size = unit, shade = 4;
            switch (kind) {
            case wind_kind:  // drifting streaks, faster in gusts
                x += (60 + blow * 260 / 1024) * 8 * dt >> 10;
                y += (calm ? 0 : between(s, -1, 1));
                angle = -40; size = unit + (g >> 2); shade = 3 + (g >> 8);
                if (x > 500 * 8) spawn(s, p, wind_kind, false), x = p.x, y = p.y;
                break;
            case rain_kind:  // falling streaks
                y += (180 + rain / 6) * 8 * dt >> 10;
                x -= 30 * 8 * dt >> 10;
                angle = 1050; size = 800 + (rain >> 2); shade = 3 + (rain >> 9);
                if (y > 206 * 8) spawn(s, p, rain_kind, false), x = p.x, y = p.y;
                break;
            case surf_kind:  // foam along the bottom, lifted by each crest
                x += (40 + crest / 16) * 8 * dt >> 10;
                y = (204 - (crest * 14 >> 10) + static_cast<i32>(at % 5)) * 8;
                size = unit + (crest >> 1); shade = 3 + (crest >> 8);
                if (x > 500 * 8) x = -20 * 8;
                break;
            default:  // sparks rising and fading
                y -= (25 + (fire >> 4)) * 8 * dt >> 10;
                x += (calm ? 0 : between(s, -2, 2));
                angle = 900; size = 300 + (fire >> 3);
                p.life = static_cast<opxy::u8>(p.life > 2 ? p.life - 2 : 0);
                shade = 2 + (p.life >> 6);
                if (y < 110 * 8 || !p.life) spawn(s, p, fire_kind, false), x = p.x, y = p.y;
                break;
            }
            p.x = static_cast<opxy::i16>(clamp(x, -60 * 8, 630 * 8));
            p.y = static_cast<opxy::i16>(clamp(y, -60 * 8, 310 * 8));
            const u32 tone = static_cast<u32>(clamp(1 + ((shade - 1) * a >> 10), 1, 15));
            // Weather stays below the header (y = 38) and hides when no notes sound.
            if (a == 0 || p.y < 42 * 8) { hide(frame, node_particle + at); continue; }
            place(frame, node_particle + at, (p.x * unit) >> 3, (p.y * unit) >> 3, clamp(size, 128, 2 * unit), tone, fill_and_stroke);
            if (angle) turn(frame, node_particle + at, rotation(angle));
        }
    }
    for (; at < display_particles; ++at) { s.particles[at].kind = none; hide(frame, node_particle + at); }
}
}
