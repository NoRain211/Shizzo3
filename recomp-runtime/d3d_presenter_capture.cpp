#include "d3d_presenter_capture.h"
#include "d3d_env.h"
#include "runtime.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <new>
#include <stdexcept>

namespace {

using Draw = RecompD3dPresenterDrawCommand;
constexpr const void *Draw::*pointer_fields[] = {
    &Draw::vertex_bytes, &Draw::index_bytes, &Draw::texture_bytes,
    &Draw::palette_bytes, &Draw::alpha_mask_bytes,
    &Draw::alpha_mask_palette, &Draw::reflection_bytes,
};
// No readable guest span can exceed the runner's entire RAM region.
constexpr uint64_t max_span_bytes = RECOMP_XBOX_RAM_SIZE;
constexpr size_t null_offset = SIZE_MAX;
constexpr size_t borrowed_offset = SIZE_MAX - 1u;

/* The backend reads swizzled, compressed and P8 texture bytes only on a cache
   miss, keyed by address and shape, so those stay borrowed from guest RAM;
   linear BGRA (0x12) is re-uploaded on every hit and is copied. ownTextures()
   copies the borrowed ones too.
   ponytail: without it, a miss after the guest frees and refills an address within the
   queued ticks reads the newer bytes; copy on first use per key if that shows. */
// One pointer reused for hundreds of small draws made a pointer-only key quadratic.
uint64_t spanKey(const void *source, size_t size)
{
    uint64_t key = (reinterpret_cast<uintptr_t>(source) * 0x9e3779b97f4a7c15ull) ^ size;
    const auto *bytes = static_cast<const unsigned char *>(source);
    for (size_t i = 0u; size != 0u && i < 8u; ++i) {
        uint64_t word = 0u;
        std::memcpy(&word, bytes + (size <= 8u ? 0u : (size - 8u) * i / 7u), size < 8u ? size : 8u);
        key = (key ^ word) * 0x100000001b3ull;
    }
    return key;
}

// spanKey's multiplies only mix upward; fold the high bits into the slot index.
size_t spanSlot(uint64_t key, size_t mask)
{
    return static_cast<size_t>(key ^ (key >> 32)) & mask;
}

bool borrowed(const Draw &draw, size_t field)
{
    const RecompD3dTextureDesc *desc = field == 2u ? &draw.texture
        : field == 4u ? &draw.alpha_mask : field == 6u ? &draw.reflection_texture : nullptr;
    return desc != nullptr && desc->format_byte != 0x12u;
}

void copyDrawSlices(Draw &to, const Draw &from, bool copy_interp)
{
    constexpr size_t prog_head = offsetof(Draw, program);
    constexpr size_t prog_tail = offsetof(Draw, program_alpha_mask);
    constexpr size_t interp_head = offsetof(Draw, projection);
    static_assert(prog_head < prog_tail && prog_tail <= interp_head,
        "RecompD3dPresenterDrawCommand slices must stay ordered");
    static_assert(offsetof(Draw, projection) + sizeof(Draw::projection) == offsetof(Draw, interp_view) &&
        offsetof(Draw, interp_view) + sizeof(Draw::interp_view) == offsetof(Draw, interp_world) &&
        sizeof(Draw) - (offsetof(Draw, interp_world) + sizeof(Draw::interp_world)) < alignof(Draw),
        "interpolation transforms must stay packed at the tail of RecompD3dPresenterDrawCommand");

    const char *src = reinterpret_cast<const char *>(&from);
    char *dst = reinterpret_cast<char *>(&to);
    if (from.program_count != 0u) {
        std::memcpy(dst, src, interp_head);
    } else {
        // Fixed-function draws never read the 5 KiB program arrays.
        std::memcpy(dst, src, prog_head);
        std::memcpy(dst + prog_tail, src + prog_tail, interp_head - prog_tail);
    }
    if (copy_interp && from.has_interp_transforms) {
        std::memcpy(to.projection, from.projection, sizeof to.projection);
        std::memcpy(to.interp_view, from.interp_view, sizeof to.interp_view);
        const uint32_t worlds = (std::min)(from.blend_weight_count, 3u) + 1u;
        std::memcpy(to.interp_world, from.interp_world, worlds * sizeof to.interp_world[0]);
    }
}

void copyCommand(RecompD3dPresenterCommand &to, const RecompD3dPresenterCommand &from)
{
    to.type = from.type;
    switch (from.type) {
    case RECOMP_D3D_PRESENTER_COMMAND_DRAW:
        copyDrawSlices(to.data.draw, from.data.draw, true);
        return;
    case RECOMP_D3D_PRESENTER_COMMAND_CLEAR:
        to.data.clear = from.data.clear;
        return;
    case RECOMP_D3D_PRESENTER_COMMAND_PRESENT:
        to.data.present = from.data.present;
        return;
    case RECOMP_D3D_PRESENTER_COMMAND_GAMMA:
        std::memcpy(to.data.gamma, from.data.gamma, sizeof to.data.gamma);
        return;
    case RECOMP_D3D_PRESENTER_COMMAND_SHAPE:
        to.data.shape = from.data.shape;
        return;
    default:
        to = from;
        return;
    }
}

} // namespace

void recompD3dCopyDrawCommandForSubmit(
    RecompD3dPresenterDrawCommand &out,
    const RecompD3dPresenterDrawCommand &draw)
{
    copyDrawSlices(out, draw, false);
}

RecompD3dPresenterError D3dCapturePacket::add(
    const RecompD3dPresenterCommand &command)
{
    if (sealed_ || static_cast<unsigned>(command.type) >
        RECOMP_D3D_PRESENTER_COMMAND_SHAPE) {
        return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    }
    if (command.type == RECOMP_D3D_PRESENTER_COMMAND_SHAPE &&
        command.data.shape.widescreen &&
        (command.data.shape.aspect_w == 0u || command.data.shape.aspect_h == 0u)) {
        return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    }

    uint64_t sizes[7]{};
    if (command.type == RECOMP_D3D_PRESENTER_COMMAND_DRAW) {
        const auto &draw = command.data.draw;
        sizes[0] = uint64_t(draw.vertex_count) * draw.vertex_stride;
        sizes[1] = uint64_t(draw.index_count) * 2u;
        sizes[2] = draw.texture_byte_count;
        sizes[3] = draw.palette_byte_count;
        sizes[4] = draw.alpha_mask_byte_count;
        sizes[5] = draw.alpha_mask_palette_byte_count;
        sizes[6] = draw.reflection_byte_count;
        for (uint64_t size : sizes) {
            if (size > max_span_bytes) return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
        }
    }

    const size_t old_payload_size = payload_.size();
    const size_t old_command_count = commands_.size();
    try {
        CapturedCommand &captured = commands_.emplace_back();
        copyCommand(captured.value, command);
        if (command.type == RECOMP_D3D_PRESENTER_COMMAND_DRAW) {
            for (size_t i = 0u; i < 7u; ++i) {
                const void *source = command.data.draw.*pointer_fields[i];
                if (source != nullptr && borrowed(command.data.draw, i)) {
                    captured.offsets[i] = borrowed_offset;
                    if (own_textures_ && sizes[i] != 0u) {
                        const auto &draw = command.data.draw;
                        const uint32_t address = i == 2u ? draw.texture.data
                            : i == 4u ? draw.alpha_mask.data : draw.reflection_texture.data;
                        captured.value.data.draw.*pointer_fields[i] =
                            ownTexture(address, source, static_cast<size_t>(sizes[i]));
                    }
                    continue;
                }
                captured.value.data.draw.*pointer_fields[i] = nullptr;
                captured.offsets[i] = null_offset;
                if (source == nullptr) continue;

                const size_t size = static_cast<size_t>(sizes[i]);
                const uint64_t key = spanKey(source, size);
                if (!spans_.empty()) {
                    const size_t mask = spans_.size() - 1u;
                    for (size_t slot = spanSlot(key, mask); spans_[slot].generation == span_generation_;
                         slot = (slot + 1u) & mask) {
                        const Span &span = spans_[slot];
                        if (span.key == key && span.size == size && (size == 0u ||
                            std::memcmp(source, payload_.data() + span.offset, size) == 0)) {
                            captured.offsets[i] = span.offset;
                            break;
                        }
                    }
                }
                if (captured.offsets[i] != null_offset) continue;

                const size_t offset = payload_.size();
                // Preserve non-null empty spans without reading their source.
                const size_t words = size == 0u ? 1u : (size + 7u) / 8u;
                if (words > payload_.max_size() - offset) throw std::length_error("capture payload");
                payload_.resize(offset + words);
                // The allocator leaves new words uninitialized; define the tail before it can be relocated.
                payload_[offset + words - 1u] = 0u;
                if (size != 0u) std::memcpy(payload_.data() + offset, source, size);
                insertSpan(key, size, offset);
                captured.offsets[i] = offset;
            }
        }
        entries_.push_back({{COMMAND, 0u, 0u}, old_command_count});
        return RECOMP_D3D_PRESENTER_OK;
    } catch (const std::bad_alloc &) {
    } catch (const std::length_error &) {
    }

    // Forgetting every span only costs later reuse; none may point past the rolled-back payload.
    clearSpans();
    commands_.resize(old_command_count);
    payload_.resize(old_payload_size);
    return RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
}

const void *D3dCapturePacket::ownTexture(uint32_t address, const void *bytes, size_t size)
{
    address = recomp_uncached_address(address);
    const uint64_t key = (recompD3dTextureFingerprint(bytes, size) ^
        (uint64_t(address) * 0x9e3779b97f4a7c15ull)) * 0x100000001b3ull;
    auto found = textures_.find(key);
    if (found != textures_.end() && (found->second.address != address || found->second.size != size)) {
        retired_.reserve(retired_.size() + 1u);
        texture_bytes_ -= found->second.size;
        retired_.push_back(textures_.extract(found));
        found = textures_.end();
    }
    if (found == textures_.end()) {
        Texture copy{address, size, std::vector<uint64_t>((size + 7u) / 8u), true};
        std::memcpy(copy.words.data(), bytes, size);
        found = textures_.emplace(key, std::move(copy)).first;
        texture_bytes_ += size;
    }
    found->second.used = true;
    return found->second.words.data();
}

void D3dCapturePacket::dropTextures(uint32_t base, uint32_t size)
{
    const uint64_t first = recomp_uncached_address(base), last = first + size;
    for (auto it = textures_.begin(); it != textures_.end();) {
        const auto next = std::next(it);
        const Texture &texture = it->second;
        if (texture.address < last && first < uint64_t(texture.address) + texture.size) {
            retired_.reserve(retired_.size() + 1u);
            texture_bytes_ -= texture.size;
            retired_.push_back(textures_.extract(it));
        }
        it = next;
    }
}

void D3dCapturePacket::reserveSpans(size_t span_count)
{
    if (span_count > (SIZE_MAX / sizeof(Span)) / 4u) throw std::length_error("capture spans");
    size_t slots = spans_.empty() ? 1024u : spans_.size();
    while (span_count * 2u > slots) slots *= 2u;
    if (slots == spans_.size()) return;
    std::vector<Span> grown(slots, Span{0u, 0u, null_offset, 0u});
    const size_t mask = slots - 1u;
    for (const Span &span : spans_) {
        if (span.generation != span_generation_) continue;
        size_t slot = spanSlot(span.key, mask);
        while (grown[slot].generation == span_generation_) slot = (slot + 1u) & mask;
        grown[slot] = span;
    }
    spans_.swap(grown);
}

void D3dCapturePacket::insertSpan(uint64_t key, size_t size, size_t offset)
{
    reserveSpans(span_count_ + 1u);
    const size_t mask = spans_.size() - 1u;
    size_t slot = spanSlot(key, mask);
    while (spans_[slot].generation == span_generation_) slot = (slot + 1u) & mask;
    spans_[slot] = Span{key, size, offset, span_generation_};
    ++span_count_;
}

void D3dCapturePacket::clearSpans()
{
    if (span_count_ == 0u) return;
    span_count_ = 0u;
    if (++span_generation_ == 0u) {
        std::fill(spans_.begin(), spans_.end(), Span{0u, 0u, null_offset, 0u});
        span_generation_ = 1u;
    }
}

RecompD3dPresenterError D3dCapturePacket::addRecord(
    Kind kind, uint32_t base, uint32_t size)
{
    if (sealed_) return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    try {
        entries_.push_back({{kind, base, size}, 0u});
        return RECOMP_D3D_PRESENTER_OK;
    } catch (const std::bad_alloc &) {
    } catch (const std::length_error &) {
    }
    return RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
}

RecompD3dPresenterError D3dCapturePacket::addRelease(uint32_t base, uint32_t size)
{
    return addRecord(RELEASE, base, size);
}

RecompD3dPresenterError D3dCapturePacket::addReport()
{
    return addRecord(REPORT, 0u, 0u);
}

void D3dCapturePacket::seal()
{
    if (sealed_) return;
    for (auto &captured : commands_) {
        if (captured.value.type != RECOMP_D3D_PRESENTER_COMMAND_DRAW) continue;
        for (size_t i = 0u; i < 7u; ++i) {
            if (captured.offsets[i] == borrowed_offset) continue;
            captured.value.data.draw.*pointer_fields[i] = captured.offsets[i] == null_offset
                ? nullptr : payload_.data() + captured.offsets[i];
        }
    }
    sealed_ = true;
}

size_t D3dCapturePacket::count() const
{
    return entries_.size();
}

const D3dCapturePacket::Record &D3dCapturePacket::record(size_t index) const
{
    return entries_[index].record;
}

const RecompD3dPresenterCommand &D3dCapturePacket::command(size_t index) const
{
    assert(sealed_ && entries_[index].record.kind == COMMAND);
    return commands_[entries_[index].command_index].value;
}

void D3dCapturePacket::clear()
{
    entries_.clear();
    commands_.clear();
    payload_.clear();
    clearSpans();
    retired_.clear();
    const bool trim = texture_bytes_ > kTextureByteLimit;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (trim && !it->second.used) {
            texture_bytes_ -= it->second.size;
            it = textures_.erase(it);
        } else {
            it->second.used = false;
            ++it;
        }
    }
    sealed_ = false;
}

uint64_t D3dCapturePacket::bytes() const
{
    return uint64_t(commands_.size()) * sizeof(RecompD3dPresenterCommand) +
        uint64_t(entries_.size()) * sizeof(Record) + uint64_t(payload_.size()) * sizeof(uint64_t);
}

D3dCapturePacket::Size D3dCapturePacket::size() const
{
    return {entries_.size(), commands_.size(), payload_.size(), span_count_};
}

void D3dCapturePacket::reserve(const Size &size)
{
    entries_.reserve(size.entries);
    commands_.reserve(size.commands);
    payload_.reserve(size.payload_words);
    reserveSpans(size.spans);
}
