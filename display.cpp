#include "display.h"

// Tattva's screen: a night shore drawn in hairlines. Wind chimes hang from a
// branch and swing with the wind, lighting up when struck and fading as they
// ring. Rain falls past a crescent moon, the sea swells with Surf and a small
// campfire burns with Fire, sending up embers. Weather shows while notes
// sound. The screen runs apart from the audio, so its strikes follow the same
// controls and notes rather than the exact audible ones.
namespace tattva {
namespace {
using namespace opxy::draw;
using opxy::i32;
using opxy::u32;

// Palette: 1..7 chime glow (outline to lit), 8..13 greys, 15 the bar.
const u32 glow_first = 1, glow_steps = 7, grey = 8;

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
inline i32 wrap(i32 v, i32 period) { v %= period; return v < 0 ? v + period : v; }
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
    s.sea = 0;
    for (u32 i = 0; i < display_flames; ++i) s.flame[i] = s.flame_target[i] = 0;
    s.flame_time = 0;
    s.ember_wait = 0;
    for (u32 i = 0; i < display_crests; ++i) s.crest_age[i] = -1, s.crest_x[i] = 0;
    s.last_crest = 0;
    for (u32 i = 0; i < display_drops; ++i) s.drops[i].x = s.drops[i].y = -1;
    for (u32 i = 0; i < display_embers; ++i) s.embers[i].life = 0;
}

inline void display(DisplayState& s, const opxy::SynthScreenInput& input, Frame& frame) {
    // Header: levels as amounts, the chime type by name.
    const char* const titles[8] = {"Gust", "Rain", "Surf", "Fire", "Type", "Catch", "Ring", "Chimes"};
    char values[8][header_capacity];
    for (u32 i = 0; i < 8; ++i) header_amount(values[i], header_capacity, input.slots()[i]);
    {
        static const char* const types[3] = {"chime", "bell", "glass"};
        u32 t = (input.slots()[4] <= 0 ? 0u : static_cast<u32>(input.slots()[4]) >> 16) * 3u >> 15;
        copy(values[4], header_capacity, types[t > 2u ? 2u : t]);
    }
    page_header(s.header, input, frame, titles, values, node_header);

    const i32 dt = clamp(input.elapsed(), 0, 102);  // Q10 seconds, at most 0.1 s per frame
    const bool calm = input.reducedMotion() != 0;
    const i32 wind = level(input.slots()[0]), rain = level(input.slots()[1]);
    const i32 surf = level(input.slots()[2]), fire = level(input.slots()[3]);
    const i32 catch_ = level(input.slots()[5]), ring = level(input.slots()[6]);

    // Weather is shown while notes sound: in over 0.8 s, out over ~1.5 s.
    const bool held = input.heldNotes().valueOr(opxy::draw::notes_unavailable) > 0 && input.heldNotes().valueOr(opxy::draw::notes_unavailable) <= 128;
    s.activity = clamp(s.activity + (held ? dt * 1280 >> 10 : -(dt * 680 >> 10)), 0, 1024);
    const i32 a = s.activity;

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
    s.wave = (s.wave + static_cast<u32>(dt * (500 + (surf >> 1)) >> 10)) % 3600u;  // a swell every 7 s, every 3.5 s at full Surf
    const i32 crest = (unit - sine(static_cast<i32>(s.wave) + 900)) >> 1;  // 0..1024

    // Strikes: a new note always rings; the elements ring more with CATCH.
    if (input.noteSerial() != s.note_serial) {
        s.note_serial = input.noteSerial();
        s.flash[(roll(s) >> 8) % display_chimes] = 1024;
    }
    if (a > 0) {
        const i32 drive = (blow * blow >> 10) * 9 + (surf * (crest * crest >> 10) >> 10) * 10 + rain + fire * 2;
        const i32 chance = (drive * catch_ >> 10) * dt >> 10 >> 2;
        if (static_cast<i32>((roll(s) >> 8) & 1023u) < chance * a >> 10)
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
    // frame rate. Longer (lower) tubes swing more slowly.
    s.step_time += dt * 256;
    u32 steps = static_cast<u32>(s.step_time >> 10);
    s.step_time -= static_cast<i32>(steps) << 10;
    if (steps > 40u) steps = 40u;
    static const i32 stiffness[display_chimes] = {11, 14, 17, 21, 25, 30};  // omega^2 per s^2
    const i32 breeze = 60 + blow;
    for (u32 n = 0; n < steps; ++n) {
        for (u32 k = 0; k < display_chimes; ++k) {
            const i32 shove = 410 + (s.turbulence[k] * 820 >> 10);
            const i32 force = (breeze * shove >> 10) * 900;
            const i32 accel = force - stiffness[k] * s.angle[k] - (s.speed[k] * 24 >> 4);
            s.speed[k] += accel >> 8;
            s.angle[k] += s.speed[k] >> 8;
        }
    }

    // Crossbar and chimes, hanging from the branch.
    place(frame, node_bar, 0, 0, unit, 15, opxy::draw::Paint::fill_and_stroke);
    const i32 fade_rate = 900 - (ring * 3 >> 2);  // Q10 per second: RING keeps the glow longer
    for (u32 k = 0; k < display_chimes; ++k) {
        s.flash[k] = clamp(s.flash[k] - (fade_rate * dt >> 10), 0, 1024);
        const u32 glow = glow_first + static_cast<u32>(s.flash[k] * (glow_steps - 1) >> 10);
        const i32 tenths = calm ? 0 : clamp(s.angle[k] >> 8, -300, 300);
        place(frame, node_chime + k, (160 + static_cast<i32>(k) * 12) * unit, 78 * unit, unit, glow, opxy::draw::Paint::fill_and_stroke);
        turn(frame, node_chime + k, rotation(tenths < 0 ? tenths + 3600 : tenths));
    }

    // The sea: hardly there when calm. Turning Surf up lifts and brightens
    // two wave lines, and big swells roll in as curling crests that break into foam.
    const i32 sw = surf * a >> 10;
    if (!calm) s.sea += (40 + sw * 3) * dt >> 4;  // Q10 px
    const i32 lift = sw * crest >> 10;             // 0..1024
    place(frame, node_sea, -wrap(s.sea >> 11, 48) * unit, (199 * unit) - (lift * 3), unit,
          sw < 40 ? grey : grey + 1, opxy::draw::Paint::fill_and_stroke);
    if (sw < 40) hide(frame, node_sea + 1);
    else place(frame, node_sea + 1, -wrap(s.sea >> 10, 64) * unit, (190 * unit) - (lift * 10), unit,
               grey + 1 + static_cast<u32>(sw * 3 >> 10), opxy::draw::Paint::fill_and_stroke);
    // A crest starts at the top of each swell, and more often in heavy surf.
    if (sw >= 160 && !calm && crest > 900 && s.last_crest <= 900) {
        for (u32 k = 0; k < display_crests; ++k) {
            if (s.crest_age[k] >= 0) continue;
            i32 x = between(s, 120, 340);
            if (sw > 600 && (roll(s) & 1u)) x = between(s, 20, 120);
            s.crest_x[k] = x; s.crest_age[k] = 0;
            break;
        }
    }
    s.last_crest = crest;
    for (u32 k = 0; k < display_crests; ++k) {
        const u32 curl = node_crest + k * 4;
        if (s.crest_age[k] < 0) { for (u32 j = 0; j < 4; ++j) hide(frame, curl + j); continue; }
        s.crest_age[k] += dt;
        const i32 t = s.crest_age[k];  // Q10 seconds
        if (t > 2300) { s.crest_age[k] = -1; for (u32 j = 0; j < 4; ++j) hide(frame, curl + j); continue; }
        const i32 x = s.crest_x[k] - (t * 22 >> 10);   // rolls in, leftwards
        const i32 base = 190 * unit - lift * 10;
        if (t < 1100) {  // the curl grows, then begins to fall
            const i32 scale = 500 + (t * 700 >> 10) * sw / 1024 + (sw >> 2);
            const u32 tone = grey + 2 + static_cast<u32>(sw >> 9);
            place(frame, curl, x * unit, base, clamp(scale, 128, 2 * unit), tone, opxy::draw::Paint::fill_and_stroke);
            for (u32 j = 1; j < 4; ++j) hide(frame, curl + j);
        } else {         // it breaks: the curl fades, foam spreads and fades
            const i32 u = t - 1100;  // 0..1200
            if (u < 400) place(frame, curl, x * unit, base + (u * 4), unit, grey + 1, opxy::draw::Paint::fill_and_stroke);
            else hide(frame, curl);
            const u32 tone = grey + static_cast<u32>(clamp(3 - (u * 3 / 1200), 0, 3));
            for (i32 j = 0; j < 3; ++j) {
                const i32 fx = x + 4 + (j - 1) * (4 + (u * 14 >> 10));
                const i32 fy = base + (3 + j % 2 * 2) * unit - (u * (j == 1 ? 4 : 2) >> 10) * unit;
                place(frame, curl + 1 + static_cast<u32>(j), fx * unit, fy, unit, tone, opxy::draw::Paint::fill_and_stroke);
            }
        }
    }

    // The campfire: three teardrop flames that flicker and grow with Fire.
    const i32 f = fire * a >> 10;
    s.flame_time -= dt;
    if (s.flame_time <= 0) {
        for (u32 k = 0; k < display_flames; ++k) s.flame_target[k] = between(s, -1024, 1024);
        s.flame_time = between(s, 70, 160);
    }
    for (u32 k = 0; k < display_flames; ++k) s.flame[k] += (s.flame_target[k] - s.flame[k]) * dt >> 6;
    if (f < 24) {
        hide(frame, node_hearth);
        for (u32 k = 0; k < display_flames; ++k) hide(frame, node_flame + k);
    } else {
        place(frame, node_hearth, 0, 0, unit, grey + 2, opxy::draw::Paint::fill_and_stroke);
        static const i32 xs[display_flames] = {392, 404, 416}, size[display_flames] = {640, 1024, 700};
        for (u32 k = 0; k < display_flames; ++k) {
            const i32 flicker = calm ? 1024 : 860 + (s.flame[k] * 220 >> 10);
            const i32 scale = clamp((size[k] * flicker >> 10) * (300 + (f * 724 >> 10)) >> 10, 128, 2 * unit);
            const u32 tone = (k == 1 ? grey + 3 : grey + 2) + static_cast<u32>(f >> 9);
            place(frame, node_flame + k, xs[k] * unit, 180 * unit, scale, tone, opxy::draw::Paint::fill_and_stroke);
        }
    }
    // Smoke: soft wisps rise from the fire, widen, sway, drift downwind and fade.
    s.ember_wait -= dt;
    if (f >= 24 && s.ember_wait <= 0 && !calm) {
        for (u32 i = 0; i < display_embers; ++i) {
            Ember& e = s.embers[i];
            if (e.life > 0) continue;
            e.x = static_cast<opxy::i16>(between(s, 398, 410) * 8);
            e.y = static_cast<opxy::i16>(166 * 8);
            e.life = 1023;
            e.drift = static_cast<opxy::i16>(between(s, 0, 3599));  // sway phase, tenths of a degree
            break;
        }
        s.ember_wait = 640 - (f * 300 >> 10) + between(s, 0, 160);
    }
    for (u32 i = 0; i < display_embers; ++i) {
        Ember& e = s.embers[i];
        if (e.life <= 0) { hide(frame, node_ember + i); continue; }
        const i32 age = 1023 - e.life;  // 0 at the fire .. 1023 gone
        e.drift = static_cast<opxy::i16>((e.drift + (dt * 900 >> 10)) % 3600);
        const i32 sway = sine(e.drift) * (2 + (age >> 7)) >> 10;  // px, wider as it rises
        i32 x = e.x + ((3 + (blow * 40 >> 10)) * 8 * dt >> 10);
        i32 y = e.y - ((16 - (age >> 7)) * 8 * dt >> 10);
        const i32 life = e.life - (dt * 470 >> 10);
        e.x = static_cast<opxy::i16>(clamp(x, -60 * 8, 630 * 8));
        e.y = static_cast<opxy::i16>(clamp(y, -60 * 8, 310 * 8));
        e.life = static_cast<opxy::i16>(life < 0 ? 0 : life);
        if (e.life <= 0 || e.y < 122 * 8) { e.life = 0; hide(frame, node_ember + i); continue; }
        const u32 tone = grey + static_cast<u32>(clamp(e.life * 2 >> 10, 0, 1));  // dim grey, fading
        const i32 scale = 600 + (age * 1100 >> 10);                               // 0.6 .. 1.7
        place(frame, node_ember + i, ((e.x * unit) >> 3) + sway * unit, (e.y * unit) >> 3, scale, tone, opxy::draw::Paint::fill_and_stroke);
        turn(frame, node_ember + i, rotation(wrap((sine(e.drift) * 150 >> 10) + (blow >> 3), 3600)));
    }

    // Rain: hairline streaks, slanted by the wind.
    const u32 drops = static_cast<u32>((rain * a >> 10) * static_cast<i32>(display_drops) >> 10);
    const i32 slant = 60 + (blow * 220 >> 10);  // tenths of a degree, clockwise
    for (u32 i = 0; i < display_drops; ++i) {
        Drop& d = s.drops[i];
        if (i >= drops) { d.y = -1; hide(frame, node_drop + i); continue; }
        if (d.y < 0) { d.x = static_cast<opxy::i16>(between(s, 0, 520) * 8); d.y = static_cast<opxy::i16>(between(s, 44, 196) * 8); }
        i32 x = d.x, y = d.y;
        if (!calm) {
            y += (170 + rain / 8) * 8 * dt >> 10;
            x -= (20 + (blow * 80 >> 10)) * 8 * dt >> 10;
        }
        if (y > 200 * 8) { y = between(s, 40, 48) * 8; x = between(s, 0, 540) * 8; }
        d.x = static_cast<opxy::i16>(clamp(x, -60 * 8, 630 * 8));
        d.y = static_cast<opxy::i16>(y);
        place(frame, node_drop + i, (d.x * unit) >> 3, (d.y * unit) >> 3, unit, grey + static_cast<u32>(rain >> 9), opxy::draw::Paint::fill_and_stroke);
        turn(frame, node_drop + i, rotation(slant));
    }
}
}
