#include "orbits.h"
#include <algorithm>
#include <cmath>
#include <ctime>

namespace orbits
{
    static constexpr double RAD = M_PI / 180, EARTH = 6371;

    const std::vector<Spec> &catalog()
    {
        static const std::vector<Spec> all = {
            {59051, "Meteor-M2 4", "Weather Imagery", "WEATHER",
             "Primary active VHF 137.9 MHz LRPT & 1.7 GHz HRPT polar weather imager",
             {
                 {137.900, "VHF", "LRPT Weather Imagery", "OQPSK 72k / 80k", "120 kHz", "RHCP", "V-Dipole or QFH antenna · Decode with SatDump (Meteor M2-x LRPT)", 35.6, "LRPT EIRP 3.2–8.0 dBW (generic LRPT range, Wikipedia), midpoint"},
                 {137.100, "VHF", "LRPT Alternate Channel", "OQPSK 72k / 80k", "120 kHz", "RHCP", "Secondary VHF frequency used during orbital conflict tests", 35.6, "LRPT EIRP 3.2–8.0 dBW (generic LRPT range, Wikipedia), midpoint"},
                 {1700.000, "L-band", "HRPT Full-Res Imagery", "BPSK 665.4 kbps", "3.0 MHz", "RHCP", "L-band dish/helix + 1.7 GHz SAW LNA · RTL-SDR @ 2.4 MSPS", NAN, ""}},
             "1 59051U 24039A   26346.50000000  .00000120  00000-0  72000-4 0  9990",
             "2 59051  98.7020 340.1200 0004500  92.3000 267.8500 14.21550000143803"},
            {57166, "Meteor-M2 3", "Weather Imagery", "WEATHER",
             "Active VHF 137.9 MHz LRPT & L-band HRPT polar meteorological satellite",
             {
                 {137.900, "VHF", "LRPT Weather Imagery", "OQPSK 72k / 80k", "120 kHz", "RHCP", "V-Dipole or QFH antenna · Decode with SatDump (72k / 80k OQPSK)", NAN, ""},
                 {137.100, "VHF", "LRPT Alternate Channel", "OQPSK 72k / 80k", "120 kHz", "RHCP", "Backup VHF LRPT channel when coordinated with M2-4", NAN, ""},
                 {1700.000, "L-band", "HRPT Full-Res Imagery", "BPSK 665.4 kbps", "3.0 MHz", "RHCP", "L-band dish/helix + 1.7 GHz SAW LNA · Decode with SatDump", NAN, ""}},
             "1 57166U 23091A   26346.50000000  .00000115  00000-0  69000-4 0  9992",
             "2 57166  98.5800 215.4000 0005100 110.2000 249.9500 14.23100000179208"},
            {25544, "ISS (Zarya)", "SSTV & Space Imagery", "SSTV / IMG",
             "ARISS 145.800 MHz PD120 SSTV images, 437.800 MHz FM repeater & APRS",
             {
                 {145.800, "VHF", "SSTV (PD120) & Crew Voice", "NFM", "25 kHz", "Circular / Lin", "Very strong signal even on whip/V-dipole · Decode PD120 SSTV via QSSTV", 37.0, "ISS D710 about 5 W (ARRL); AMSAT-UK reports 25 W, so it may be up to 7 dB stronger"},
                 {437.800, "UHF", "Crossband FM Repeater", "NFM", "25 kHz", "Circular / Lin", "Active 24/7 amateur voice repeater downlink (±10 kHz UHF Doppler)", NAN, ""},
                 {145.825, "VHF", "APRS Packet Digipeater", "AFSK 1200 bd", "15 kHz", "Linear", "AX.25 packet bursts · Decode with Direwolf or SDR++", NAN, ""}},
             "1 25544U 98067A   26346.54933051  .00012971  00000-0  23410-3 0  9994",
             "2 25544  51.6309 137.3474 0007188 122.0842 238.0845 15.49851344599409"},
            {27607, "SO-50 (SaudiSat-1C)", "FM & Transponders", "VOICE / XPDR",
             "436.795 MHz FM voice repeater, busiest on weekends",
             {
                 {436.795, "UHF", "FM Voice Repeater", "NFM", "15 kHz", "Linear", "Weak (~250 mW) · Point the V-dipole and twist it for polarization · ±10 kHz Doppler", NAN, ""}},
             "1 27607U 02058C   26353.50497464  .00000316  00000+0  55434-4 0  9999",
             "2 27607  64.5527 275.4674 0064872 227.9554 131.6021 14.83408006291942"},
            {39444, "AO-73 (FUNcube-1)", "Telemetry & Digital", "TELEMETRY",
             "145.935 MHz BPSK telemetry beacon, good for testing your setup",
             {
                 {145.935, "VHF", "Telemetry Beacon", "BPSK 1200 bd (USB)", "3 kHz", "Linear", "Decode with FUNcube Dashboard · Beacon may only be on in eclipse", NAN, ""}},
             "1 39444U 13066AE  26353.65983606  .00003183  00000+0  18829-3 0  9997",
             "2 39444  97.8504 329.5456 0032835 293.3881  66.3896 15.11791388707666"}};
        return all;
    }

    Orbit::Orbit(const std::string &a, const std::string &b) : e(predict_parse_tle(a.c_str(), b.c_str()), [](auto *p) { if (p) predict_destroy_orbital_elements(p); })
    {
        if (!e)
            return;
        tm y{};
        y.tm_year = e->epoch_year < 57 ? e->epoch_year + 100 : e->epoch_year;
        y.tm_mday = 1;
        epoch = timegm(&y) + (e->epoch_day - 1) * 86400;
    }

    State Orbit::at(double t, const Station &s) const
    {
        predict_position p{};
        if (!e || predict_orbit(e.get(), &p, predict_to_julian_double(t)) || p.decayed)
            return {0, 0, 0, 0, 0, -90, 1e6, 0, false};
        predict_observer_t o{};
        o.latitude = s.lat * RAD, o.longitude = s.lon * RAD, o.altitude = s.alt;
        predict_observation v{};
        predict_observe_orbit(&o, &p, &v);
        return {p.latitude / RAD, remainder(p.longitude / RAD, 360), p.altitude, sqrt(p.velocity[0] * p.velocity[0] + p.velocity[1] * p.velocity[1] + p.velocity[2] * p.velocity[2]), v.azimuth / RAD, v.elevation / RAD, v.range, v.range_rate, !p.eclipsed};
    }

    std::vector<Point> track(const Orbit &o, const Station &s, double from, double to, double step)
    {
        std::vector<Point> r;
        for (double t = from; t <= to + 1e-3; t += step)
        {
            State x = o.at(t, s);
            r.push_back({t, x.lat, x.lon, x.az, x.el, x.rate});
        }
        return r;
    }

    std::vector<Pass> passes(const Orbit &o, const Station &s, double from, double hours, double min_el)
    {
        std::vector<Pass> r;
        auto el = [&](double t) { return o.at(t, s).el; };
        double end = from + hours * 3600, t = from;
        State now = o.at(from, s);
        if (now.alt > 20000) // parked in the sky, or close to it
            return r;
        if (now.el > 0) // find where the pass under way began
            t -= 1800;
        double before = el(t), rise = before > 0 ? t : 0, best = before, best_t = t;
        while (t < end)
        {
            double last = t, e = el(t += 30);
            auto crossing = [&](bool up) {
                double a = last, b = t;
                for (int i = 0; i < 16; i++)
                    (el((a + b) / 2) > 0) == up ? b = (a + b) / 2 : a = (a + b) / 2;
                return (a + b) / 2;
            };
            if (!rise && e > 0)
                rise = crossing(true), best = e, best_t = t;
            else if (rise && e > best)
                best = e, best_t = t;
            if (rise && e <= 0)
            {
                double set = crossing(false), a = std::max(best_t - 30, rise), b = std::min(best_t + 30, set);
                for (int i = 0; i < 18; i++)
                {
                    double m = a + (b - a) / 3, n = b - (b - a) / 3;
                    el(m) < el(n) ? a = m : b = n;
                }
                State p = o.at((a + b) / 2, s);
                if (p.el >= min_el && set >= from)
                    r.push_back({rise, (a + b) / 2, set, o.at(rise, s).az, p.az, o.at(set, s).az, p.el, p.sunlit, track(o, s, rise, set, (set - rise) / 48)});
                rise = 0;
            }
        }
        return r;
    }

    double slant_km(double alt, double el)
    {
        double e = std::max(el, 0.) * RAD;
        return sqrt(pow(EARTH + alt, 2) - pow(EARTH * cos(e), 2)) - EARTH * sin(e);
    }
    double path_loss(double km, double mhz) { return 20 * log10(std::max(km, 1.)) + 20 * log10(mhz) + 32.44; }
    double below_overhead(double alt, double el) { return 20 * log10(slant_km(alt, el) / std::max(alt, 1.)); }
    const char *grade(double d) { return d < 3 ? "Strong" : d < 6 ? "Good" : d < 9 ? "Fair" : "Weak"; }
}
