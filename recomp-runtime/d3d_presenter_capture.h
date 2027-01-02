#ifndef DOAXBV_RECOMP_D3D_PRESENTER_CAPTURE_H
#define DOAXBV_RECOMP_D3D_PRESENTER_CAPTURE_H

#include "d3d_presenter.h"

#include <cstddef>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

class D3dCapturePacket {
public:
    enum Kind : uint32_t { COMMAND, RELEASE, REPORT };
    struct Record { Kind kind; uint32_t base; uint32_t size; };

    D3dCapturePacket() = default;
    D3dCapturePacket(const D3dCapturePacket &) = delete;
    D3dCapturePacket &operator=(const D3dCapturePacket &) = delete;
    // The move empties spans_, so the source's span count must reset with it.
    D3dCapturePacket(D3dCapturePacket &&other) noexcept
        : entries_(std::move(other.entries_)), commands_(std::move(other.commands_)),
          payload_(std::move(other.payload_)), spans_(std::move(other.spans_)),
          span_count_(std::exchange(other.span_count_, 0u)),
          span_generation_(std::exchange(other.span_generation_, 1u)),
          textures_(std::move(other.textures_)), retired_(std::move(other.retired_)),
          texture_bytes_(std::exchange(other.texture_bytes_, 0u)), own_textures_(other.own_textures_),
          sealed_(std::exchange(other.sealed_, false)) {}
    D3dCapturePacket &operator=(D3dCapturePacket &&other) noexcept
    {
        if (this == &other) return *this;
        entries_ = std::move(other.entries_);
        commands_ = std::move(other.commands_);
        payload_ = std::move(other.payload_);
        spans_ = std::move(other.spans_);
        span_count_ = std::exchange(other.span_count_, 0u);
        span_generation_ = std::exchange(other.span_generation_, 1u);
        textures_ = std::move(other.textures_);
        retired_ = std::move(other.retired_);
        texture_bytes_ = std::exchange(other.texture_bytes_, 0u);
        own_textures_ = other.own_textures_;
        sealed_ = std::exchange(other.sealed_, false);
        return *this;
    }

    RecompD3dPresenterError add(const RecompD3dPresenterCommand &command);
    RecompD3dPresenterError addRelease(uint32_t base, uint32_t size);
    RecompD3dPresenterError addReport();
    /* Copies the textures add() otherwise borrows from guest RAM, for a caller
       that replays draws after the guest may have rewritten them. A copy lasts
       across clear() and is shared until the bytes' fingerprint changes, the
       same test the SDL_GPU backend uses to keep its own texture. */
    void ownTextures() { own_textures_ = true; }
    // Freed guest memory: later draws copy it again; draws already added keep their bytes.
    void dropTextures(uint32_t base, uint32_t size);
    void seal();
    size_t count() const;
    const Record &record(size_t index) const;
    const RecompD3dPresenterCommand &command(size_t index) const;
    void clear();
    // Copied commands, records and aligned payload bytes, excluding capacity.
    uint64_t bytes() const;

    struct Size { size_t entries, commands, payload_words, spans; };
    Size size() const;
    // Growing a packet mid-frame copies megabytes on the game thread; reserve ahead instead.
    void reserve(const Size &size);

private:
    // Default-initializes instead of zeroing; Debug builds rebind to proxy types.
    template <typename T>
    struct NoInitAllocator : std::allocator<T> {
        using std::allocator<T>::allocator;
        template <typename U>
        struct rebind { using other = NoInitAllocator<U>; };

        template <typename U>
        void construct(U *pointer)
        {
            ::new (static_cast<void *>(pointer)) U;
        }

        template <typename U, typename... Args>
        void construct(U *pointer, Args &&...args)
        {
            ::new (static_cast<void *>(pointer)) U(std::forward<Args>(args)...);
        }
    };

    struct Entry { Record record; size_t command_index; };
    struct CapturedCommand {
        CapturedCommand() {} // Skip zeroing: add() writes every field it uses.
        alignas(8) RecompD3dPresenterCommand value;
        size_t offsets[7];
    };
    // generation != span_generation_ marks an empty slot.
    struct Span { uint64_t key; size_t size; size_t offset; uint32_t generation; };

    RecompD3dPresenterError addRecord(Kind kind, uint32_t base, uint32_t size);
    // Grows the span table to hold span_count at most half full.
    void reserveSpans(size_t span_count);
    void insertSpan(uint64_t key, size_t size, size_t offset);
    void clearSpans();

    struct Texture { uint32_t address; size_t size; std::vector<uint64_t> words; bool used; };
    using Textures = std::unordered_map<uint64_t, Texture>;
    // Past this, clear() drops the copies its frame did not draw.
    static constexpr size_t kTextureByteLimit = 64u * 1024u * 1024u;
    const void *ownTexture(uint32_t address, const void *bytes, size_t size);

    std::vector<Entry> entries_;
    std::vector<CapturedCommand> commands_;
    // Word storage keeps indices and vertex data aligned after relocation.
    // resize() appends uninitialized words; add() overwrites the used bytes.
    std::vector<uint64_t, NoInitAllocator<uint64_t>> payload_;
    // Open-addressing table keyed by source address, size and sampled bytes;
    // memcmp still confirms each reuse. Slots persist across clear(), so a
    // frame allocates nothing.
    std::vector<Span> spans_;
    size_t span_count_ = 0u;
    uint32_t span_generation_ = 1u;
    Textures textures_;
    std::vector<Textures::node_type> retired_; // dropped copies this frame's draws may still name
    size_t texture_bytes_ = 0u;                // in textures_
    bool own_textures_ = false;
    bool sealed_ = false;
};

/* Copies active slices of a draw command without projection, interp_view and
   interp_world (which no backend submit reads) and without the 5 KiB
   vertex-program arrays when program_count == 0 (d3d_interp.h). */
void recompD3dCopyDrawCommandForSubmit(
    RecompD3dPresenterDrawCommand &out,
    const RecompD3dPresenterDrawCommand &draw);

#endif
