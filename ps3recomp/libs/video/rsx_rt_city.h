/* The city from guest memory (rsx_rt_city.cpp). RT_CITY=1: log what is loaded. RT_CITY_VIEW=1: also ray trace it and
 * show how it compares with what the game draws (see rsx_rt_geo.cpp). */
#ifndef RSX_RT_CITY_H
#define RSX_RT_CITY_H
#include <stdint.h>
#include <memory>
#include <unordered_map>
#include <vector>

struct RtCityPiece { uint32_t nv, ni; const float* verts; const uint16_t* idx; };   /* verts: nv x float3; never freed */
struct RtCityInst { uint32_t piece; float m[12]; };                                /* object -> game world, row-major 3x4 */
struct RtCitySnap {
    uint32_t serial = 0;
    std::vector<RtCityInst> inst;                       /* sorted by piece */
    std::unordered_map<uint32_t, uint32_t> first;       /* piece -> first entry in inst */
    std::unordered_map<uint32_t, uint32_t> by_idx;      /* guest address of an index list -> piece */
};

int rsx_rt_city_view(void);
std::shared_ptr<const RtCitySnap> rsx_rt_city_snapshot(void);   /* NULL until the first scan */
RtCityPiece rsx_rt_city_piece(uint32_t i);
#endif
