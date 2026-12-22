/* Experimental in-process host for engines built with explicit callbacks.
 * All calls are synchronous, from one game thread, outside DllMain. One session
 * per process. Returns 1 for success and 0 for refusal. No CRT objects cross
 * this boundary. Kept compatible with the old VC6 compiler as well as Win64.
 */
#ifndef MML_ENGINE_H
#define MML_ENGINE_H

#define MML_ENGINE_ABI 1u
#define MML_ENGINE_MISSIONS 1u  /* open, first successful tick, tick, close */
#define MML_ENGINE_PAUSE 2u     /* requires MISSIONS */
#define MML_ENGINE_PRESENT 4u   /* rendered frames only, no mission events */
#define MML_ENGINE_FILES 8u     /* opt in to Game/LS3DF reads through rw_data */
#define MML_ENGINE_DEVICE 16u   /* device, present and reset notifications */
#define MML_ENGINE_RENDER 32u   /* scene rendering, requires DEVICE */
#define MML_ENGINE_LIFETIMES 64u /* final frame and mesh references, requires MISSIONS */

#ifdef MML_ENGINE_IMPLEMENTATION
#define MML_ENGINE_API __declspec(dllexport)
#else
#define MML_ENGINE_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

MML_ENGINE_API int __cdecl mml_engine_start(unsigned abi, unsigned features);
MML_ENGINE_API int __cdecl mml_engine_frame(double seconds);
MML_ENGINE_API int __cdecl mml_engine_open(const char *name_utf8);
MML_ENGINE_API int __cdecl mml_engine_tick(double seconds);
MML_ENGINE_API int __cdecl mml_engine_pause(int paused);
/* Also report direct destruction, before unlinking the frame. The host
 * consumes watches once even if release and destruction both report it. */
MML_ENGINE_API int __cdecl mml_engine_release(void *object);
/* Nonzero replaces this call to C_Vehicle::Engine. Zero runs it normally. */
MML_ENGINE_API int __cdecl mml_engine_vehicle(void *vehicle, float seconds);
MML_ENGINE_API int __cdecl mml_engine_close(void);
MML_ENGINE_API int __cdecl mml_engine_stop(void);

#ifdef __cplusplus
}
#endif
#endif
