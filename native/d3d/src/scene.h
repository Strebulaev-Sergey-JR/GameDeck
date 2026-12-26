// Draws scenes in a size that the chip can do in time.
//
// What games draw into textures as large as the screen, to look at it later, may be drawn smaller without
// the game being told: it goes on to say where things are as if all were as it had asked for. What is
// drawn right onto the screen, or over a scene that is finished, as text and buttons mostly are, stays as
// sharp as it is, see Order. Where the two meet the texture unit makes the smaller picture large on the
// way, or else it is made large again first.
//
// This has the sizes and what makes pictures large; the renderer says when.
#pragma once
#include "level.h"
#include "resource.h"

namespace gd {

inline bool same(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

class Scene {
public:
    explicit Scene(Gpu& gpu);
    ~Scene();
    Scene(const Scene&) = delete;

    // The game's picture on the screen, by whose size a scene is known, how long the screen shows one, and how
    // long the game itself takes for a frame, in microseconds.
    void shows(VkExtent2D screen, uint32_t period, uint32_t game);
    // The picture that was last laid over the whole screen. A game may draw all it shows smaller than the screen,
    // as its own settings say; then that is the size of its scene, which is drawn smaller from there.
    void laid(VkExtent2D picture);

    // Whether an image can be drawn smaller and made large again.
    bool fits(const Image& image);
    // Only the latter.
    bool grows(const Image& image);
    // Whether the smaller one has the size of this frame, and all in it that the image should have.
    bool holds(const Image& image) const { return image.inLittle && same(image.little.size, size_); }

    // Whether something that [growing] tells of is still being made.
    bool making() const {
        return std::any_of(makers_.begin(), makers_.end(), [](auto& m) { return !m.second->done; });
    }

    uint32_t level() const { return level_; }
    VkExtent2D size() const { return size_; }
    VkExtent2D screen() const { return screen_; }
    // The size of the game's own pictures.
    VkExtent2D whole() const { return whole_; }
    // How much smaller each side is.
    float across() const { return float(size_.width) / float(whole_.width); }
    float down() const { return float(size_.height) / float(whole_.height); }

    // For each frame the chip is done with, see Level.
    void measured(uint32_t busy, uint32_t interval, uint32_t drawnAt, float speed) { steps_.frame({busy, interval, period_, game_, drawnAt, speed}, lowest_); }
    // For how many pictures of the screen a frame may take.
    uint32_t aim() const { return steps_.aim(); }
    // Between two frames. [any]: something was drawn that could be smaller; [apart]: what the player reads
    // is no part of it. True when sizes change with it.
    bool next(bool any, bool apart);
    // Why that was so.
    const char* why() const { return without_ ? "noscene" : steps_.why(); }

    // What makes a picture large.
    struct Growing {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
    };
    // Null for as long as it is not ready.
    const Growing* growing(const Image& image);

private:
    struct Maker {
        Scene* scene;
        VkFormat format;
        VkSampleCountFlagBits samples;
        bool depth;
        HANDLE thread = nullptr;
        std::atomic<bool> done = false;
        Growing made;
    };
    static DWORD WINAPI make(void* maker);
    bool prepare();
    void resize();

    Gpu& gpu_;
    VkExtent2D screen_ = {}, whole_ = {}, size_ = {};
    uint32_t period_ = 16667, game_ = 0;
    Level steps_;
    uint32_t level_ = 0, lowest_ = 0;
    uint32_t without_ = 0;               // for how many frames on end there was no scene
    int fixed_ = -1;                     // for tests: always this
    bool prepared_ = false;
    VkDescriptorSetLayout set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule corners_ = VK_NULL_HANDLE, smooth_ = VK_NULL_HANDLE, samples_[2] = {};
    std::map<uint64_t, std::unique_ptr<Maker>> makers_;
    std::map<VkFormat, bool> usable_;
};

}  // namespace gd
