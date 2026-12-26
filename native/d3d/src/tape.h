// The commands of a submission, kept until it is sent off.
//
// What a pass has to carry from memory to the chip's tiles and back is known only when it is over, and
// often only when what follows it is known: whether anybody looks at the depth again, whether the next
// pass begins with a clear, whether a copy in the middle has anything to do with what is drawn. Vulkan
// wants to be told all of that at the beginning. So commands are put down here first and given to the
// driver at the end, when each pass can be told rightly.
#pragma once
#include "query.h"

#include <cstring>
#include <new>
#include <string>
#include <type_traits>

namespace gd {

// Memory that is handed out piece by piece and taken back all at once.
class Arena {
public:
    void* take(size_t size) {
        size = alignUp<size_t>(size, 16);
        while (block_ < blocks_.size() && used_ + size > blocks_[block_].size) block_++, used_ = 0;
        if (block_ == blocks_.size()) {
            const size_t whole = std::max(size, SIZE);
            blocks_.push_back({std::unique_ptr<Line[]>(new Line[whole / sizeof(Line)]), whole});
        }
        void* at = reinterpret_cast<uint8_t*>(blocks_[block_].data.get()) + used_;
        used_ += size;
        return at;
    }
    template <class T>
    const T* keep(const T* from, size_t count) {
        static_assert(std::is_trivially_copyable_v<T>);
        void* to = take(sizeof(T) * count);
        memcpy(to, from, sizeof(T) * count);
        return static_cast<const T*>(to);
    }
    void clear() { block_ = used_ = 0; }

private:
    static constexpr size_t SIZE = 64 << 10;
    struct alignas(16) Line {
        uint8_t bytes[16];
    };
    struct Block {
        std::unique_ptr<Line[]> data;
        size_t size;
    };
    std::vector<Block> blocks_;
    size_t block_ = 0, used_ = 0;
};

// Commands one after another. They hold nothing that would have to be let go of.
class Reel {
public:
    template <class F>
    void add(Arena& arena, const F& f) {
        struct Holder : Cut {
            explicit Holder(const F& f) : f(f) {}
            F f;
        };
        static_assert(std::is_trivially_destructible_v<F> && alignof(Holder) <= 16);
        auto cut = new (arena.take(sizeof(Holder))) Holder(f);
        cut->run = [](const Cut* c, const Vk& vk, VkCommandBuffer to) { static_cast<const Holder*>(c)->f(vk, to); };
        (last_ ? last_->next : first_) = cut;
        last_ = cut;
    }
    bool empty() const { return !first_; }
    void play(const Vk& vk, VkCommandBuffer to) const {
        for (const Cut* c = first_; c; c = c->next) c->run(c, vk, to);
    }

private:
    struct Cut {
        void (*run)(const Cut*, const Vk&, VkCommandBuffer) = nullptr;
        Cut* next = nullptr;
    };
    Cut *first_ = nullptr, *last_ = nullptr;
};

// One of the things a pass draws into.
struct Attachment {
    Ref<View> view;
    VkImageView handle = VK_NULL_HANDLE;
    VkFormat seenAs = VK_FORMAT_UNDEFINED;
    VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_LOAD, stencilLoad = VK_ATTACHMENT_LOAD_OP_LOAD;
    VkClearValue value = {};
    // Whether what was drawn is looked at later. Open until something says so.
    enum Fate : uint8_t { Open, Kept, Gone } fate = Open;
    bool used = false, written = false;
    uint32_t discarded = 0;  // after how many of the pass's doings, counted from one, the game gave it up
    // Where the mean of its samples goes when the pass is over.
    Ref<Image> mean;
    VkImage meanOn = VK_NULL_HANDLE;  // the image itself, or the smaller one in its place
    uint32_t meanMip = 0, meanLayer = 0;
};

// A pass, or what is done between two of them.
struct Step {
    Reel reel;
    bool pass = false;

    // Copies that came up in the middle of the pass and have nothing to do with it, and whether it has
    // to wait for all that is in front of it.
    Reel before;
    bool fence = false;
    Attachment colors[8], depth;
    uint32_t count = 0;  // of colours
    VkExtent2D size = {};
    uint32_t layers = 1, samples = 1;
    uint32_t draws = 0, doings = 0;
    uint32_t number = ~0u;  // among the game's passes in this frame, unless it is none of them
    uint64_t stretch = 0;
    bool timed = false;
    const char* name = nullptr;  // of work that is no pass of the game's, to be timed as one
    const char* why = nullptr;   // and why it has to be done
    // Of a pass of a timed frame that is as large as the screen: what its first draws do, for the report.
    std::string note;

    template <class F>
    void each(F f) {
        for (uint32_t i = 0; i < count; i++)
            if (colors[i].view) f(colors[i]);
        if (depth.view) f(depth);
    }
};

}  // namespace gd
