/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-core - m64p_vr.h                                          *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2026 iChris4                                            *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/* Virtual reality (OpenXR) functions exported by the core to video plugins.
 *
 * The core owns the OpenXR instance, session, swapchains and frame loop. A video
 * plugin looks these functions up by name from the core library handle, the same
 * way it finds the VidExt_* functions. Missing symbols (an older core, or an MSVC
 * build) mean "no VR"; so does VR_IsEnabled() returning 0.
 *
 * All calls except VR_IsEnabled, VR_GetState and VR_Recenter must be made on the
 * thread that owns the plugin's graphics context, with that context current.
 *
 * Typical use by an OpenGL plugin:
 *   - after its window and context exist: if (VR_IsEnabled()) VR_Init(M64VR_GFX_OPENGL, NULL, &info)
 *   - at the first display list of each game frame: VR_GetFrame(&frame), and render with frame.rig[]
 *   - when presenting: for each eye VR_AcquireImage / draw into the image / VR_ReleaseImage,
 *     then VR_Submit with the views the images were rendered with
 *   - before destroying its context: VR_Shutdown()
 * The core calls xrWaitFrame / xrBeginFrame itself, once per vertical interrupt.
 */

#if !defined(M64P_VR_H)
#define M64P_VR_H

#include <stdint.h>

#include "m64p_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define M64P_VR_API_VERSION 0x010000

typedef enum {
    M64VR_GFX_OPENGL = 1,
    M64VR_GFX_OPENGL_ES,
    M64VR_GFX_VULKAN
} m64p_vr_gfx_api;

typedef enum {
    M64VR_STATE_DISABLED = 0,   /* not built in, or [VR] Enabled is false */
    M64VR_STATE_UNAVAILABLE,    /* enabled, but no session (no runtime, no headset, or not initialized) */
    M64VR_STATE_IDLE,           /* session exists but is not running (headset asleep, app in the background) */
    M64VR_STATE_RUNNING,        /* frames are submitted but not shown */
    M64VR_STATE_VISIBLE,        /* shown in the headset */
    M64VR_STATE_FOCUSED,        /* shown and receiving input */
    M64VR_STATE_LOST            /* session or instance lost: call VR_Shutdown */
} m64p_vr_state;

/* m64p_vr_frame.flags */
#define M64VR_FRAME_ORIENTATION_VALID 0x1u
#define M64VR_FRAME_POSITION_VALID    0x2u
#define M64VR_FRAME_SHOULD_RENDER     0x4u  /* the runtime will show this frame */
#define M64VR_FRAME_HOME_VALID        0x8u  /* rig[] is relative to a captured home pose */

/* Same memory layout as XrPosef: orientation quaternion, then position in metres. */
typedef struct {
    float qx, qy, qz, qw;
    float px, py, pz;
} m64p_vr_pose;

/* Same memory layout as XrFovf: half angles in radians, left and down are negative. */
typedef struct {
    float left, right, up, down;
} m64p_vr_fov;

typedef struct {
    m64p_vr_pose pose;
    m64p_vr_fov fov;
} m64p_vr_view;

typedef struct {
    uint32_t size;              /* set by the caller to sizeof(m64p_vr_frame) */
    uint32_t flags;             /* M64VR_FRAME_* */
    uint64_t frame_id;          /* increments every time the core locates new views */
    int64_t display_time;       /* predicted display time, runtime clock, nanoseconds */
    int64_t display_period;     /* nanoseconds */
    m64p_vr_view view[2];       /* eye views in the reference space, tracking mode applied: submit these unchanged */
    m64p_vr_view rig[2];        /* the same views relative to the home pose, metres, +X right, +Y up, -Z forward */
    float camera_offset[3];     /* game camera offset in rig space, metres (CameraHeight, CameraForward); 3D scenes only */
    float units_per_meter;      /* game units per metre */
    float screen_distance;      /* virtual screen centre in rig space is (0, 0, -screen_distance) */
    float screen_height;        /* virtual screen height in metres; its width is height * aspect */
} m64p_vr_frame;

typedef struct {
    uint32_t size;              /* set by the caller to sizeof(m64p_vr_swapchain_info) */
    uint32_t width, height;     /* per-eye swapchain image size */
    int64_t format;             /* graphics API format, e.g. GL_SRGB8_ALPHA8 */
    uint32_t is_srgb;           /* 1: store gamma-encoded values verbatim (GL_FRAMEBUFFER_SRGB stays disabled) */
} m64p_vr_swapchain_info;

typedef enum {
    M64VR_LAYER_NONE = 0,       /* submit nothing (black) */
    M64VR_LAYER_PROJECTION,     /* one image per eye, rendered with view[] */
    M64VR_LAYER_QUAD_MONO,      /* eye 0 image on the virtual screen, seen by both eyes */
    M64VR_LAYER_QUAD_STEREO     /* eye 0 image to the left eye, eye 1 image to the right eye, on the virtual screen */
} m64p_vr_layer;

typedef struct {
    int32_t x, y, width, height;
} m64p_vr_rect;

typedef struct {
    uint32_t size;              /* set by the caller to sizeof(m64p_vr_submit) */
    m64p_vr_layer layer;
    uint64_t frame_id;          /* frame_id of the views the images were rendered with */
    m64p_vr_view view[2];       /* PROJECTION: the views the images were rendered with, from m64p_vr_frame.view */
    m64p_vr_rect rect[2];       /* area of each eye's swapchain image that holds the picture */
    float quad_aspect;          /* QUAD_*: width / height of the screen */
} m64p_vr_submit;

typedef int           (*ptr_VR_IsEnabled)(void);
typedef m64p_error    (*ptr_VR_Init)(m64p_vr_gfx_api, const void *, m64p_vr_swapchain_info *);
typedef m64p_error    (*ptr_VR_Shutdown)(void);
typedef m64p_vr_state (*ptr_VR_GetState)(void);
typedef m64p_error    (*ptr_VR_GetFrame)(m64p_vr_frame *);
typedef m64p_error    (*ptr_VR_AcquireImage)(int, uint64_t *);
typedef m64p_error    (*ptr_VR_ReleaseImage)(int);
typedef m64p_error    (*ptr_VR_Submit)(const m64p_vr_submit *);
typedef m64p_error    (*ptr_VR_Recenter)(void);

#if defined(M64P_CORE_PROTOTYPES)
/* 1 when the core was built with VR support and [VR] Enabled is true. Needs no context. */
EXPORT int           CALL VR_IsEnabled(void);
/* Creates the session for the current context. binding: NULL to use the current context
 * (OpenGL on Windows: wglGetCurrentDC / wglGetCurrentContext), otherwise a pointer to an
 * OpenXR graphics binding structure. Fails when no runtime or headset is available. */
EXPORT m64p_error    CALL VR_Init(m64p_vr_gfx_api api, const void *binding, m64p_vr_swapchain_info *info);
/* Ends and destroys the session and its swapchains. The context must still be current. */
EXPORT m64p_error    CALL VR_Shutdown(void);
EXPORT m64p_vr_state CALL VR_GetState(void);
/* Copies the most recently located views. Never blocks. */
EXPORT m64p_error    CALL VR_GetFrame(m64p_vr_frame *frame);
/* Acquires and waits for the next image of eye 0 or 1; returns its GL texture name. */
EXPORT m64p_error    CALL VR_AcquireImage(int eye, uint64_t *image);
/* Flushes the graphics queue and releases the acquired image of an eye. */
EXPORT m64p_error    CALL VR_ReleaseImage(int eye);
/* Ends the current frame with these layers, and keeps them for repeated frames. */
EXPORT m64p_error    CALL VR_Submit(const m64p_vr_submit *submit);
/* Makes the current head pose the new home. Any thread. */
EXPORT m64p_error    CALL VR_Recenter(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* #define M64P_VR_H */
