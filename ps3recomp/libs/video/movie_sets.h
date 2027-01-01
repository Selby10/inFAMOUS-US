/* Which picture of a movie is finished? (issue 38)
 *
 * Bink decodes into two sets of planes in turn, and inFAMOUS already draws the set the decoder has just begun to fill. At the console's
 * 30 FPS the decoder is always done before the next draw. At 60 or 120 FPS the first draw comes earlier than that, and the screen shows a
 * picture that is half new and half old.
 *
 * The SPU side reports here when a decode begins and when it is done; the drawing side asks for the newest set that is complete. That set
 * stays untouched until the decoder has finished the other one, so it can be read without a wait. Plain C, nothing of Windows in it. */
#ifndef MOVIE_SETS_H
#define MOVIE_SETS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* mem = start of guest memory, handle = the Bink handle a request or completion carries (its low four bits are flags) */
void movie_decode_begin(const uint8_t* mem, uint32_t handle);
void movie_decode_done(uint32_t handle);
/* off = address of a plane that is being drawn. Returns the address of the same plane in the newest finished set, or off itself when it
 * belongs to no known movie or nothing was finished yet. *pin: 0 at the start of a frame; keeps all planes of the frame in one set. */
#define MOVIE_MAX 8
uint32_t movie_finished_plane(uint32_t off, uint8_t pin[MOVIE_MAX]);
#ifdef __cplusplus
}
#endif
#endif
