// Tattva sound checks, compiled for the host by sdk.py test.
#include "../engine.cpp"
#include <cstdio>

int main() {
    bool ok = true, bounded = true;
    // Every corner of the eight controls, with a three-note chord, stays bounded;
    // with the elements up, or a strike on the key press, it sounds.
    const opxy::u32 notes[3] = {20218478u, 25467765u, 32091198u};  // A3 C4 E4
    for (unsigned corner = 0; corner < 256; ++corner) {
        static tattva::Shared shared;
        shared = tattva::Shared();
        static tattva::Voice voices[3];
        opxy::i32 parameters[8];
        for (unsigned j = 0; j < 8; ++j) parameters[j] = (corner >> j) & 1 ? 0x7fffffff : 0;
        for (unsigned k = 0; k < 3; ++k) { tattva::initialize(voices[k], shared, k + 1); tattva::start(voices[k], shared, k + 1); }
        bool sounding = false;
        for (unsigned block = 0; block < 400; ++block) {
            for (unsigned k = 0; k < 3; ++k) {
                opxy::u32 pitch[opxy::block_frames];
                for (unsigned i = 0; i < opxy::block_frames; ++i) pitch[i] = notes[k];
                opxy::i32 output[opxy::block_frames];
                tattva::render(voices[k], shared, k + 1, output, parameters, pitch);
                for (unsigned i = 0; i < opxy::block_frames; ++i) {
                    sounding = sounding || output[i] != 0;
                    bounded = bounded && output[i] >= -2040109440 && output[i] <= 2040109440;
                }
            }
        }
        const bool expect = (corner & 15u) || (corner & 128u);  // an element up, or chimes audible
        if (expect && !sounding) { std::printf("FAIL silent at corner %u\n", corner); ok = false; }
        for (unsigned k = 0; k < 3; ++k) tattva::destroy(voices[k], shared, k + 1);
    }
    if (!bounded) { std::puts("FAIL above the declared peak"); ok = false; }
    return ok ? 0 : 1;
}
