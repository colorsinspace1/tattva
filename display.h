#pragma once
#include <opxy/ui/PageHeader.hpp>

namespace tattva {
const opxy::u32 display_chimes = 6, display_drops = 48, display_embers = 18, display_flames = 3, display_crests = 2;
// Node layout: 0..7 header bars, 8 crossbar, 9..14 chimes, 15..16 sea lines,
// 17 hearth, 18..20 flames, 21..68 raindrops, 69..76 breaking crests (curl + 3 foam each),
// 77..94 smoke.
const opxy::u32 node_header = 0, node_bar = 8, node_chime = 9, node_sea = 15, node_hearth = 17,
                node_flame = 18, node_drop = 21, node_crest = 69, node_ember = 77;
// Matches resources.display in definition.json: paths, points, nodes, texts, palette.
using Frame = opxy::draw::Frame<0, 0, 95, 16, 16>;

struct Drop { opxy::i16 x, y; };                       // 1/8 pixel; y < 0: not falling yet
struct Ember { opxy::i16 x, y; opxy::i16 life, drift; };  // life 0..1023
struct DisplayState {
    opxy::draw::PageHeader header;
    opxy::u32 random;
    opxy::i32 gust, gust_target, gust_time;  // Q10
    opxy::i32 activity;                       // Q10: weather fades in while notes are held
    opxy::u32 note_serial, wave;              // wave: surf phase, tenths of a degree
    // Each chime is a damped pendulum pushed by the wind: angle in 1/256 of a
    // tenth of a degree, its angular speed per second, and its own turbulence.
    opxy::i32 angle[display_chimes], speed[display_chimes];
    opxy::i32 turbulence[display_chimes], turbulence_target[display_chimes], turbulence_time[display_chimes];
    opxy::i32 step_time;                      // leftover time for the fixed physics steps, Q10
    opxy::i32 flash[display_chimes];          // Q10 brightness of a struck chime
    opxy::i32 sea;                            // sea scroll, Q10 pixels
    opxy::i32 flame[display_flames], flame_target[display_flames], flame_time;  // Q10 flicker
    opxy::i32 crest_x[display_crests], crest_age[display_crests];  // px; Q10 seconds, <0 idle
    opxy::i32 last_crest;
    opxy::i32 ember_wait;                     // Q10 seconds to the next ember
    Drop drops[display_drops];
    Ember embers[display_embers];
};
}
