// SPDX-License-Identifier: GPL-3.0-or-later
/* Presenter-side semantic frame interpolation for native 120/180/240 fps output
   without AI/optical-flow frame generation. Keeps guest simulation and draw
   submission untouched at 60 Hz (presenter-only, safe for rollback netplay,
   SyncTest and replays).

   Opt-in via RECOMP_D3D_FPS or recomp_d3d_presenter_set_fps():
     unset / 60      off (1 subframe per guest tick); set_fps(0) reverts to RECOMP_D3D_FPS
     120             2 subframes per guest tick (alpha = 0.5, 1.0)
     180             3 subframes per guest tick (alpha = 1/3, 2/3, 1.0)
     240             4 subframes per guest tick (alpha = 0.25, 0.5, 0.75, 1.0)

   Stateless TRS/camera/vertex/shader math lives in d3d_interp_math.h. This
   module owns per-frame draw matching (D3dFrameInterpolator); the VRR tier
   policy is d3d_interp_pacing.h and the packet replay loop shared by the
   threaded and inline presenters is d3d_interp_runner.h. */
#ifndef DOA3_RECOMP_D3D_INTERP_H
#define DOA3_RECOMP_D3D_INTERP_H

#include "d3d_interp_math.h"
#include "d3d_presenter_capture.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// 240 fps: the most sub-frames presented per 60 Hz guest tick.
constexpr uint32_t kRecompInterpMaxSubframes = 4u;

struct RecompInterpSettings {
    uint32_t target_fps = 60u;
    uint32_t subframes = 1u;
};

RecompInterpSettings recomp_interp_parse_fps(const char *value);
// Active runtime interpolation setting: recomp_d3d_presenter_set_fps if set, else RECOMP_D3D_FPS.
RecompInterpSettings recomp_interp_current();
// Publishes the latest measured display FPS for recomp_d3d_presenter_output_fps().
void recomp_interp_publish_output_fps(uint32_t fps);

/* Holds the previous 60 Hz frame's 3D draw transforms, cameras, programmable
   vertex shader constants, CPU-deformed vertex snapshots and 2D UI sprites,
   matches them against the current packet once per tick, and materializes
   interpolated draw commands for each sub-frame alpha in (0, 1). */
class D3dFrameInterpolator {
public:
    /* Caps per-key candidate chains so particle floods stay O(1): a key that
       held more draws the frame before matches none and takes its viewport's
       fallback camera. */
    static constexpr uint32_t kMaxBucketMatch = 32u;

    D3dFrameInterpolator() = default;

    void reset();
    bool hasPrevious() const { return has_previous_; }

    // Classifies curr_packet's draws and matches them against the committed previous frame.
    // Call once per 60 Hz packet; commit() calls it itself when the packet was not prepared.
    void prepare(const D3dCapturePacket &curr_packet);

    // Produces an interpolated copy of curr for command record `entry_index` at alpha in (0, 1),
    // without interp_view and interp_world, which submit never reads.
    // Returns false without touching `out` when the draw should be submitted unchanged.
    // When vertices are interpolated, vertex_bytes in `out` aliases internal scratch storage
    // valid until the next tryInterpolateDraw()/reset() call.
    bool tryInterpolateDraw(size_t entry_index, const RecompD3dPresenterDrawCommand &curr,
        float alpha, RecompD3dPresenterDrawCommand &out);

    // Commits the prepared curr_packet as the new previous frame once its interpolated sub-frames are done.
    void commit(const D3dCapturePacket &curr_packet);

private:
    enum class DrawKind : uint8_t {
        NONE = 0,
        FIXED_3D,
        PROGRAM_3D,
        UI_2D,
    };

    struct ProgramSnapshot {
        // Stores vc[96..119] (24 vec4s) used by NV2A boot vertex programs.
        float c[24][4];
    };

    struct PrevDraw {
        DrawKind kind;
        uint64_t key;
        uint32_t target_data;
        uint32_t fvf;
        uint32_t primitive_type;
        uint32_t first_vertex;
        uint32_t vertex_count;
        uint32_t vertex_stride;
        uint32_t index_count;
        uint32_t blend_weight_count;
        uint32_t program_count;
        bool has_interp_transforms;
        bool dynamic_vb; // true once CPU vertex mutation was seen; carried per-frame, zero unbounded set
        float world[4][16];
        float view[16];
        float projection[16];
        float water_time;
        float centroid[2];
        size_t program_snapshot;
        uint64_t index_hash;
        uint64_t vertex_hash;
        size_t vertex_offset;
        size_t vertex_bytes_len;
        size_t next_same_key;
    };

    struct PrevCamera {
        float view[16];
        float projection[16];
        uint32_t indices;
        bool valid;
    };

    // Per-record classification from prepare(); commit() copies from it.
    struct MatchInfo {
        DrawKind kind = DrawKind::NONE;
        uint64_t key = 0u;                          // draw identity (matching bucket)
        uint64_t camera_key = 0u;                   // 3D only: target + viewport
        float centroid[2] = {0.0f, 0.0f};           // UI only: screen-space centre
        uint64_t index_hash = 0u;
        uint64_t vertex_hash = 0u;
        RecompInterpProgramLayout program_layout{};
        size_t prev_index = SIZE_MAX;               // SIZE_MAX if draw unmatched (camera-only interp)
        const PrevCamera *fallback_camera = nullptr; // resolved once in prepare() from prev_cameras_
        bool interpolate_vertices = false;
        bool mark_dynamic_vb = false;               // propagated into PrevDraw::dynamic_vb on commit()
        uint8_t moved_worlds = 0u;                  // FIXED_3D: bit b has world[b]'s blend in trs_pairs_
        bool world_cut = false;                     // FIXED_3D: a world jumped, so every one stays at curr
        size_t trs_first = 0u;                      // the first of moved_worlds' pairs, in bit order
    };

    struct HashMemo {
        static constexpr size_t kSlots = 512u;
        struct Slot {
            const void *ptr = nullptr;
            size_t len = 0u;
            uint64_t hash = 0u;
            uint32_t gen = 0u;
        };
        std::vector<Slot> slots;
        uint32_t gen = 1u;

        void clear()
        {
            if (slots.empty()) return;
            if (++gen == 0u) {
                for (Slot &slot : slots) slot.gen = 0u;
                gen = 1u;
            }
        }

        uint64_t hash(const void *ptr, size_t len);
    };

    template <typename V>
    struct FlatMap {
        struct Slot {
            uint64_t key = 0u;
            uint32_t gen = 0u;
            V value{};
        };
        std::vector<Slot> slots;
        size_t count = 0u;
        uint32_t gen = 1u;

        static size_t mixIndex(uint64_t key, size_t mask)
        {
            key ^= key >> 33u;
            key *= 0xff51afd7ed558ccdull;
            key ^= key >> 33u;
            return static_cast<size_t>(key) & mask;
        }

        void clear()
        {
            count = 0u;
            if (++gen == 0u) {
                for (Slot &slot : slots) slot.gen = 0u;
                gen = 1u;
            }
        }

        void grow(size_t new_cap)
        {
            std::vector<Slot> next(new_cap);
            const size_t mask = new_cap - 1u;
            for (const Slot &slot : slots) {
                if (slot.gen != gen) continue;
                size_t i = mixIndex(slot.key, mask);
                while (next[i].gen == gen) i = (i + 1u) & mask;
                next[i] = slot;
            }
            slots.swap(next);
        }

        V *find(uint64_t key)
        {
            if (count == 0u || slots.empty()) return nullptr;
            const size_t mask = slots.size() - 1u;
            size_t i = mixIndex(key, mask);
            for (;;) {
                Slot &slot = slots[i];
                if (slot.gen != gen) return nullptr;
                if (slot.key == key) return &slot.value;
                i = (i + 1u) & mask;
            }
        }

        V &operator[](uint64_t key)
        {
            if (slots.empty() || (count + 1u) * 2u > slots.size()) {
                grow(slots.empty() ? 256u : slots.size() * 2u);
            }
            const size_t mask = slots.size() - 1u;
            size_t i = mixIndex(key, mask);
            for (;;) {
                Slot &slot = slots[i];
                if (slot.gen != gen) {
                    slot.key = key;
                    slot.gen = gen;
                    slot.value = V{};
                    ++count;
                    return slot.value;
                }
                if (slot.key == key) return slot.value;
                i = (i + 1u) & mask;
            }
        }
    };

    struct CamCache {
        bool populated = false;
        bool ok = false;
        float alpha = -1.0f;
        float prev_view[16];
        float prev_proj[16];
        float curr_view[16];
        float curr_proj[16];
        float view_interp[16];
        float proj_interp[16];
        float vp_interp[16];
        bool has_curr_vp = false;
        float curr_vp_view[16];
        float curr_vp_proj[16];
        float curr_vp[16];
        bool has_curr_inv = false;
        bool curr_inv_ok = false;
        float inv_curr_vp[16];
        bool has_prev_vp = false;
        float prev_vp_view[16];
        float prev_vp_proj[16];
        float prev_vp[16];
        bool has_prev_inv = false;
        bool prev_inv_ok = false;
        float inv_prev_vp[16];
    };

    // Counted every frame; RECOMP_D3D_INTERP_LOG prints and clears them once per 60 frames.
    struct Telemetry {
        uint32_t frames = 0u;
        uint32_t fixed_total = 0u, fixed_matched = 0u, fixed_cam_cut = 0u, fixed_world_cut = 0u;
        uint32_t fixed_vert_try = 0u, fixed_vert_ok = 0u, fixed_vert_cut = 0u, fixed_no_cam = 0u;
        uint32_t prog_total = 0u, prog_matched = 0u, prog_ok = 0u, prog_cut = 0u;
        uint32_t ui_total = 0u, ui_matched = 0u, ui_moved = 0u, ui_cut = 0u;
        uint32_t ineligible_draws = 0u;
        void tickAndLog();
    };

    struct KeyBucket {
        size_t head = SIZE_MAX;
        size_t tail = SIZE_MAX;
        uint32_t count = 0u;
        size_t first_curr = SIZE_MAX;
        bool contested = false;
    };

    struct MatchCandidate {
        float score;
        uint8_t hash_penalty;
        size_t curr_index;
        size_t prev_index;
    };

    // The last fixed-function world[0] * vp_interp product: transform is a pure function of both.
    struct TransformCache {
        bool valid = false;
        float world[16];
        float vp[16];
        float transform[16];
    };

    // Decomposes the matched fixed-function draw's moved worlds once for all of the tick's sub-frames.
    void prepareWorlds(const RecompD3dPresenterDrawCommand &draw, const PrevDraw &prev, MatchInfo &match);

    // Fills match.kind and its identity; returns false for a draw no interpolation path accepts.
    bool classify(const RecompD3dPresenterDrawCommand &draw, MatchInfo &match);
    static uint64_t drawKey(const RecompD3dPresenterDrawCommand &draw);
    static uint64_t cameraKey(const RecompD3dPresenterDrawCommand &draw);
    static uint64_t uiSpriteKey(const RecompD3dPresenterDrawCommand &draw, uint64_t index_hash);
    static bool uiCentroid(const RecompD3dPresenterDrawCommand &draw, float out[2]);

    bool matchScore(const RecompD3dPresenterDrawCommand &draw, const MatchInfo &match,
        const PrevDraw &cand, bool multi_instance, float &out_score) const;

    bool interpCameraCached(const float prev_view[16], const float prev_proj[16],
        const float curr_view[16], const float curr_proj[16], float alpha,
        float out_view[16], float out_proj[16], float out_vp[16]);
    void cachedCurrVp(const float view[16], const float proj[16], float out_vp[16]);
    bool cachedCurrVpInv(const float view[16], const float proj[16], float out_vp[16], float out_inv[16]);
    bool cachedPrevVpInv(const float view[16], const float proj[16], float out_vp[16], float out_inv[16]);

    bool interpolateUi2d(const MatchInfo &match, const PrevDraw *prev,
        const RecompD3dPresenterDrawCommand &curr, float alpha, RecompD3dPresenterDrawCommand &out);
    bool interpolateProgram3d(const MatchInfo &match, const PrevDraw *prev,
        const float *prev_view, const float *prev_proj,
        const RecompD3dPresenterDrawCommand &curr, float alpha, RecompD3dPresenterDrawCommand &out);
    bool interpolateFixed3d(const MatchInfo &match, const PrevDraw *prev,
        const float *prev_view, const float *prev_proj,
        const RecompD3dPresenterDrawCommand &curr, float alpha, RecompD3dPresenterDrawCommand &out);

    bool has_previous_ = false;
    bool prepared_ = false;
    Telemetry telemetry_{};
    CamCache cam_cache_{};
    TransformCache transform_cache_{};

    std::vector<PrevDraw> prev_draws_;
    std::vector<ProgramSnapshot> prev_programs_;
    std::vector<uint8_t> prev_vertices_;
    FlatMap<KeyBucket> prev_by_key_;
    FlatMap<PrevCamera> prev_cameras_;
    HashMemo hash_memo_{};
    std::vector<uint8_t> prev_used_;
    std::vector<MatchInfo> matches_;
    std::vector<RecompInterpTrsPair> trs_pairs_;  // MatchInfo::moved_worlds
    std::vector<size_t> contested_draws_;
    std::vector<MatchCandidate> match_pairs_;
    std::vector<uint8_t> vertex_scratch_;
};

#endif
