/* The city from guest memory (rsx_rt_city.cpp). RT_CITY=1: log what is loaded. RT_CITY=2: ray traced effects use it. RT_CITY_VIEW=1: also ray trace it and
 * show how it compares with what the game draws (see rsx_rt_geo.cpp). */
#ifndef RSX_RT_CITY_H
#define RSX_RT_CITY_H
#include <stdint.h>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct RtCityPiece { uint32_t nv, ni; const float* verts; const uint16_t* idx; };   /* verts: nv x float3; never freed */
struct RtCityInst { uint32_t piece; float m[12]; uint32_t far_only, mat, uid; float c[3], r; };   /* mat: material; uid: the same for this piece at this
                                                          place for the whole run; c, r: bounds */
/* m: object -> game world, row-major 3x4;
   far_only: a stand-in the game shows only from a distance - used to find the camera, never ray traced */
struct RtCitySnap {
    uint32_t serial = 0;
    std::vector<RtCityInst> inst;                       /* sorted by piece */
    std::unordered_map<uint32_t, uint32_t> first;       /* piece -> first entry in inst */
    struct Ref { uint32_t piece, mat; };
    std::unordered_map<uint32_t, Ref> by_idx;           /* guest address of an index list -> piece, material */
    std::unordered_set<uint32_t> moving;                /* index lists of models with a copy on the move */
};

int rsx_rt_city_view(void);      /* RT_CITY_VIEW=1: compare the city with the picture */
int rsx_rt_city_active(void);    /* that, or RT_CITY=2: the effects trace the city */
std::shared_ptr<const RtCitySnap> rsx_rt_city_snapshot(void);   /* NULL until the first scan */
RtCityPiece rsx_rt_city_piece(uint32_t i);
/* RT_CITY_SNAP=file: one copy of guest memory next to what the game drew at that moment */
struct RtCityDraw { uint32_t ea; float m[12]; };   /* index list, object -> world as drawn */
int rsx_rt_city_snap_wanted(void);
void rsx_rt_city_snap(const float cam[3], const std::vector<RtCityDraw>& draws);
#endif
