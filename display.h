#pragma once
#include <opxy/page_header.hpp>

namespace tattva {
const opxy::u32 display_chimes = 6;
const opxy::u32 display_particles = 80;
// Node layout: 0..7 header bars, 8 crossbar, 9..14 chimes, 15..94 weather particles.
const opxy::u32 node_header = 0, node_bar = 8, node_chime = 9, node_particle = 15;
// Matches resources.display in definition.json: paths, points, nodes, texts, palette.
using Frame = opxy::draw::Frame<0, 0, 95, 16, 16>;

struct Particle { opxy::i16 x, y; opxy::u8 kind, life; };  // x, y in 1/8 pixel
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
    Particle particles[display_particles];
};
}
