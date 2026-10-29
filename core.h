#pragma once
#include <opxy/audio.hpp>

namespace tattva {
const opxy::u32 chime_slots = 3;   // chimes ringing at once per voice
const opxy::u32 chime_modes = 4;   // partials per chime
const opxy::u32 held_slots = 8;    // notes the chimes can choose from

// One partial: a two-pole resonator ringing a decaying sine.
struct Mode {
    opxy::i32 y1, y2;  // last two outputs
    opxy::i32 b1, a2;  // 2 r cos(w) and r^2, Q29
    opxy::u32 life;    // output frames until this partial has died away
    opxy::u32 id;      // which partial of the chime this is
};

struct Chime {
    Mode modes[chime_modes];
    opxy::u32 count;   // partials still ringing; 0 means the slot is free
    opxy::u32 pitch;   // the tube it is: a new hit on the same tube adds to its ring
    opxy::u32 type;
    opxy::u32 spread;  // its fixed slight detune, Q12
};

// The weather is one per track: whichever voice leads (the newest note)
// plays it from here, so a new key carries it on instead of restarting it.
struct Weather {
    opxy::u32 random;
    opxy::u32 swell;      // elements level, Q16: fades in when the track starts playing
    // wind: a slow gust swell plus quicker flutter; a body band and a faint whistle
    opxy::i32 gust, gust_target, flutter, flutter_target;
    opxy::u32 gust_blocks, flutter_blocks;
    opxy::i32 body_low, body_band, whistle_low, whistle_band;
    // rain
    opxy::i32 rain_low, rain_lp, drop;
    opxy::u32 drop_wait;
    opxy::i32 drop_decay;
    // surf
    opxy::u32 wave_phase, wave_step;
    opxy::i32 surf_lp, surf_low, fizz;
    // fire
    opxy::i32 fire_low, fire_lp, crack;   // fire_low: flicker level Q15; fire_lp: crackle high-pass
    opxy::i32 fire_b1, fire_b2, flicker_target, crack_decay;
    opxy::u32 flicker_wait;
    // gentle high-pass on all the elements together (state in Q8)
    opxy::i32 bed_low;
    opxy::u32 crack_wait, crack_cluster;
};

struct Voice {
    opxy::u32 random;
    opxy::u32 pitch;      // this note's phase increment
    // chimes
    Chime chimes[chime_slots];
    opxy::u32 next_slot;
    opxy::i32 click;      // the strike's short noise burst
    opxy::u32 pending;    // clapper runs (or single taps) owed by the elements, Q16
    opxy::u32 taps;       // single taps owed by raindrops and fire pops, Q16
    opxy::u32 run_left;   // hits left in the current clapper run
    opxy::u32 run_wait;   // blocks until the run's next hit
    opxy::i32 run_hard;   // the run's starting strength
    opxy::u32 run_tube;   // which held note the clapper is near
    opxy::u32 started;    // 1 until the key-press strike has been played
};

struct StrikeRequest { opxy::u32 pitch, type; opxy::i32 hardness; };
const opxy::u32 queue_slots = 4;

// Shared by the track's voices. The notes held, so a chime can ring any of
// them; one voice (the newest note) plays the elements for all, and
// hands strikes it cannot ring itself to the other voices through the queue.
struct Shared {
    opxy::u32 owners[held_slots];
    opxy::u32 pitches[held_slots];
    opxy::u32 starts[held_slots];  // start order: the newest note leads the elements
    opxy::u32 serial;
    StrikeRequest queue[queue_slots];
    opxy::u32 queued;
    Weather weather;
};
}
