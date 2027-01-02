#ifndef DOAXBV_RECOMP_D3D_PRESENTER_H
#define DOAXBV_RECOMP_D3D_PRESENTER_H

#include <stdbool.h>
#include <stdint.h>

#include "d3d_render_state_model.h"
#include "d3d_texture_model.h"

typedef struct RecompD3dPresenter RecompD3dPresenter;

typedef enum RecompD3dPresenterColorFormat {
    RECOMP_D3D_PRESENTER_COLOR_FORMAT_UNKNOWN,
    /* Xbox linear A8R8G8B8 (0x12) uses BGRA8 host storage. Clear colors
       remain logical RGBA values at the presenter seam. */
    RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
} RecompD3dPresenterColorFormat;

typedef enum RecompD3dPresenterDepthFormat {
    RECOMP_D3D_PRESENTER_DEPTH_FORMAT_UNKNOWN,
    /* Xbox linear D24S8 (0x2e). */
    RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8,
} RecompD3dPresenterDepthFormat;

/* The device's vertex program limit (D3D8 3925 rejects a longer block). */
#define RECOMP_D3D_PROGRAM_TOKENS 136u
/* The guest programs one boot precompile builds. */
#define RECOMP_D3D_BOOT_PROGRAMS 8u

/* One guest vertex program a presenter can build before its first draw: the
   D3D8 adapter copies it out of the executable at device creation. */
typedef struct RecompD3dBootProgram {
    /* The FVF the adapter derives from the program's declaration. */
    uint32_t fvf;
    /* NV2A instructions the block holds. */
    uint32_t count;
    uint32_t tokens[RECOMP_D3D_PROGRAM_TOKENS][4];
} RecompD3dBootProgram;

typedef struct RecompD3dPresenterConfig {
    uint32_t width;
    uint32_t height;
    RecompD3dPresenterColorFormat color_format;
    RecompD3dPresenterDepthFormat depth_format;
    /* Vertex programs whose draw shaders the boot precompile builds. The
       presenter copies them at creation; they stay out of the device state
       that rollback saves every frame. */
    const RecompD3dBootProgram *programs;
    uint32_t program_count;
} RecompD3dPresenterConfig;

typedef enum RecompD3dPresenterCommandType {
    RECOMP_D3D_PRESENTER_COMMAND_CLEAR,
    RECOMP_D3D_PRESENTER_COMMAND_PRESENT,
    RECOMP_D3D_PRESENTER_COMMAND_DRAW,
    RECOMP_D3D_PRESENTER_COMMAND_GAMMA,
    RECOMP_D3D_PRESENTER_COMMAND_SHAPE,
} RecompD3dPresenterCommandType;

/* Resolved by the adapter. Surface wrappers sharing pixel storage have the
   same color descriptor; the backend never reads a guest device object. */
typedef struct RecompD3dPresenterTarget {
    bool offscreen;
    bool no_depth;
    bool custom_depth;
    RecompD3dTextureDesc color;
    /* Otherwise use the default host depth surface (unless no_depth). */
    RecompD3dTextureDesc depth;
} RecompD3dPresenterTarget;

typedef struct RecompD3dPresenterClearCommand {
    bool clear_color;
    bool clear_depth;
    bool clear_stencil;
    uint32_t color;
    float z;
    uint32_t stencil;
    RecompD3dPresenterTarget target;
} RecompD3dPresenterClearCommand;

/* PRESENT fields the interpolation runner (d3d_interp_runner.h) fills on each
   replayed sub-frame; the guest leaves them zero. */
typedef struct RecompD3dPresentPacing {
    /* True on intermediate interpolated sub-frames (alpha < 1): skips
       front-buffer feedback copy and live display reconfigurations. */
    bool intermediate;
    /* True during guest fast-forward (e.g. boot legal-notice skip): skips
       interpolation, VRR pace sleeps, and blocking sync waits. */
    bool unpaced;
    /* Present rate for this sub-frame (0 = 60). Adaptive interpolation steps
       it down (e.g. 180 or 120 under a 240 fps target) so VRR spaces presents evenly. */
    uint32_t pace_fps;
    /* Optional steady_clock target time in nanoseconds for this sub-frame's
       VRR/MAILBOX pace sleep (0 = advance the backend's relative pace_fps grid).
       Adaptive interpolation sets it to anchor sub-frames to the 60 Hz guest
       tick so a heavier first pass does not push the final pass past 16.67 ms. */
    int64_t pace_deadline_ns;
} RecompD3dPresentPacing;

typedef struct RecompD3dPresenterPresentCommand {
    uint32_t effective_flags;
    uint32_t swap_counter;
    RecompD3dPresentPacing pacing;
} RecompD3dPresenterPresentCommand;

/* The screen shape the game renders (widescreen.h), sent when a reboot in
   this process changes it. The window stays; the main targets take the new
   shape and the window fits them with black bars. */
typedef struct RecompD3dPresenterShapeCommand {
    bool widescreen;
    uint32_t aspect_w, aspect_h;
} RecompD3dPresenterShapeCommand;

/* Fixed-function vertex lighting: directional and point lights. DOA3 also
   fills specular and a stage-0 combine of texture and lit diffuse (stage_mode). */
typedef struct RecompD3dDirectionalLighting {
    bool enabled;
    bool normalize;
    bool stage_mode;
    uint32_t count;
    float normal_transforms[4][16];
    float ambient_emissive[4];
    float material_diffuse[4];
    /* Unit vector toward light (directional) or -spot direction (spot); w is cos(theta/2) for spot. */
    float directions[8][4];
    /* Light diffuse rgb; w is cos(phi/2) for spot. */
    float colors[8][4];
    float world_transforms[4][16];
    /* World position xyz; w is 0 for directional, 1 for point, 2 for spot. */
    float positions[8][4];
    /* Constant, linear, quadratic attenuation, and range. */
    float attenuation[8][4];
    /* Light ambient multiplied by material ambient, before attenuation; w is spot falloff. */
    float ambient[8][4];
    /* Light specular times material specular. */
    float specular[8][4];
    /* World vertex-to-viewer direction; w is the power, 0 for no specular. */
    float view[4];
    /* Stage 0 uses: color texture, color diffuse, alpha texture, alpha diffuse.
       Diffuse entries count factors: 2 is DIFFUSE * CURRENT, diffuse squared. */
    float stage[4];
} RecompD3dDirectionalLighting;

/* D3D8 table fog on a fixed-function draw. The factor comes from eye-space
   depth (clip w) per vertex and is interpolated; mode 0 is off. */
typedef struct RecompD3dFog {
    uint32_t mode; /* 0 off, 1 linear, 2 exp, 3 exp2 */
    float start;
    float end;
    float density;
    float color[3];
} RecompD3dFog;

/* Modern water option: the draw is shaded as a water surface over a copy of
   the scene drawn before it (reflections, refraction and depth color). The
   adapter supplies what the shader cannot derive from the vertices;
   positions are in the units the guest draws in. The result is
   premultiplied (blend ONE, INV_SRC_ALPHA). */
/* Creek: a masked mirror (the Forest stream). Film: a sheet draped just above
   the sand, whose vertex alpha is its coverage (the Beach shallows by day).
   Shore: the open sea over the game's own mirrored scene, whose vertex alpha
   rises from the waterline (the Beach at dusk). Street and floor: DOATEC HK's
   wet road and polished floor. The frame adapter draws those as the game does,
   then once more for the reflections alone. */
enum { RECOMP_D3D_WATER_CREEK, RECOMP_D3D_WATER_FILM, RECOMP_D3D_WATER_SHORE,
    RECOMP_D3D_WATER_STREET, RECOMP_D3D_WATER_FLOOR };
typedef struct RecompD3dWater {
    bool enabled;
    uint8_t kind;     /* RECOMP_D3D_WATER_CREEK to _FLOOR */
    float world[16];  /* model to world, row vectors */
    float eye[3];     /* camera position in world space */
    float time;       /* seconds, from the guest frame counter */
    float sun[3];     /* unit vector toward the sun */
    float sky[3];     /* color of the sky the surface mirrors */
    float sun_color[3];
    float flow[2];    /* current on world X/Z, units per second */
} RecompD3dWater;

typedef enum RecompD3dCullMode {
    RECOMP_D3D_CULL_NONE,
    RECOMP_D3D_CULL_CLOCKWISE,
    RECOMP_D3D_CULL_COUNTER_CLOCKWISE,
} RecompD3dCullMode;

/* Guest vertex and index buffer addresses, which with the draw metadata
   identify a draw across frames for presenter interpolation (d3d_interp.h).
   Zero when the draw has no guest source (synthetic tests). */
typedef struct RecompD3dInterpSource {
    uint32_t vertex_address;
    uint32_t index_address;
    uint32_t vertex_set;
} RecompD3dInterpSource;

/* One indexed draw. Buffer contents stay in guest memory: the adapter passes
   host pointers and byte counts it has already bounds-checked, so the
   presenter never decodes guest addresses itself. */
typedef struct RecompD3dPresenterDrawCommand {
    RecompD3dCullMode cull_mode;
    uint32_t primitive_type;
    uint32_t index_count;
    uint32_t triangle_count;
    uint32_t vertex_count;
    /* Index of the vertex at vertex_bytes; indices count from first_vertex
       vertices before it, so backends draw with base vertex -first_vertex. */
    uint32_t first_vertex;
    uint32_t vertex_stride;
    uint32_t fvf;
    /* Bounded API-level vertex program; zero count selects fixed function. */
    uint32_t program_count;
    uint32_t program[136][4];
    float program_constants[192][4];
    bool program_alpha_mask;
    float program_mask_lod_bias;
    RecompD3dDirectionalLighting directional;
    RecompD3dFog fog;
    RecompD3dWater water;
    const void *vertex_bytes;
    const void *index_bytes;
    /* World-view-projection rows, already composed by the adapter. */
    float transform[16];
    /* Guest viewport for transformed draws: X, Y, width, height in target
       pixels, then MinZ, MaxZ. Zero width keeps the whole target. */
    float viewport[6];
    /* The runner's own overlay (overlay.c), already shaped for a widescreen
       picture, so the presenter does not narrow it again. */
    bool host_overlay;
    /* Additional world-view-projection matrices for 1..3 explicit weights. */
    float blend_transforms[3][16];
    uint32_t blend_weight_count;
    bool has_transform;
    /* Depth, stencil, and alpha-test state for this draw, already decoded by
       the render-state model so the presenter never sees a method number. */
    RecompD3dDepthState depth;
    RecompD3dBlendState blend;
    /* Stage 0 selects this ARGB factor for both color and alpha. */
    bool use_texture_factor;
    /* Stage 1 multiplies the sampled result by this factor. */
    bool modulate_texture_factor;
    uint32_t texture_factor;
    /* Measured stage-0 selection or modulation of material alpha. */
    RecompD3dMaterialAlphaMode material_alpha_mode;
    float material_alpha;
    /* ponytail: exact zero illumination; full lighting needs light evaluation. */
    bool zero_diffuse_rgb;
    /* Exact four-source register-combiner filter; uses all four UV sets. */
    bool four_tap_filter;
    /* Stage 0 texture for this draw. `texture_bytes` is a host-readable view
       of guest pixel memory, valid only for the duration of the submit. */
    RecompD3dTextureDesc texture;
    bool has_texture;
    /* Guest D3DTADDRESS U/V for the texture's stage; 0 (unknown) wraps. */
    uint32_t address_u, address_v;
    /* Storage aliases the current guest backbuffer, whose pixels are host-owned. */
    bool texture_is_backbuffer;
    /* GetBackBuffer(-1): the frame Present last showed, not the one in progress. */
    bool texture_is_front_buffer;
    const void *texture_bytes;
    uint32_t texture_byte_count;
    /* Bound P8 palette in guest ARGB32 order, valid during the submit. */
    const void *palette_bytes;
    uint32_t palette_byte_count;
    /* Separate stage-0 alpha mask; stage-1 color uses the second UV set. */
    bool has_alpha_mask;
    RecompD3dTextureDesc alpha_mask;
    const void *alpha_mask_bytes;
    uint32_t alpha_mask_byte_count;
    const void *alpha_mask_palette;
    uint32_t alpha_mask_palette_byte_count;
    /* Fixed-function stage 1 MODULATE alpha over a texgen reflection: the
       forest stream's alpha mask, sampled at mesh UV0. */
    bool stage1_alpha;
    /* Fixed-function texture-alpha reflection blend, followed by diffuse modulation. */
    bool has_reflection;
    bool reflection_normalize;
    bool reflection_mesh_uv;
    /* Stage 0 samples at reflection_transform * the camera-space reflection
       vector instead of UV0; uses the same world-view and normal matrices. */
    bool reflection_texgen;
    RecompD3dTextureDesc reflection_texture;
    const void *reflection_bytes;
    uint32_t reflection_byte_count;
    float reflection_world_view[16];
    float reflection_normal[16];
    float reflection_transform[16];
    float reflection_diffuse[4];
    RecompD3dPresenterTarget target;
    /* Guest vertex and index buffer addresses for presenter interpolation. */
    RecompD3dInterpSource interp_source;
    /* Uncomposed transforms for presenter interpolation (d3d_interp.h):
       projection is PROJECTION, interp_view is VIEW, interp_world[0] is WORLD
       and [1..blend_weight_count] are vertex-blend world matrices. Copied by
       D3dCapturePacket only when has_interp_transforms is set. */
    bool has_interp_transforms;
    float projection[16];
    float interp_view[16];
    float interp_world[4][16];
} RecompD3dPresenterDrawCommand;

typedef struct RecompD3dPresenterCommand {
    RecompD3dPresenterCommandType type;
    union {
        RecompD3dPresenterClearCommand clear;
        RecompD3dPresenterPresentCommand present;
        RecompD3dPresenterDrawCommand draw;
        /* Xbox gamma ramp: separate 256-entry 8-bit red, green, blue planes. */
        uint8_t gamma[3][256];
        RecompD3dPresenterShapeCommand shape;
    } data;
} RecompD3dPresenterCommand;

typedef enum RecompD3dPresenterError {
    RECOMP_D3D_PRESENTER_OK,
    RECOMP_D3D_PRESENTER_INVALID_ARGUMENT,
    RECOMP_D3D_PRESENTER_NOT_INITIALIZED,
    RECOMP_D3D_PRESENTER_ALREADY_INITIALIZED,
    RECOMP_D3D_PRESENTER_OUT_OF_MEMORY,
    RECOMP_D3D_PRESENTER_HOST_FAILURE,
    RECOMP_D3D_PRESENTER_WRONG_THREAD,
    RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND,
    RECOMP_D3D_PRESENTER_COMMAND_LIMIT,
    RECOMP_D3D_PRESENTER_CLOSED,
} RecompD3dPresenterError;

/* Lifecycle calls and submissions occur on one owning thread. Create requires
   a null output handle, and destroy releases all adapter state and nulls the
   handle. The D3D11 build copies each submit and renders it on a worker thread
   at the next PRESENT. A failed draw is counted as a decline, as in the
   synchronous path; other errors surface on a later call or on destroy. */
#ifdef __cplusplus
extern "C" {
#endif

RecompD3dPresenterError recomp_d3d_presenter_create(
    const RecompD3dPresenterConfig *config,
    RecompD3dPresenter **presenter);
RecompD3dPresenterError recomp_d3d_presenter_submit(
    RecompD3dPresenter *presenter,
    const RecompD3dPresenterCommand *command);
/* Exit-only: the D3D11 backend leaves its device to process teardown (AMD's
   driver hung releasing it), so a destroy and re-create leaks one device. */
RecompD3dPresenterError recomp_d3d_presenter_destroy(
    RecompD3dPresenter **presenter);

/* Retire pixels only when their backing allocation is released, not when a
   nonowning surface wrapper is destroyed. Accepts guest RAM aliases. */
RecompD3dPresenterError recomp_d3d_presenter_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t size);

/* Process-wide host pacing toggle. When enabled, presents use
   DXGI_PRESENT_DO_NOT_WAIT instead of vsync so the guest frame loop runs at
   CPU speed. The guest does not depend on wall-clock time (kernel waits are
   already immediate), so this only removes unintended host pacing; it does
   not force guest state. Intended for the full-program runner; the default
   (vsync) remains for windowed tests. */
void recomp_d3d_presenter_set_immediate_present(bool enabled);

/* Asks for the display mode: 0 is a window, 1 borderless over the window's
   monitor, 2 exclusive fullscreen at that monitor's mode; any other value is
   borderless. Callable at any time: a request made before the window exists is
   applied when it is made, and one made while the game runs after the next
   presented frame. Until it is first called, RECOMP_D3D_DISPLAY_MODE or the
   window's own startup rule decides. F11 and Alt+Enter toggle a window with
   the chosen fullscreen kind, which changes nothing here: only the saved
   setting does. */
void recomp_d3d_presenter_set_display_mode(unsigned mode);

/* PC Settings Frame Rate: presenter-side semantic frame interpolation
   (60 = off, 120 = 2x, 180 = 3x, 240 = 4x; 0 restores RECOMP_D3D_FPS).
   Applies at the next presented frame; any thread. */
void recomp_d3d_presenter_set_fps(uint32_t fps);
/* Measured presented display frames per second over the last second, or 0
   before a full second has passed or when interpolation is off. */
uint32_t recomp_d3d_presenter_output_fps(void);

/* Observation only: reports which guest texture formats draws actually
   sampled, and which ones a draw asked for but the presenter could not
   upload. Bind counts alone cannot answer that. */
void recomp_d3d_presenter_report_draw_textures(void);

#ifdef __cplusplus
}
#endif

#endif
