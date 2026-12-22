// Satellite passes, pointing, Doppler and signal strength for the satellites worth receiving.
#pragma once
#include "libs/predict/predict.h"
#include <memory>
#include <string>
#include <vector>

namespace orbits
{
    struct Channel
    {
        double mhz;
        const char *band, *service, *modulation, *bandwidth, *polarization, *notes;
        double dbm; // transmitted power, NAN when nobody published it
        const char *source;
    };
    struct Spec
    {
        int norad;
        const char *name, *category, *badge, *summary;
        std::vector<Channel> channels;
        const char *line1, *line2; // an orbit to start with, until fresh ones arrive
    };
    const std::vector<Spec> &catalog();

    struct Station
    {
        std::string name;
        double lat = 0, lon = 0, alt = 0; // degrees, metres
        bool known() const { return lat || lon; }
    };
    struct State
    {
        double lat, lon, alt, speed, az, el, range, rate; // degrees, km, km/s; rate > 0 moves away
        bool sunlit;
    };
    class Orbit
    {
        std::shared_ptr<predict_orbital_elements_t> e;

    public:
        double epoch = 0; // unix time
        Orbit() {}
        Orbit(const std::string &line1, const std::string &line2);
        State at(double t, const Station &s) const;
    };

    struct Point
    {
        double t, lat, lon, az, el, rate;
    };
    std::vector<Point> track(const Orbit &o, const Station &s, double from, double to, double step);
    struct Pass
    {
        double rise, peak, set, rise_az, peak_az, set_az, max_el;
        bool sunlit; // at its peak
        std::vector<Point> sky;
    };
    // Passes that peak at `min_el` degrees or more, including one already under way.
    std::vector<Pass> passes(const Orbit &o, const Station &s, double from, double hours, double min_el);

    double slant_km(double alt_km, double el);
    double path_loss(double km, double mhz);              // dB
    double below_overhead(double alt_km, double el);      // dB weaker than straight overhead, from distance alone
    const char *grade(double below);                      // Strong, Good, Fair or Weak
    inline double shift(double mhz, double rate) { return -mhz * rate / 299792.458; } // Doppler, MHz
}
