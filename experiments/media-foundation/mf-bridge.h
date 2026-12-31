#pragma once
#include <stdint.h>
#ifdef _WIN32
#define TD_MF_CALL __cdecl
#ifdef TD_MF_EXPORT
#define TD_MF_API __declspec(dllexport)
#else
#define TD_MF_API __declspec(dllimport)
#endif
#else
#define TD_MF_CALL
#define TD_MF_API
#endif
#ifdef __cplusplus
extern "C" {
#endif
// All calls for a session must be on the same OS thread. Callback pointers
// are borrowed only for the call. Return 0 to accept a frame, nonzero to abort.
// NV12 planes are tightly packed; coded height can differ from visible height.
typedef int (TD_MF_CALL *td_mf_frame_fn)(void* user, const uint8_t* y,
    const uint8_t* uv, uint32_t width, uint32_t height,
    uint32_t visible_width, uint32_t visible_height, int64_t pts_us,
    uint32_t interlaced, uint32_t bottom_first);
TD_MF_API uint32_t TD_MF_CALL td_mf_version(void);
TD_MF_API int32_t TD_MF_CALL td_mf_open(uint32_t width, uint32_t height,
    const uint8_t* csd, uint32_t csd_size, void** session);
TD_MF_API int32_t TD_MF_CALL td_mf_push(void* session, const uint8_t* data,
    uint32_t size, int64_t pts_us, td_mf_frame_fn callback, void* user);
TD_MF_API int32_t TD_MF_CALL td_mf_drain(void* session, td_mf_frame_fn callback, void* user);
TD_MF_API int32_t TD_MF_CALL td_mf_close(void* session);
#ifdef __cplusplus
}
#endif
