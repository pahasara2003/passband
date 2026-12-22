// Pages that live in their own files, and what they may ask of the radio.
#pragma once
#include "kit.h"
#include "orbits.h"

namespace radio
{
    // Tunes the radio to 1090 MHz and starts it, or puts back what was there before. Returns what went wrong, if anything.
    std::string track_planes(bool on);
    bool tracking_planes();
    bool started();
    double tuned();
    void tune(double hz);
}

namespace station
{
    orbits::Station get();
    void set(const orbits::Station &s); // shared with SatDump's tracking and map overlays
    void moved(const orbits::Station &s); // tells the parts of SatDump that already read the old place
    void open_dialog();
    void dialog(); // call once a frame
}

namespace orbits
{
    void update(); // downloads fresh orbits in the background
    bool updating();
    double updated(); // unix time, 0 for never
}

namespace planes
{
    void draw(ImVec2 p, ImVec2 s);
}

namespace sattrack
{
    void draw(ImVec2 p, ImVec2 s);
}
