// Aircraft position reports (ADS-B and the other Mode S replies) at 1090 MHz.
#pragma once
#include "common/dsp/path/splitter.h"
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace adsb
{
    constexpr double FREQUENCY = 1090e6, MIN_RATE = 2.4e6;
    constexpr int UNKNOWN = -100000; // altitude and climb

    uint32_t checksum(const uint8_t *m, int bytes); // 0 for an intact broadcast, the address for replies

    struct Fix
    {
        double lat, lon;
        int alt;
    };
    struct Plane
    {
        uint32_t icao = 0;
        std::string flight, category;
        int alt = UNKNOWN, climb = UNKNOWN; // feet, feet per minute
        bool ground = false, located = false;
        bool far = false; // reports places that no radio at the station could hear
        float speed = -1, track = -1; // knots, degrees
        int squawk = -1;              // four octal digits written as decimal
        double lat = 0, lon = 0, seen = 0, located_at = 0;
        int messages = 0;
        float level = -100; // dB
        std::vector<Fix> trail;

        // Position reports alternate between two grids; it takes one of each to know where the plane is.
        struct Half
        {
            double lat, lon, t = -1e9;
        } half[2];
        int strays = 0, new_squawk = -1;
        double alt_at = -1e9, trail_at = -1e9;
    };
    struct Line // of the live decode
    {
        double t;
        uint32_t icao;
        const char *kind;
        std::string flight, text, raw;
    };

    class Tracker
    {
    public:
        std::map<uint32_t, Plane> planes;
        std::deque<Line> lines;
        long messages = 0, total_lines = 0;
        bool has_station = false;
        double lat = 0, lon = 0; // of the station

        // Checks a message, repairs it if it can, and takes in what it says. False: it was noise.
        bool take(uint8_t *m, int bytes, double t, float level = 0);
        void forget(double t); // drops planes not heard for a while

    private:
        void report(Plane &p, const uint8_t *me, double t, const char *&kind, std::string &text);
        bool locate(Plane &p, const uint8_t *me, bool surface, double t);
    };

    class Demod
    {
        double rate, chip;
        std::vector<float> mag, grid;
        long done = 0; // samples dropped from the front of `mag`

    public:
        explicit Demod(double samplerate) : rate(samplerate), chip(samplerate * .5e-6) {}
        // `take` gets the message, its length, its time in seconds since the start, and its level in dB.
        void process(const complex_t *in, int n, const std::function<bool(uint8_t *, int, double, float)> &take);
    };

    double distance_km(double lat1, double lon1, double lat2, double lon2);
    double bearing(double lat1, double lon1, double lat2, double lon2);

    // The running receiver. Hold `mutex()` while reading `tracker()`.
    void start(std::shared_ptr<dsp::SplitterBlock> from, double samplerate);
    void stop();
    bool running();
    std::mutex &mutex();
    Tracker &tracker();
}
