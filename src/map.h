// A world map drawn in pixels: street map tiles, or a map from the files that come with SatDump.
#pragma once
#include "kit.h"

class MapView
{
public:
    enum Style
    {
        STREET, // OpenStreetMap, recoloured for a dark screen, kept on disk once seen
        PHOTO   // needs no internet: satellite photos when flat, otherwise land, borders and cities
    } style;
    const bool flat;                       // plain latitude/longitude, so both poles show; otherwise web Mercator
    double lat = 0, lon = 0, zoom = 0;     // centre; at zoom 0 the world is 256 units wide
    double night = 0;                      // draw day and night for this time, 0 for daylight everywhere
    struct
    {
        double lat, lon, radius = 0; // degrees of arc
        ImU32 col;
    } shade; // a tinted circle on the ground

    MapView(Style s, bool flat) : style(s), flat(flat) {}
    // Draws the map, handles dragging and scrolling, and clips to it until end(). True when the map was clicked.
    bool begin(const char *id, ImVec2 pos, ImVec2 size);
    void end();
    ImVec2 at(double lat, double lon) const; // the copy of this place nearest to the centre
    void place(ImVec2 p, double &lat, double &lon) const;
    bool hovered() const { return hover; }
    bool moved = false; // dragged in this frame
    double world() const { return 256 * exp2(zoom); } // width of the world in units
    // A line through places, broken where it leaves one side of the map and returns on the other. dash: units, 0 for solid.
    template <typename P>
    void path(const std::vector<P> &v, ImU32 col, float width, float dash = 0) const
    {
        float walked = 0;
        for (size_t i = 1; i < v.size(); i++)
            segment(at(v[i - 1].lat, v[i - 1].lon), at(v[i].lat, v[i].lon), col, width, dash, walked);
    }
    void label(ImVec2 p, const char *text, ImU32 col); // text beside a point, kept inside the map and off other labels

private:
    ImVec2 pos, size;
    bool hover = false;
    std::vector<ImRect> labels; // drawn in this frame
    float dragged = 0;
    unsigned texture = 0;
    uint64_t drawn = 0;
    double drawn_at = -1e9;
    double row(double lat) const; // 0 at the top of the world, 1 at the bottom
    double lat_of(double row) const;
    double tall() const { return flat ? world() / 2 : world(); }
    void paint(int w, int h, float sx, float sy);
    void segment(ImVec2 a, ImVec2 b, ImU32 col, float width, float dash, float &walked) const;
};

namespace map
{
    void sun(double t, double &lat, double &lon); // where the sun is overhead
    struct Place
    {
        double lat, lon;
    };
    std::vector<Place> circle(double lat, double lon, double degrees); // starts at its northern edge
    bool offline();                               // street tiles are failing to arrive
}
