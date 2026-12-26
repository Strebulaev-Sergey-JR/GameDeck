#include "renderer.h"

#include "device.h"
#include "log.h"
#include "store.h"

#include <algorithm>
#include <cmath>

namespace gd {
namespace {

// Direct3D numbers its first viewport as Vulkan does, but turned over.
VkViewport flipped(const D3D11_VIEWPORT& v) {
    return {v.TopLeftX, v.TopLeftY + v.Height, std::max(v.Width, 1.f), -v.Height, std::clamp(v.MinDepth, 0.f, 1.f), std::clamp(v.MaxDepth, 0.f, 1.f)};
}

VkPrimitiveTopology topologyOf(D3D11_PRIMITIVE_TOPOLOGY t) {
    // Only Direct3D 9 has fans, under a number that is free here.
    if (int(t) == 6) return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    switch (t) {
    case D3D11_PRIMITIVE_TOPOLOGY_POINTLIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D11_PRIMITIVE_TOPOLOGY_LINELIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3D11_PRIMITIVE_TOPOLOGY_LINELIST_ADJ: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default: return t >= D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}
uint8_t topologyClass(VkPrimitiveTopology t) {
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return 0;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return 1;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return 3;
    default: return 2;
    }
}
bool strip(VkPrimitiveTopology t) {
    return t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
           t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
}

// Milliseconds: drawn again within the one, for as long as the other.
constexpr ULONGLONG STEADY_GAP = 250, STEADY = 500;

// Of a sampler: that it takes the mean of neighbours, both where texels are smaller than pixels and where they are larger.
constexpr uint32_t SMOOTH = 0x14;

constexpr VkPipelineStageFlags2 DRAWING = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, COMPUTING = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                COPYING = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                                ONTO_SCREEN = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

// For so many frames on end something has to begin empty before what is left in it is held to be of no use.
constexpr int32_t USUAL = 120;

uint32_t trianglesOf(D3D11_PRIMITIVE_TOPOLOGY t, uint32_t corners) {
    const VkPrimitiveTopology how = topologyOf(t);
    if (topologyClass(how) != 2) return corners;
    return strip(how) || how == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ? std::max(corners, 2u) - 2 : corners / 3;
}

// Whether a format holds light of any strength, rather than what a screen shows.
bool holdsLight(VkFormat f) {
    return f == VK_FORMAT_R16G16B16A16_SFLOAT || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_R32G32B32A32_SFLOAT;
}

uint64_t kindOf(std::initializer_list<uint64_t> parts) {
    uint64_t kind = 0;
    for (uint64_t p : parts) kind = (kind ^ p) * 0x9E3779B97F4A7C15ull, kind ^= kind >> 32;
    return kind | 1;
}

}  // namespace

Renderer::Renderer(Gpu& gpu, Pipelines& pipelines, QueryPools& queries) : gpu(gpu), pipelines_(pipelines), queryPools_(queries), clock_(gpu, queries), scene_(gpu), sets_(gpu) {
    if (gpu.createBuffer(ZEROS, ALL_BUFFER_USES, Use::Upload, zeros_, zerosMemory_)) memset(zerosMemory_.mapped, 0, ZEROS);
    VkSamplerCreateInfo sampler = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    // What Direct3D uses where a game sets none.
    sampler.minFilter = sampler.magFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    gpu.vk.CreateSampler(gpu.device, &sampler, nullptr, &plainSampler_);
}

Renderer::~Renderer() {
    endPass();
    reset();
    clears_.clear();
    active_.clear();
    work_.clear();
    workFrom_.reset();
    timed_.clear();
    asked_.clear();
    watched_.clear();
    passColors_ = {};
    passDepth_ = nullptr;
    straight_ = nullptr;
    steps_.clear();
    auto& vk = gpu.vk;
    if (commands_) vk.EndCommandBuffer(commands_);
    for (auto& p : pools_) vk.DestroyCommandPool(gpu.device, p.pool, nullptr);
    for (auto& [key, m] : missing_) {
        vk.DestroyImageView(gpu.device, m.view, nullptr);
        vk.DestroyImage(gpu.device, m.image, nullptr);
        gpu.release(m.memory);
    }
    for (auto& [key, v] : missingTexels_) vk.DestroyBufferView(gpu.device, v, nullptr);
    vk.DestroySampler(gpu.device, plainSampler_, nullptr);
    vk.DestroyBuffer(gpu.device, zeros_, nullptr);
    gpu.release(zerosMemory_);
}

// ================ Recording ================

Reel& Renderer::here() {
    if (!started_) {
        started_ = true;
        // Nothing set in another command buffer counts in this one.
        nothingSet();
    }
    if (inPass_) return steps_[open_].reel;
    if (steps_.empty() || steps_.back().pass) steps_.emplace_back();
    return steps_.back().reel;
}

void Renderer::nothingSet() {
    dirty_ = ALL;
    look_ = true;
    bound_ = VK_NULL_HANDLE;
    boundLayout_ = nullptr;
    boundCompute_ = VK_NULL_HANDLE;
    computeBound_ = zerosBound_ = false;
    pushed_.fill(~0u);
    push_ = true;
    scalesTold_ = ~0ull;
    for (auto& s : stages_) s.dirty = true, s.set = VK_NULL_HANDLE;
}

void Renderer::flush(meter::Number why) {
    if (!started_ && clears_.empty() && !gpu.hasEarly()) return;
    if (why != meter::Submissions) meter::count(why);
    submit();
}

void Renderer::submit(VkSemaphore wait, VkSemaphore signal) {
    submitting_ = true;
    endPass();
    flushClears();
    play(signal != VK_NULL_HANDLE);
    if (gpu.store) gpu.store->step(*this);
    auto& vk = gpu.vk;
    VkCommandBuffer early = gpu.takeEarly();
    if (commands_) {
        // The processor reads what was copied for it once the submission is over.
        VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        b.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount = 1;
        info.pMemoryBarriers = &b;
        vk.CmdPipelineBarrier2(commands_, &info);
        if (auto to = workFrom_ ? queryPools_.take(QueryPools::Timestamp) : nullptr) {
            vk.CmdWriteTimestamp2(commands_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, to->pool, to->index);
            work_.push_back({gpu.recording, frame_, std::move(workFrom_), std::move(to), scene_.level(), sceneSeen_, drawsSent_, passesSent_});
            drawsSent_ = passesSent_ = 0;
        }
        workFrom_.reset();
        vk.EndCommandBuffer(commands_);
    }
    VkCommandBufferSubmitInfo buffers[2] = {};
    uint32_t count = 0;
    for (VkCommandBuffer c : {early, commands_}) {
        if (!c) continue;
        buffers[count] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        buffers[count++].commandBuffer = c;
    }
    uint64_t number = gpu.recording;
    VkSemaphoreSubmitInfo waits = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, wait, 0, ONTO_SCREEN};
    VkSemaphoreSubmitInfo signals[2] = {
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, gpu.timeline, number, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, signal, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
    };
    VkSubmitInfo2 info = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.waitSemaphoreInfoCount = wait ? 1 : 0;
    info.pWaitSemaphoreInfos = &waits;
    info.commandBufferInfoCount = count;
    info.pCommandBufferInfos = buffers;
    info.signalSemaphoreInfoCount = signal ? 2 : 1;
    info.pSignalSemaphoreInfos = signals;
    VkResult result;
    {
        Guard guard(gpu.queueLock);
        result = vk.QueueSubmit2(gpu.queue, 1, &info, VK_NULL_HANDLE);
    }
    if (result != VK_SUCCESS && !gpu.lost.exchange(true)) log("the graphics chip took no more work: %d", result);
    commands_ = VK_NULL_HANDLE;
    started_ = towardsScreen_ = false;
    passes_ = 0;
    gpu.recording = number + 1;
    gpu.collect();
    meter::count(meter::Submissions);
    measureWork();
    submitting_ = false;
}

bool Renderer::numberOf(const QueryPools::Shared& slot, uint64_t& number) const {
    return slot && !gpu.lost &&
           gpu.vk.GetQueryPoolResults(gpu.device, slot->pool, slot->index, 1, sizeof number, &number, sizeof number, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
}

void Renderer::measureWork() {
    const uint64_t completed = gpu.completed();
    clock_.read(completed);
    while (!work_.empty() && work_.front().submission <= completed) {
        uint64_t from = 0, to = 0;
        if (numberOf(work_.front().from, from) && numberOf(work_.front().to, to)) {
            // An older Adreno begins to count anew whenever it was switched off for want of work, so an
            // end before the last one is no mistake but another count.
            if (to < workEnd_) workEnd_ = frameEnd_ = 0;
            // One may begin before the chip is through with the last. What began in the count before
            // this one cannot be told.
            const uint64_t time = from <= to ? uint64_t(double(to - std::max(from, workEnd_)) * double(gpu.caps.properties.limits.timestampPeriod)) : 0;
            meter::parts[meter::Drawn] += time;
            if (work_.front().frame != busyFrame_) {
                const uint32_t busy = uint32_t(busy_ / 1000);
                // A frame that took longer counts at once, one that was quick only by and by.
                chipTime_ = std::max(busy, chipTime_ - chipTime_ / 16);
                // Between two frames of which the first ended in another count there was a rest.
                uint64_t since = frameEnd_ && workEnd_ ? uint64_t(double(workEnd_ - frameEnd_) * double(gpu.caps.properties.limits.timestampPeriod) / 1000) : ~0ull;
                // When the game has to wait for its frames to be taken it is the chip or the screen that takes the time.
                if (waited_ > 1500) since = busy;
                if (busyScene_) scene_.measured(busy, uint32_t(std::min<uint64_t>(since, 10'000'000)), busyLevel_, clock_.speed());
                meter::worked(busy, frameDraws_, framePasses_, uint32_t(clock_.speed() * 100 + 0.5f));
                frameDraws_ = framePasses_ = 0;
                frameEnd_ = workEnd_;
                busyFrame_ = work_.front().frame;
                busy_ = 0;
                busyScene_ = false;
            }
            workEnd_ = to;
            busy_ += time;
            frameDraws_ += work_.front().draws;
            framePasses_ += work_.front().passes;
            busyLevel_ = work_.front().level;
            busyScene_ |= work_.front().scene;
        }
        work_.pop_front();
    }
    if (!timing_ && !timed_.empty() && timedIn_ <= completed) tellPasses();
    if (!asking_ && !asked_.empty() && askedIn_ <= completed) tellDraws();
}

QueryPools::Shared Renderer::stamp(VkCommandBuffer c) {
    auto slot = queryPools_.take(QueryPools::Timestamp);
    if (slot) gpu.vk.CmdWriteTimestamp2(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot->pool, slot->index);
    return slot;
}

void Renderer::frameEnds() {
    frame_++;
    readWatched();
    order_.frameEnds();
    if (scene_.next(sceneSeen_, order_.apart())) {
        sizedIn_ = frame_;
        meter::sized(uint32_t(Level::SIDES[scene_.level()] * 100 + 0.5f), scene_.why());
    }
    meter::together = !order_.apart();
    meter::aim = scene_.aim();
    sceneSeen_ = false;
    passNumber_ = 0;
    if (asking_) {
        asking_ = false;
        askedIn_ = gpu.recording - 1;
        if (asked_.empty()) dear_.clear();
    } else if (!dear_.empty() && asked_.empty()) {
        asking_ = true;
    }
    if (timing_) {
        timing_ = false;
        timedIn_ = gpu.recording - 1;
    } else if (meter::wanted() && timedPeriod_ != meter::period && timed_.empty()) {
        timedPeriod_ = meter::period;
        timing_ = true;
    }
}

// As "outside:time,size:colours:depth:draws:time,...", times in microseconds.
void Renderer::tellPasses() {
    const double scale = double(gpu.caps.properties.limits.timestampPeriod) / 1000;
    std::string text;
    uint64_t first = 0, last = 0, inside = 0;
    std::vector<std::pair<uint64_t, Dear>> all;
    bool known = true;
    for (auto& p : timed_) {
        uint64_t from = 0, to = 0;
        known &= numberOf(p.from, from) && numberOf(p.to, to) && last <= from && from <= to;
        if (!known) break;
        if (!first) first = from;
        last = to;
        inside += to - from;
        text += "," + p.what + ":" + std::to_string(uint64_t(double(to - from) * scale));
        if (p.number != ~0u) all.push_back({to - from, {p.number, p.size}});
    }
    if (known) {
        meter::sampled("outside:" + std::to_string(uint64_t(double(last - first - inside) * scale)) + text);
        if (asked_.empty() && !asking_ && (meter::often() || timedFrames_++ % ASK_EVERY == 0)) {
            std::stable_sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.first > b.first; });
            dear_.clear();
            for (size_t i = 0; i < all.size() && i < DEAREST; i++) dear_.push_back(all[i].second);
        }
    }
    timed_.clear();
}

void Renderer::beginAsk(uint32_t corners) {
    const Step& p = steps_[open_];
    const auto found = std::find_if(dear_.begin(), dear_.end(), [&](auto& d) { return d.number == p.number && same(d.size, p.size); });
    if (found == dear_.end() || asked_.size() >= 500) return;
    const bool statistics = gpu.caps.features.pipelineStatisticsQuery;
    const auto kind = statistics ? QueryPools::Statistics : QueryPools::Occlusion;
    if ((!statistics && watching_) || std::any_of(counts_.begin(), counts_.end(), [&](auto& c) { return c.kind == kind; })) return;
    auto slot = queryPools_.take(kind);
    if (!slot) return;
    put([s = *slot](const Vk& vk, VkCommandBuffer c) { vk.CmdBeginQuery(c, s.pool, s.index, 0); });
    askOpen_ = true;
    Asked a = {uint32_t(found - dear_.begin()), p.draws, corners, stages_[int(Stage::Vertex)].code, stages_[int(Stage::Pixel)].code, {}, depths_, {}, std::move(slot), statistics, foundNow()};
    VkPipelineColorBlendAttachmentState plain = {};
    plain.colorWriteMask = 15;
    a.blending = !colors_[0] || !a.pixel ? "nothing" : blendingOf(blend_ ? blend_->targets[0] : plain);
    if (a.pixel)
        for (auto& b : a.pixel->info.bindings) {
            const View* v = b.kind == Binding::Kind::Texture ? stages_[int(Stage::Pixel)].views[b.slot].get() : nullptr;
            const Image* i = v ? v->resource->image() : nullptr;
            if (i && uint64_t(i->desc.width) * i->desc.height > uint64_t(a.largest.width) * a.largest.height) a.largest = {i->desc.width, i->desc.height};
        }
    asked_.push_back(std::move(a));
}

void Renderer::drawn() {
    endWatch();
    if (!std::exchange(askOpen_, false)) return;
    put([s = *asked_.back().slot](const Vk& vk, VkCommandBuffer c) { vk.CmdEndQuery(c, s.pool, s.index); });
}

const ShaderCost& Renderer::costOf(ShaderCode& code) {
    const auto [at, fresh] = costs_.try_emplace(code.key.lo);
    if (fresh) at->second = gd::costOf(code.words());
    return at->second;
}

// As "size:draws,nth:corners:pixels:instructions:looks:blending:depth:largest:shaders,...;...".
void Renderer::tellDraws() {
    std::string text, outline;
    uint64_t dearest = 0;
    for (uint32_t pass = 0; pass < dear_.size(); pass++) {
        struct Weighed {
            const Asked* draw;
            uint64_t pixels, weight;
            ShaderCost cost;
        };
        std::vector<Weighed> all;
        for (auto& a : asked_) {
            if (a.pass != pass) continue;
            uint64_t numbers[11] = {};
            if (gpu.lost || gpu.vk.GetQueryPoolResults(gpu.device, a.slot->pool, a.slot->index, 1, a.statistics ? sizeof numbers : sizeof numbers[0], numbers, sizeof numbers,
                                                       VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
                continue;
            Weighed w = {&a, numbers[a.statistics ? 7 : 0], 0, {}};
            if (a.pixel) w.cost = costOf(*a.pixel);
            w.weight = w.pixels * std::max<uint64_t>(w.cost.weight(), 1);
            all.push_back(w);
        }
        if (all.empty()) continue;
        const size_t count = all.size();
        std::stable_sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.weight > b.weight; });
        all.resize(std::min<size_t>(count, DRAWS_TOLD));
        const auto sized = [](VkExtent2D e) { return std::to_string(e.width) + "x" + std::to_string(e.height); };
        const auto key = [](const ShaderCode* code) {
            char name[12] = "0";
            if (code) snprintf(name, sizeof name, "%08x", uint32_t(code->key.lo));
            return std::string(name);
        };
        if (all[0].weight > dearest && all[0].draw->pixel) {
            dearest = all[0].weight;
            outline = key(all[0].draw->pixel.get()) + "|" + outlineOf(all[0].draw->pixel->words()) + "|" + all[0].draw->found;
        }
        if (!text.empty()) text += ";";
        text += sized(dear_[pass].size) + ":" + std::to_string(count);
        for (auto& w : all) {
            const Asked& a = *w.draw;
            text += "," + std::to_string(a.nth);
            for (uint64_t n : {uint64_t(a.corners), w.pixels, uint64_t(w.cost.instructions), uint64_t(w.cost.looks)}) text += ":" + std::to_string(n);
            text += ":" + a.blending + ":" + (a.depths.write ? "written" : a.depths.act ? "tested" : "none") + ":" + sized(a.largest) + ":" + key(a.vertex.get()) + "/" + key(a.pixel.get());
        }
    }
    if (!text.empty()) meter::sampledDraws(text + (outline.empty() ? "" : " outline " + outline));
    asked_.clear();
    dear_.clear();
}

// ================ The tape ================

bool Renderer::stays(const Attachment& a, bool over) const {
    if (a.fate != Attachment::Open) return a.fate == Attachment::Kept;
    // Nobody has looked at it yet. What has begun every frame empty for so long will do so again.
    Resource& r = *a.view->resource;
    if (!over || r.anew < USUAL || r.shares) return true;
    r.relied = true;
    return false;
}

void Renderer::play(bool over) {
    if (steps_.empty()) return;
    auto& vk = gpu.vk;
    if (!commands_) {
        commands_ = gpu.begin(pools_);
        clock_.measure(commands_, scene_.level() || scene_.aim() > 1);
        // The chip may be so far behind that its answers would pile up.
        if (work_.size() < 32) workFrom_ = queryPools_.take(QueryPools::Timestamp);
        if (workFrom_) vk.CmdWriteTimestamp2(commands_, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, workFrom_->pool, workFrom_->index);
    }
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    b.srcStageMask = b.dstStageMask = ONTO_SCREEN;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = shown_.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (straight_) {
        b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vk.CmdPipelineBarrier2(commands_, &d);
    }
    for (Step& s : steps_) {
        if (s.pass) {
            playPass(s, commands_, over);
            continue;
        }
        PassTime time;
        if (s.name && s.timed) time.from = stamp(commands_);
        s.reel.play(vk, commands_);
        if (!s.name || !s.timed) continue;
        time.to = stamp(commands_);
        time.what = std::to_string(s.size.width) + "x" + std::to_string(s.size.height) + ":" + s.name + ":" + (s.why ? s.why : "none") + ":1";
        timed_.push_back(std::move(time));
    }
    if (straight_) {
        b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        // The same stage again, for the semaphore to wait on the change of layout too.
        b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vk.CmdPipelineBarrier2(commands_, &d);
        straight_ = nullptr;
    }
    steps_.clear();
    arena_.clear();
    tape_++;
}

void Renderer::playPass(Step& p, VkCommandBuffer c, bool over) {
    auto& vk = gpu.vk;
    if (p.fence || !p.before.empty()) afterAll(vk, c);
    if (!p.before.empty()) {
        p.before.play(vk, c);
        afterAll(vk, c);
    }
    const uint32_t from = uint32_t(&p - steps_.data());
    std::string what;
    auto tell = [&](const Attachment& a, VkAttachmentLoadOp load, bool kept, bool straight) {
        if (p.timed)
            what += nameOf(a.seenAs) + (load == VK_ATTACHMENT_LOAD_OP_CLEAR ? "-cleared" : load == VK_ATTACHMENT_LOAD_OP_LOAD ? "-loaded" : "-new") +
                    (straight ? "-shown" : kept ? "" : "-dropped");
    };
    bool any = p.draws || !p.reel.empty();
    // The mean of samples goes to a view of its own, for as long as this takes.
    auto meanOf = [&](const Attachment& a) {
        VkImageView view = VK_NULL_HANDLE;
        if (straight_ == a.mean.get() && a.meanOn == a.mean->handle && from >= straightFrom_)
            for (int i = 0; i < 2; i++)
                if (shown_.views[i] && shown_.formats[i] == a.seenAs) return shown_.views[i];
        VkImageViewCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        VkImageViewUsageCreateInfo usage = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
        info.pNext = &usage;
        info.image = a.meanOn;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = a.seenAs;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, a.meanMip, 1, a.meanLayer, 1};
        if (vk.CreateImageView(gpu.device, &info, nullptr, &view) != VK_SUCCESS) return VkImageView(VK_NULL_HANDLE);
        gpu.later([gpu = &gpu, view] { gpu->vk.DestroyImageView(gpu->device, view, nullptr); });
        return view;
    };
    // [load] and [written] differ between depth and stencil.
    auto fill = [&](VkRenderingAttachmentInfo& out, const Attachment& a, VkAttachmentLoadOp load, bool kept) {
        out = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        out.imageView = a.handle;
        out.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        out.loadOp = load;
        out.clearValue = a.value;
        out.storeOp = !kept ? VK_ATTACHMENT_STORE_OP_DONT_CARE : a.written || load == VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
        any |= kept && load == VK_ATTACHMENT_LOAD_OP_CLEAR;
    };
    VkRenderingAttachmentInfo colors[8], depth, stencil;
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    for (uint32_t i = 0; i < p.count; i++) {
        const Attachment& a = p.colors[i];
        if (!a.view) {
            colors[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            continue;
        }
        const bool straight = straight_ && a.view->resource == straight_.get() && from >= straightFrom_;
        const bool kept = straight || stays(a, over);
        fill(colors[i], a, a.load, kept);
        if (straight)
            for (int k = 0; k < 2; k++)
                if (shown_.views[k] && shown_.formats[k] == a.seenAs) colors[i].imageView = shown_.views[k];
        if (a.mean) {
            any = true;
            colors[i].resolveImageView = meanOf(a);
            colors[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
            colors[i].resolveMode = colors[i].resolveImageView ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE;
        } else if (gpu.caps.unusedAttachments && !a.written && a.load != VK_ATTACHMENT_LOAD_OP_CLEAR) {
            colors[i].imageView = VK_NULL_HANDLE;
            continue;
        }
        if (!what.empty()) what += "+";
        tell(a, a.load, kept, straight);
    }
    what += ":";
    if (const Attachment& a = p.depth; a.view) {
        const bool kept = stays(a, over), cleared = a.load == VK_ATTACHMENT_LOAD_OP_CLEAR || a.stencilLoad == VK_ATTACHMENT_LOAD_OP_CLEAR;
        // Most of what games draw flat has a depth beside it that has no part in it.
        if (!gpu.caps.unusedAttachments || a.used || (cleared && kept)) {
            fill(depth, a, a.load, kept);
            info.pDepthAttachment = &depth;
            if (a.view->format.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
                fill(stencil, a, a.stencilLoad, kept);
                info.pStencilAttachment = &stencil;
            }
            tell(a, a.load, kept, false);
            if (p.timed && a.used) what += "!";
        }
    }
    if (what.back() == ':') what += "none";
    // Clears of what is cleared again before anybody looks.
    if (!any) return;
    PassTime time;
    if (p.timed) time.from = stamp(c);
    info.renderArea.extent = p.size;
    info.layerCount = p.layers;
    info.colorAttachmentCount = p.count;
    info.pColorAttachments = colors;
    vk.CmdBeginRendering(c, &info);
    p.reel.play(vk, c);
    vk.CmdEndRendering(c);
    meter::count(meter::Passes);
    passesSent_++;
    drawsSent_ += p.draws;
    if (!p.timed) return;
    time.to = stamp(c);
    time.number = p.number;
    time.size = p.size;
    time.what = std::to_string(p.size.width) + "x" + std::to_string(p.size.height) + (p.samples > 1 ? "x" + std::to_string(p.samples) : "") + ":" + what + ":" +
                std::to_string(p.draws);
    if (p.draws <= NOTED && !p.note.empty()) time.what += "{" + p.note + "}";
    timed_.push_back(std::move(time));
}

void Renderer::seen(Resource& r, bool anew) {
    if (r.seenIn == frame_) return;
    r.seenIn = frame_;
    // Once it has been wrong to rely on it, never again.
    if (anew) r.anew++;
    else r.anew = r.relied || r.anew < 0 ? INT32_MIN / 2 : 0;
}

void Renderer::needed(Resource& r) {
    if (r.drawn.tape == tape_) {
        r.drawn.tape = 0;
        steps_[r.drawn.step].each([&](Attachment& a) {
            if (a.view->resource == &r && a.fate == Attachment::Open) a.fate = Attachment::Kept;
        });
    }
    r.whole.tape = 0;
    r.undefined = false;
    seen(r, false);
}

void Renderer::mark(Resource& r, bool write) {
    r.lastUse = gpu.recording;
    if (write) r.writtenIn = stretch_, r.version++;
    else r.readIn = stretch_;
    if (inPass_) r.usedInPass = pass_;
    r.used = {tape_, inPass_ ? open_ : uint32_t(steps_.size()) - (steps_.empty() || steps_.back().pass ? 0 : 1)};
}

void Renderer::use(Resource& r, bool write) {
    needed(r);
    mark(r, write);
}

namespace {

// Whether [view] has in it all that [other] has.
bool covers(const View& view, const View& other) {
    return view.mip == other.mip && view.layer <= other.layer && view.layer + view.layers >= other.layer + other.layers && view.resource->image()->desc.depth == 1;
}
bool coversAll(const View& view) {
    auto& d = view.resource->image()->desc;
    return d.mips == 1 && d.depth == 1 && !view.layer && view.layers >= d.layers;
}

}  // namespace

// Has the latest pass draw into [view], with [a.load] saying what is there at first.
void Renderer::attach(Attachment& a, View& view, bool write, bool small) {
    Resource& r = *view.resource;
    a.view = &view;
    a.handle = small ? view.small() : view.view;
    a.seenAs = view.seenAs;
    if (r.undefined)
        for (auto load : {&a.load, &a.stencilLoad})
            if (*load == VK_ATTACHMENT_LOAD_OP_LOAD) *load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    r.undefined = false;
    const bool anew = a.load != VK_ATTACHMENT_LOAD_OP_LOAD && (!(view.format.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) || a.stencilLoad != VK_ATTACHMENT_LOAD_OP_LOAD);
    const bool whole = anew && coversAll(view);
    if (r.drawn.tape == tape_)
        steps_[r.drawn.step].each([&](Attachment& o) {
            if (&o != &a && o.view->resource == &r && o.fate == Attachment::Open) o.fate = anew && covers(view, *o.view) ? Attachment::Gone : Attachment::Kept;
        });
    seen(r, whole);
    if (whole) r.whole = {tape_, open_};
    if (write) r.paintedIn = frame_;
    mark(r, write);
    if (Image& i = *r.image(); write || anew) {
        i.inLittle = small;
        i.inFull = !small;
        // It costs memory and may never be needed again.
        if (!small && i.little.handle && !scene_.level() && frame_ - sizedIn_ > 600) i.forgetLittle();
    }
    r.usedInPass = r.passOf = pass_;
    r.used = r.drawn = {tape_, open_};
}

void Renderer::discard(Resource& r, const View* view) {
    Image* i = r.image();
    if (!i || i->plain || i->shares) return;
    const bool all = view ? coversAll(*view) : i->desc.mips == 1;
    if (!view || all) {
        std::erase_if(clears_, [&](auto& c) { return c.view->resource == &r; });
        r.clearWaits = false;
    }
    bool open = false;
    if (r.drawn.tape == tape_) {
        Step& p = steps_[r.drawn.step];
        open = inPass_ && r.drawn.step == open_;
        p.each([&](Attachment& a) {
            if (!(a.view->resource == &r) || (view && !covers(*view, *a.view))) return;
            // The pass may well go on to draw into it again.
            if (open) a.discarded = p.doings + 1;
            else if (a.fate == Attachment::Open) a.fate = Attachment::Gone;
        });
    }
    if (!open && all) r.undefined = true;
}

bool Renderer::straight(const Image& picture, const Shown& to, bool& otherFormat) const {
    if (picture.whole.tape != tape_ || picture.clearWaits) return false;
    // Nobody may miss what is then not in the picture itself: the game has said so, or never yet looked.
    if (!picture.shownOnce && picture.anew < USUAL) return false;
    bool all = true, any = false;
    for (uint32_t i = picture.whole.step; i < steps_.size(); i++) {
        const Step& p = steps_[i];
        auto look = [&](VkFormat format) {
            any = true;
            bool found = false;
            for (int k = 0; k < 2; k++) found |= to.views[k] && to.formats[k] == format;
            all &= found;
            otherFormat |= !found;
        };
        for (uint32_t k = 0; k < p.count; k++) {
            if (p.colors[k].view && p.colors[k].view->resource == &picture) look(p.colors[k].seenAs);
            if (p.colors[k].mean == &picture) look(p.colors[k].seenAs);
        }
    }
    return any && all;
}

void Renderer::drawStraight(Image& picture, const Shown& to) {
    straight_ = &picture;
    straightFrom_ = picture.whole.step;
    shown_ = to;
    if (!picture.shownOnce) picture.relied = true;
    picture.whole.tape = picture.drawn.tape = 0;
    picture.undefined = true;
}

void Renderer::need(Resource& r, Want want) {
    Image* i = r.image();
    if (!i) return;
    bool other = false;
    if (i->keep && gpu.store) {
        i->keep->wanted = true;
        other = (want == Want::Exact ? r.altered : r.absent) && gpu.store->bring(*i, want);
    }
    if (i->narrow() && i->handle && !i->instead) {
        remake(*i);
        other = true;
    }
    if (!other) return;
    // Its views are others now.
    for (auto& s : stages_) s.dirty = true;
    look_ = true;
}

void Renderer::remake(Image& i, bool turned) {
    complete(i);
    // It would have to be made anew as well.
    i.forgetLittle();
    const uint8_t ways = i.waysAsked;
    const bool was = i.turned;
    VkImage handle = VK_NULL_HANDLE;
    Memory memory;
    auto turn = [&](bool to) {
        Guard guard(gpu.viewsLock);
        i.turned = to;
    };
    turn(turned);
    if (FAILED(i.make(i.keptAs(), i.gone, handle, memory))) return turn(was);
    VkCommandBuffer c = prepare({&i}, {});
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = handle;
    b.subresourceRange = {i.format.aspects, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    gpu.vk.CmdPipelineBarrier2(c, &d);
    std::vector<VkImageCopy> copies;
    for (uint32_t m = i.dropped + i.gone; m < i.desc.mips; m++) {
        VkImageCopy copy = {};
        copy.srcSubresource = copy.dstSubresource = {i.format.aspects, m - i.dropped - i.gone, 0, i.desc.layers};
        copy.extent = i.extent(m);
        copies.push_back(copy);
    }
    if (turned != was) {
        VkImageBlit whole = {};
        whole.srcSubresource = whole.dstSubresource = copies[0].srcSubresource;
        whole.srcOffsets[1] = whole.dstOffsets[1] = {int32_t(i.desc.width), int32_t(i.desc.height), 1};
        gpu.vk.CmdBlitImage(c, i.handle, VK_IMAGE_LAYOUT_GENERAL, handle, VK_IMAGE_LAYOUT_GENERAL, 1, &whole, VK_FILTER_NEAREST);
    } else {
        gpu.vk.CmdCopyImage(c, i.handle, VK_IMAGE_LAYOUT_GENERAL, handle, VK_IMAGE_LAYOUT_GENERAL, uint32_t(copies.size()), copies.data());
    }
    // Whoever uses it next waits for this, and what the store has begun to do with the old one is void.
    i.writtenIn = stretch_;
    i.version++;
    i.become(handle, memory, VK_FORMAT_UNDEFINED, i.gone, ways);
}

void Renderer::needSampled(Resource& r, const StageState& s, const Binding& b, Stage stage) {
    Image* i = r.image();
    if (!i) return;
    if (!i->keep) return need(r, Want::All);
    // Single texels are read of what is numbers rather than a picture.
    bool exact = b.exact;
    for (uint32_t k = 0; k < 16; k++)
        exact |= b.samplers >> k & 1 && s.samplers[k] && !(s.samplers[k]->desc.Filter & SMOOTH);  // nearest, however far
    if (exact && i->format.block == 1) {
        i->keep->plainOnly = true;
        return need(r, Want::Exact);
    }
    need(r, r.absent && !exact && !b.measured && stage != Stage::Compute && fleeting() ? Want::Something : Want::All);
    if (r.absent && gpu.store) gpu.store->inPart(*i);
}

bool Renderer::fleeting() const {
    ULONGLONG now = GetTickCount64();
    bool any = false, all = true;
    auto look = [&](const Resource& r) {
        any = true;
        all &= now - r.drawnAt <= STEADY_GAP && now - r.drawnSince >= STEADY;
    };
    for (auto& c : colors_)
        if (c) look(*c->View::resource);
    if (depth_ && !depth_->readOnly) look(*depth_->View::resource);
    for (auto& u : uavs_[0])
        if (u) all = false;
    return any && all;
}

bool Renderer::conflicts(const Resource& r, bool write) const {
    // What another device did to it is only known to lie in front of this submission.
    if (r.shares && r.lastUse < gpu.recording) return true;
    return r.writtenIn == stretch_ || (write && r.readIn == stretch_);
}

bool Renderer::clashes(Resource& r, bool write) {
    if (!conflicts(r, write)) return false;
    if (!inPass_ || r.usedInPass == pass_ || r.passOf == pass_ || r.shares) return true;
    steps_[open_].fence = true;
    r.writtenIn = r.readIn = 0;
    return false;
}

void Renderer::afterAll(const Vk& vk, VkCommandBuffer c) {
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.memoryBarrierCount = 1;
    info.pMemoryBarriers = &b;
    vk.CmdPipelineBarrier2(c, &info);
}

void Renderer::barrier() {
    endPass();
    put([stages = doneStages_ && !gpu.shares ? doneStages_ : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT](const Vk& vk, VkCommandBuffer c) {
        VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = stages;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo info = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount = 1;
        info.pMemoryBarriers = &b;
        vk.CmdPipelineBarrier2(c, &info);
    });
    doneStages_ = 0;
    stretch_++;
    look_ = true;
}

bool Renderer::goesAhead(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes) {
    if (!inPass_) return false;
    for (auto& list : {reads, writes})
        for (auto r : list)
            if (r->usedInPass == pass_ || r->passOf == pass_ || r->clearWaits || r->shares) return false;
    Step& p = steps_[open_];
    bool again = false;
    auto ahead = [&](Resource& r) {
        needed(r);
        again |= r.wentAhead == pass_;
        r.wentAhead = pass_;
        r.lastUse = gpu.recording;
        r.used = {tape_, open_};
        // What is around these copies keeps them apart from all else.
        r.writtenIn = r.readIn = 0;
    };
    for (auto r : reads) ahead(*r);
    for (auto r : writes) ahead(*r), r->version++;
    if (again && !p.before.empty()) put(p.before, [](const Vk& vk, VkCommandBuffer c) { betweenCopies(vk, c); });
    return true;
}

void Renderer::await(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes) {
    bool wait = false;
    for (auto r : reads) {
        if (r->clearWaits) flushClears(r);
        wait |= conflicts(*r, false);
    }
    for (auto r : writes) {
        if (r->clearWaits) flushClears(r);
        wait |= conflicts(*r, true);
    }
    if (wait) barrier();
    for (auto r : reads) use(*r, false);
    for (auto r : writes) use(*r, true);
    doneStages_ |= COPYING;
    look_ = true;
}

Reel* Renderer::prepareTransfer(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes) {
    auto there = [&] {
        bool all = true;
        auto look = [&](Resource& r) {
            need(r, Want::Exact);
            Image* i = r.image();
            // The numbers of a pixel are copied in the order the game believes them to be in.
            if (i && i->turned) remake(*i);
            if (i) complete(*i);
            all &= !r.altered;
        };
        for (auto r : reads) look(*r);
        for (auto r : writes) look(*r);
        return all;
    };
    if (!there()) return nullptr;
    if (inPass_ && !goesAhead(reads, writes)) {
        // This may send what there is so far, upon which the store looks around.
        endPass();
        if (!there()) return nullptr;
    }
    for (auto r : writes)
        if (Image* i = r->image()) i->inLittle = false;
    if (inPass_) return &steps_[open_].before;
    await(reads, writes);
    return &here();
}

Reel* Renderer::transfer(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes) {
    if (goesAhead(reads, writes)) return &steps_[open_].before;
    endPass();
    await(reads, writes);
    return &here();
}

VkCommandBuffer Renderer::prepare(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes) {
    endPass();
    await(reads, writes);
    here();
    play(false);
    return commands_;
}

// ================ A smaller scene ================

bool Renderer::anew(const View& view) const {
    if (view.resource->undefined) return true;
    VkImageAspectFlags left = view.format.aspects;
    for (auto& c : clears_)
        if (c.view == &view) left &= ~c.aspects;
    return !left;
}

// What is drawn once and then looked at for long, as text may be, is worth all its pixels.
bool Renderer::steady(const Resource& r, ULONGLONG now) { return now - r.drawnAt <= STEADY_GAP && now - r.drawnSince >= STEADY; }

bool Renderer::fitsPass() {
    const ULONGLONG now = GetTickCount64();
    bool any = false, all = true;
    eachTarget([&](View& v) {
        const Image& i = *v.resource->image();
        any = true;
        // What was put in several samples stays there.
        all = all && scene_.fits(i) && steady(i, now) && (i.desc.samples == 1 || scene_.holds(i) || anew(v));
    });
    // Of what shaders write elsewhere it is not known where it belongs.
    for (uint32_t i = 0; i < GRAPHICS; i++) all &= !stages_[i].code || !stages_[i].code->opens;
    // How large a point is was said in pixels.
    all &= topology_ != D3D11_PRIMITIVE_TOPOLOGY_POINTLIST || stages_[uint32_t(Stage::Geometry)].code;
    if (!any || !all) return false;
    sceneSeen_ = true;
    return scene_.level() && !order_.over();
}

void Renderer::sizePass(bool draws) {
    bool small = fitsPass();
    depthOut_ = false;
    if (small)
        eachTarget([&](View& v) {
            Image& i = *v.resource->image();
            if (!small || same(i.little.size, scene_.size())) return;
            if (!anew(v)) complete(i);
            if (i.lessen(scene_.size())) return;
            i.unfit = true;
            small = false;
        });
    VkExtent2D aim = {~0u, ~0u};
    eachTarget([&](View& v) {
        Image& i = *v.resource->image();
        const VkExtent3D whole = i.extent(v.mip);
        aim = {std::min(aim.width, whole.width), std::min(aim.height, whole.height)};
        if (!small && order_.over()) i.largeIn = frame_;
        if ((small ? i.inLittle : i.inFull) || anew(v)) return;
        // What is there is gone once it is drawn into.
        if (draws && replaces_ && colors_[0] && &v == static_cast<View*>(colors_[0].get())) return;
        if (draws && colors_[0] && &v == static_cast<View*>(depth_.get()) && gpu.caps.unusedAttachments && !depths().act) {
            depthOut_ = true;
            return;
        }
        // A picture that is a part of the scene first and has text upon it later is made large and small in each frame.
        if (small ? i.largeIn + 1 < frame_ : !order_.over() && scene_.fits(i)) strange(i);
        if (small) shrink(i);
        else {
            // Alone in its pass, and seen there as it is kept, it needs no pass of its own to be made large.
            const bool first = draws && gpu.caps.unusedAttachments && &v == static_cast<View*>(colors_[0].get()) && v.seenAs == i.keptAs() &&
                               std::all_of(colors_.begin() + 1, colors_.end(), [](auto& c) { return !c; });
            grow(i, "drawn-on", first ? &v : nullptr);
        }
    });
    if (small == small_ && same(aim, aim_)) return;
    // What is looked at depends on the size it is looked at for.
    if (small_ || scene_.level())
        for (auto& s : stages_) s.dirty = true;
    small_ = small;
    aim_ = aim;
    dirty_ |= VIEWPORTS | RASTER;
}

bool Renderer::seesLittle(const Image& i, const StageState& s, const Binding& b, Stage stage) const {
    if (!scene_.holds(i) || !scene_.level() || stage == Stage::Compute) return false;
    if ((b.exact || b.measured) && (stage != Stage::Pixel || b.slot >= SCALED_TEXTURES)) return false;
    // Depth, and samples, would be made large by taking the nearest, which looking at them does as well.
    if (small_ || (aim_.width <= i.little.size.width && aim_.height <= i.little.size.height) || i.depth || i.desc.samples > 1) return true;
    // The texture unit makes it large on the way, for nothing, wherever it is asked for more than single texels.
    bool smooth = !i.inFull && !b.exact && b.samplers;
    for (uint32_t k = 0; k < 16; k++)
        if (b.samplers >> k & 1 && s.samplers[k]) smooth &= (s.samplers[k]->desc.Filter & SMOOTH) == SMOOTH;
    return smooth;
}

bool Renderer::aboutScreen(VkExtent2D size) const {
    const auto close = [](uint64_t a, uint64_t b) { return a * 10 >= b * 9 && a * 10 <= b * 11; };
    const auto like = [&](VkExtent2D other) { return other.width && close(size.width, other.width) && close(size.height, other.height); };
    return like(scene_.screen()) || like(scene_.whole());
}

const Image* Renderer::source(const Image& to) const {
    auto& s = stages_[int(Stage::Pixel)];
    if (!s.code) return nullptr;
    const Image* found = nullptr;
    for (auto& b : s.code->info.bindings) {
        const Image* i = b.kind == Binding::Kind::Texture && s.views[b.slot] ? s.views[b.slot]->View::resource->image() : nullptr;
        if (!i || i == &to || i->depth || i->paintedIn != frame_) continue;
        // Of the same shape, but for what is lost when it is halved a few times.
        const uint64_t a = uint64_t(i->desc.width) * to.desc.height, c = uint64_t(to.desc.width) * i->desc.height;
        if (a * 10 < c * 9 || a * 10 > c * 11) continue;
        if (!found || i->desc.width > found->desc.width) found = i;
    }
    return found;
}

// The largest picture of this frame that a draw onto the screen looks at is what the game's pictures measure.
void Renderer::laidBy(const Image& screen) {
    const auto& s = stages_[int(Stage::Pixel)];
    if (!s.code) return;
    VkExtent2D found = {};
    for (auto& b : s.code->info.bindings) {
        const Image* i = b.kind == Binding::Kind::Texture && s.views[b.slot] ? s.views[b.slot]->View::resource->image() : nullptr;
        if (!i || i == &screen || i->depth || i->paintedIn != frame_ || !(i->bind & D3D11_BIND_RENDER_TARGET)) continue;
        if (i->desc.width > found.width) found = {i->desc.width, i->desc.height};
    }
    if (found.width) scene_.laid(found);
}

void Renderer::place(uint32_t corners, uint32_t instances) {
    replaces_ = false;
    watchNext_ = 0;
    if (!colors_[0] || !aboutScreen(colors_[0]->size)) return;
    View& view = *colors_[0];
    const Image& to = *view.resource->image();
    const bool whole = same(colors_[0]->size, scene_.whole()) || (to.dxgiOwner && same(colors_[0]->size, scene_.screen()));
    const uint32_t triangles = trianglesOf(topology_, corners) * instances;
    const Image* from = triangles && triangles <= 2 && to.desc.samples == 1 ? source(to) : nullptr;
    for (uint32_t i = 1; i < 8; i++)
        if (colors_[i]) from = nullptr;
    // What goes onto the screen may be stretched to its shape on the way, so here the shapes need not agree.
    if (to.dxgiOwner && triangles && triangles <= 2) laidBy(to);
    bool begins = false, effect = false;
    if (from) {
        const VkPipelineColorBlendAttachmentState plain = {VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
                                                           VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 15};
        const auto& how = blend_ ? blend_->targets[0] : plain;
        const bool mixes = how.blendEnable || (blend_ && blend_->desc.RenderTarget[0].LogicOpEnable);
        const bool cut = raster_ && raster_->desc.ScissorEnable;
        const uint64_t kind = kindOf({uintptr_t(stages_[int(Stage::Vertex)].code.get()), uintptr_t(stages_[int(Stage::Pixel)].code.get()),
                                      uint64_t(from->desc.width) << 32 | from->desc.height, uint64_t(colors_[0]->size.width) << 32 | colors_[0]->size.height,
                                      uint64_t(from->format.vk) << 32 | to.format.vk, uint64_t(corners) << 8 | uint64_t(cut) << 5 | uint64_t(mixes) << 4 | how.colorWriteMask});
        Cover& cover = covers_[kind];
        if (frame_ >= cover.again) watchNext_ = kind;
        if (cover.all()) {
            effect = true;
            replaces_ = cover.every && !mixes && how.colorWriteMask == 15;
            if (cover.weight == ~0ull) cover.weight = costOf(*stages_[int(Stage::Pixel)].code).weight();
            // One that is to be drawn small needs a picture that can be, and nothing of what was in it.
            const bool dear = cover.weight > Cover::DEAR && replaces_ && whole && scene_.fits(to);
            begins = order_.effect({kind, &to, !mixes && (how.colorWriteMask & 7) == 7, !whole || to.dxgiOwner, holdsLight(from->format.vk) && !holdsLight(to.format.vk), dear});
        }
    }
    if (!effect && whole) begins = order_.thing(std::max(triangles, 1u), &to, (!inPass_ || passColors_[0] != colors_[0].get()) && anew(view), to.dxgiOwner);
    if (begins && inPass_ && small_) endPass();
}

void Renderer::placeLeftOut(uint32_t corners, uint32_t instances) {
    place(corners, instances);
    replaces_ = false;
    watchNext_ = 0;
}

void Renderer::placeCopy(Image& to, const Image& from) {
    to.paintedIn = from.paintedIn;
    const VkExtent2D size = {to.desc.width, to.desc.height};
    if (from.paintedIn != frame_ || to.plain || to.depth || !aboutScreen(size)) return;
    const uint64_t kind = kindOf({uint64_t(from.desc.width) << 32 | from.desc.height, uint64_t(size.width) << 32 | size.height,
                                  uint64_t(from.format.vk) << 32 | to.format.vk, uint64_t(from.desc.samples) << 1 | to.dxgiOwner});
    if (to.dxgiOwner && (from.bind & D3D11_BIND_RENDER_TARGET)) scene_.laid({from.desc.width, from.desc.height});
    const bool begins = order_.effect({kind, &to, true, !same(size, scene_.whole()) || to.dxgiOwner, holdsLight(from.format.vk) && !holdsLight(to.format.vk)});
    if (begins && inPass_ && small_) endPass(false);
}

void Renderer::beginWatch() {
    // There is only one count of a kind at a time, and that of the game comes first.
    if (!gpu.caps.features.occlusionQueryPrecise || std::any_of(counts_.begin(), counts_.end(), [](auto& c) { return c.kind == QueryPools::Occlusion; })) return;
    watching_ = queryPools_.take(QueryPools::Occlusion);
    if (watching_) put([s = *watching_](const Vk& vk, VkCommandBuffer c) { vk.CmdBeginQuery(c, s.pool, s.index, VK_QUERY_CONTROL_PRECISE_BIT); });
}

void Renderer::endWatch() {
    if (!watching_) return;
    put([s = *watching_](const Vk& vk, VkCommandBuffer c) { vk.CmdEndQuery(c, s.pool, s.index); });
    const VkExtent2D size = steps_[open_].size;
    watched_.push_back({watchNext_, uint64_t(size.width) * size.height, gpu.recording, std::move(watching_)});
    watching_ = nullptr;
}

void Renderer::readWatched() {
    for (const uint64_t completed = gpu.completed(); !watched_.empty() && watched_.front().submission <= completed; watched_.pop_front()) {
        uint64_t pixels = 0;
        if (!numberOf(watched_.front().slot, pixels)) continue;
        Cover& c = covers_[watched_.front().kind];
        c.every = pixels == watched_.front().pixels;
        if (pixels * 10 >= watched_.front().pixels * 9) {
            c.whole++;
            if (c.all()) c.again = frame_ + 16;
        } else {
            // Of a kind that sometimes does and sometimes does not it is soon believed no more.
            if (c.whole) c.needed = std::min(c.needed * 2, 1u << 20);
            c.whole = 0;
            c.again = frame_ + 30;
        }
    }
    if (covers_.size() > 500) covers_.clear();
}

void Renderer::strange(Image& i) {
    // Once after sizes have changed is as it should be.
    if (i.strangeIn == frame_ || frame_ - sizedIn_ < 3) return;
    i.strange = frame_ - i.strangeIn < 60 ? i.strange + 1 : 1;
    i.strangeIn = frame_;
    if (i.strange >= 4) i.unfit = true;
}

void Renderer::drawLarger(const Vk& vk, VkCommandBuffer c, const Larger& l) {
    const VkViewport viewport = {0, 0, float(l.to.width), float(l.to.height), 0, 1};
    const VkRect2D all = {{0, 0}, l.to};
    vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, l.how.pipeline);
    vk.CmdSetViewportWithCount(c, 1, &viewport);
    vk.CmdSetScissorWithCount(c, 1, &all);
    vk.CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, l.how.layout, 0, 1, &l.set, 0, nullptr);
    vk.CmdPushConstants(c, l.how.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof l.sizes, l.sizes.data());
    vk.CmdDraw(c, 3, 1, 0, 0);
}

void Renderer::grow(Image& i, const char* why, const View* upon) {
    if (i.clearWaits) flushClears(&i);
    if (i.inFull) return;
    i.inFull = true;
    if (i.undefined) return;
    const VkExtent2D from = i.little.size, to = {i.desc.width, i.desc.height};
    // Unless it is only that what would make its mean larger is not there yet.
    if (i.desc.samples > 1 && !scene_.making()) i.unfit = true;
    endPass();
    const bool drawn = !(i.depth && i.desc.samples == 1) && (i.bind & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL));
    const Scene::Growing* how = drawn ? scene_.growing(i) : nullptr;
    const VkImageView whole = how ? i.drawable() : VK_NULL_HANDLE;
    if (drawn && !whole) return;
    await({}, {&i});
    here();
    auto ownStep = [&]() -> Step& {
        Step& s = steps_.emplace_back();
        s.name = "larger";
        s.why = why;
        s.size = to;
        s.timed = timing_;
        return s;
    };
    if (!drawn) {
        Step& s = ownStep();
        VkImageBlit r = {};
        r.srcSubresource = r.dstSubresource = {i.format.aspects, 0, 0, 1};
        r.srcOffsets[1] = {int32_t(from.width), int32_t(from.height), 1};
        r.dstOffsets[1] = {int32_t(to.width), int32_t(to.height), 1};
        put(s.reel, [a = i.little.handle, b = i.handle, r, filter = i.depth ? VK_FILTER_NEAREST : VK_FILTER_LINEAR](const Vk& vk, VkCommandBuffer c) {
            vk.CmdBlitImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r, filter);
        });
        return;
    }
    bool fresh = false;
    const uint64_t words[2] = {i.little.serial, 0};
    const VkDescriptorSet set = sets_.find(how->set, words, 2, fresh);
    if (!set) return;
    if (fresh) {
        const VkDescriptorImageInfo picture = {VK_NULL_HANDLE, i.little.seen, VK_IMAGE_LAYOUT_GENERAL}, sampler = {how->sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (uint32_t k = 0; k < 2; k++) {
            writes[k].dstSet = set;
            writes[k].dstBinding = k;
            writes[k].descriptorCount = 1;
            writes[k].descriptorType = k ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            writes[k].pImageInfo = k ? &sampler : &picture;
        }
        gpu.vk.UpdateDescriptorSets(gpu.device, 2, writes, 0, nullptr);
    }
    const float w = float(from.width), h = float(from.height), across = float(to.width) / w, down = float(to.height) / h;
    // The one shader wants to know how much smaller what it looks at is, the other how large and how much
    // sharper to make it, in texels: the more pixels there are for each, the more there is to win.
    const auto sharper = [](float larger) { return std::clamp((larger - 1) * 2, 0.f, 1.f); };
    const std::array<float, 4> sizes = i.desc.samples > 1 ? std::array{1 / across, 1 / down, 0.f, 0.f} : std::array{w, h, sharper(across) / w, sharper(down) / h};
    const Larger larger = {*how, set, sizes, to};
    if (upon && !i.depth && i.desc.samples == 1) {
        larger_ = larger;
        largerIn_ = &i;
        return;
    }
    Step& s = ownStep();
    put(s.reel, [larger, whole, depth = i.depth](const Vk& vk, VkCommandBuffer c) {
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        a.imageView = whole;
        a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea.extent = larger.to;
        info.layerCount = 1;
        info.colorAttachmentCount = !depth;
        info.pColorAttachments = &a;
        if (depth) info.pDepthAttachment = &a;
        vk.CmdBeginRendering(c, &info);
        drawLarger(vk, c, larger);
        vk.CmdEndRendering(c);
    });
    meter::count(meter::Passes);
    doneStages_ |= DRAWING;
    nothingSet();
}

void Renderer::shrink(Image& i) {
    if (i.clearWaits) flushClears(&i);
    if (i.inLittle) return;
    await({}, {&i});
    VkImageBlit r = {};
    r.srcSubresource = r.dstSubresource = {i.format.aspects, 0, 0, 1};
    r.srcOffsets[1] = {int32_t(i.desc.width), int32_t(i.desc.height), 1};
    r.dstOffsets[1] = {int32_t(i.little.size.width), int32_t(i.little.size.height), 1};
    put([a = i.handle, b = i.little.handle, r, filter = i.depth ? VK_FILTER_NEAREST : VK_FILTER_LINEAR](const Vk& vk, VkCommandBuffer c) {
        vk.CmdBlitImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r, filter);
    });
    i.inLittle = true;
}

bool Renderer::copySmall(Image& to, Image& from) {
    if (to.desc.samples != from.desc.samples || !staysSmall(to, from)) return false;
    overwritten(to);
    Reel* reel = transfer({&from}, {&to});
    VkImageCopy r = {};
    r.srcSubresource = r.dstSubresource = {from.format.aspects, 0, 0, 1};
    r.extent = {scene_.size().width, scene_.size().height, 1};
    put(*reel, [a = from.little.handle, b = to.little.handle, r](const Vk& vk, VkCommandBuffer c) {
        vk.CmdCopyImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    });
    to.inFull = false;
    to.inLittle = true;
    return true;
}

bool Renderer::staysSmall(Image& to, Image& from) {
    if (!scene_.level() || !scene_.holds(from) || from.clearWaits || to.depth != from.depth || to.format.bytes != from.format.bytes ||
        to.format.aspects != from.format.aspects || to.format.numbers != from.format.numbers || !scene_.grows(to))
        return false;
    need(to, Want::Exact);
    if (to.turned != from.turned) remake(to, from.turned);
    return !to.altered && (same(to.little.size, scene_.size()) || to.lessen(scene_.size()));
}

void Renderer::overwritten(Image& i) {
    std::erase_if(clears_, [&](auto& c) { return c.view->resource == &i; });
    i.clearWaits = false;
    discard(i, nullptr);
}

VkRect2D Renderer::scaled(VkRect2D r) const {
    if (!small_) return r;
    // Every pixel that has any of it.
    const auto cut = [](int32_t& start, uint32_t& length, float by, uint32_t most) {
        const float begin = std::max(0.f, float(start) * by), end = std::max(0.f, std::ceil((float(start) + float(length)) * by));
        const uint32_t to = length ? std::min(uint32_t(end), most) : 0, from = std::min(uint32_t(begin), to);
        start = int32_t(from);
        length = to - from;
    };
    cut(r.offset.x, r.extent.width, scene_.across(), scene_.size().width);
    cut(r.offset.y, r.extent.height, scene_.down(), scene_.size().height);
    return r;
}

void Renderer::pushScales(VkPipelineLayout layout) {
    const uint64_t now = uint64_t(small_) << 32 | smallSlots_;
    if (now == scalesTold_) return;
    scalesTold_ = now;
    Scales s;
    if (small_) s.wide[0] = 1 / scene_.across(), s.wide[1] = 1 / scene_.down();
    if (smallSlots_) s.narrow[0] = scene_.across(), s.narrow[1] = scene_.down();
    s.small = smallSlots_;
    put([layout, s](const Vk& vk, VkCommandBuffer c) { vk.CmdPushConstants(c, layout, VK_SHADER_STAGE_ALL_GRAPHICS, SCALES_AT, sizeof s, &s); });
}

// ================ Binding ================

void Renderer::reset() {
    endStreams();
    for (auto& s : stages_) {
        s.code = nullptr;
        for (auto& c : s.constants) c = {};
        for (auto& v : s.views) v = nullptr;
        for (auto& p : s.samplers) p = nullptr;
        s.dirty = true;
    }
    for (auto& set : uavs_)
        for (auto& u : set) u = nullptr;
    for (auto& c : colors_) c = nullptr;
    depth_ = nullptr;
    blend_ = nullptr;
    factor_ = {1, 1, 1, 1};
    sampleMask_ = ~0u;
    depthState_ = nullptr;
    stencilReference_ = 0;
    raster_ = nullptr;
    viewportCount_ = scissorCount_ = 0;
    layout_ = nullptr;
    for (auto& v : vertexBuffers_) v = {};
    vertexSlots_ = 0;
    indexBuffer_ = nullptr;
    topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    for (auto& s : streams_) s = {};
    dirty_ = ALL;
    look_ = true;
}

void Renderer::setShader(Stage stage, ShaderCode* code) {
    auto& s = stages_[int(stage)];
    if (s.code == code) return;
    s.code = code;
    s.dirty = true;
    look_ = true;
    if (stage != Stage::Compute) dirty_ |= PIPELINE;
    if (streaming_) endStreams();
}
void Renderer::setConstants(Stage stage, uint32_t slot, Constants c) {
    auto& s = stages_[int(stage)];
    if (s.constants[slot] == c) return;
    if (c.buffer) c.buffer->stages |= 1u << int(stage);
    s.constants[slot] = std::move(c);
    s.moved = true;
    look_ = true;
}
void Renderer::setView(Stage stage, uint32_t slot, Srv* view) {
    auto& s = stages_[int(stage)];
    if (s.views[slot] == view) return;
    if (view && view->View::resource->buffer()) view->View::resource->buffer()->stages |= 1u << (8 + int(stage));
    s.views[slot] = view;
    s.dirty = true;
    look_ = true;
}
void Renderer::setSampler(Stage stage, uint32_t slot, SamplerState* sampler) {
    auto& known = stages_[int(stage)].samplers[slot];
    if (known == sampler) return;
    known = sampler;
    look_ |= sampler && (sampler->desc.Filter & SMOOTH) != SMOOTH;
    stages_[int(stage)].dirty = true;
}
void Renderer::setUav(bool compute, uint32_t slot, Uav* view, uint32_t count) {
    if (view && view->counter && count != ~0u) {
        Staging s = gpu.stage(4, 4);
        if (s.buffer) {
            memcpy(s.mapped, &count, 4);
            updateBuffer(*view->counter, 0, 4, s);
        }
    }
    auto& known = uavs_[compute][slot];
    if (known == view) return;
    known = view;
    if (compute) stages_[int(Stage::Compute)].dirty = true;
    else
        for (uint32_t i = 0; i < GRAPHICS; i++) stages_[i].dirty = true;
    look_ = true;
}
void Renderer::setTargets(const std::array<Ref<Rtv>, 8>& colors, Ref<Dsv> depth) {
    colors_ = colors;
    depth_ = std::move(depth);
    // Whether depth may be written depends on the view as well.
    dirty_ |= TARGETS | PIPELINE | DEPTH;
}
void Renderer::setBlend(BlendState* state, const std::array<float, 4>& factor, uint32_t mask) {
    if (!(blend_ == state) || mask != sampleMask_) dirty_ |= PIPELINE;
    blend_ = state;
    sampleMask_ = mask;
    factor_ = factor;
    dirty_ |= FACTOR;
}
void Renderer::setDepth(DepthState* state, uint32_t reference) {
    depthState_ = state;
    stencilReference_ = reference;
    dirty_ |= DEPTH;
}
void Renderer::setRaster(RasterState* state) {
    raster_ = state;
    // Whether scissors count is a part of this state.
    dirty_ |= RASTER | PIPELINE | VIEWPORTS;
}
void Renderer::setViewports(uint32_t count, const std::array<D3D11_VIEWPORT, 16>& viewports) {
    viewportCount_ = count;
    viewports_ = viewports;
    dirty_ |= VIEWPORTS;
}
void Renderer::setScissors(uint32_t count, const std::array<D3D11_RECT, 16>& rects) {
    scissorCount_ = count;
    scissors_ = rects;
    dirty_ |= VIEWPORTS;
}
void Renderer::setLayout(InputLayout* layout) {
    layout_ = layout;
    dirty_ |= PIPELINE;
    look_ = true;
}
void Renderer::setVertexBuffer(uint32_t slot, VertexBuffer buffer) {
    if (vertexBuffers_[slot] == buffer) return;
    if (buffer.buffer) buffer.buffer->stages |= 1u << 30;
    vertexBuffers_[slot] = std::move(buffer);
    vertexSlots_ = vertexBuffers_[slot].buffer ? vertexSlots_ | 1u << slot : vertexSlots_ & ~(1u << slot);
    dirty_ |= VERTICES;
    look_ = true;
}
void Renderer::setIndexBuffer(Ref<Buffer> buffer, VkIndexType type, uint32_t offset) {
    if (buffer) buffer->stages |= 1u << 31;
    look_ |= !(indexBuffer_ == buffer.get());
    indexBuffer_ = std::move(buffer);
    indexType_ = type;
    indexOffset_ = offset;
    dirty_ |= INDICES;
}
void Renderer::setTopology(D3D11_PRIMITIVE_TOPOLOGY topology) {
    topology_ = topology;
    dirty_ |= TOPOLOGY | PIPELINE;
}
void Renderer::setStreamTarget(uint32_t slot, Ref<Buffer> buffer, uint32_t offset) {
    endStreams();
    auto& s = streams_[slot];
    s.buffer = std::move(buffer);
    s.fresh = offset != ~0u;
    s.offset = s.fresh ? offset : 0;
    if (s.buffer && !s.buffer->counter) {
        D3D11_BUFFER_DESC count = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
        s.buffer->counter = new Buffer(s.buffer->device(), gpu, count);
        s.buffer->counter->create(nullptr);
    }
    look_ = true;
}

void Renderer::rename(Buffer& buffer, const Slice& slice, bool late) {
    buffer.rename(slice, late);
    for (uint32_t i = 0; i < STAGES; i++)
        stages_[i].moved |= buffer.stages >> i & 1, stages_[i].dirty |= buffer.stages >> (8 + i) & 1;
    if (buffer.stages >> 30 & 1) dirty_ |= VERTICES;
    if (buffer.stages >> 31 & 1) dirty_ |= INDICES;
}

// ================ Passes ================

bool Renderer::attached(const View& view) const {
    if (!inPass_) return false;
    if (passDepth_.get() == &view) return !depthOut_;
    for (auto& c : passColors_)
        if (c.get() == &view) return true;
    return false;
}

void Renderer::needTargets(bool draws) {
    for (auto& c : colors_)
        if (c) need(*c->View::resource, Want::Exact);
    if (depth_) need(*depth_->View::resource, Want::Exact);
    sizePass(draws);
}

Step& Renderer::nextPass() {
    here();
    if (!steps_.back().pass && steps_.back().reel.empty()) steps_.pop_back();
    open_ = uint32_t(steps_.size());
    pass_++;
    Step& p = steps_.emplace_back();
    p.pass = true;
    p.stretch = stretch_;
    return p;
}

void Renderer::beginPass() {
    const ULONGLONG now = GetTickCount64();
    Step& p = nextPass();
    p.timed = timing_;
    p.number = passNumber_++;
    VkExtent2D size = {~0u, ~0u};
    uint32_t layers = ~0u;
    passSamples_ = 1;
    auto add = [&](Attachment& a, View& view, VkExtent2D whole, bool write) {
        for (auto& c : clears_) {
            if (!(c.view == &view)) continue;
            if (c.aspects & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT)) a.load = VK_ATTACHMENT_LOAD_OP_CLEAR;
            if (c.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) a.stencilLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.value = c.value;
            c.aspects = 0;
        }
        attach(a, view, write, small_);
        Resource& r = *view.resource;
        layers = std::min(layers, view.layers);
        size = {std::min(size.width, whole.width), std::min(size.height, whole.height)};
        passSamples_ = r.image()->desc.samples;
        towardsScreen_ |= r.dxgiOwner;
        if (now - r.drawnAt > STEADY_GAP) r.drawnSince = now;
        r.drawnAt = now;
    };
    for (uint32_t i = 0; i < 8; i++) {
        if (!colors_[i]) continue;
        p.count = i + 1;
        add(p.colors[i], *colors_[i], colors_[i]->size, true);
    }
    if (depth_ && !depthOut_) add(p.depth, *depth_, depth_->size, !depth_->readOnly);
    if (size.width == ~0u) {
        auto& l = gpu.caps.properties.limits;
        size = {std::min(16384u, l.maxFramebufferWidth), std::min(16384u, l.maxFramebufferHeight)};
        layers = 1;
        if (raster_ && raster_->desc.ForcedSampleCount > 1) passSamples_ = raster_->desc.ForcedSampleCount;
    }
    std::erase_if(clears_, [](auto& c) {
        if (c.aspects) return false;
        c.view->resource->clearWaits = false;
        return true;
    });
    // Another clear of a different part of the same resource may still be there.
    for (auto& c : clears_) c.view->resource->clearWaits = true;
    p.size = small_ ? scene_.size() : size;
    p.layers = layers;
    p.samples = passSamples_;
    inPass_ = true;
    if (largerIn_ && colors_[0] && colors_[0]->View::resource->image() == largerIn_) {
        // All of it is drawn over, so nothing of what was there has to be fetched.
        p.colors[0].load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        // Kept even if the game's own draws write no colour.
        p.colors[0].written = true;
        put(p.reel, [larger = larger_](const Vk& vk, VkCommandBuffer c) { drawLarger(vk, c, larger); });
        nothingSet();
    }
    largerIn_ = nullptr;
    passColors_ = colors_;
    passDepth_ = depth_;
    doneStages_ |= DRAWING;
    dirty_ &= ~TARGETS;
    startQueries();
}

void Renderer::endPass(bool cut) {
    if (!inPass_) return;
    endStreams();
    stopQueries();
    Step& p = steps_[open_];
    p.each([&](Attachment& a) {
        // Given up by the game, and nothing was drawn since.
        if (a.discarded != p.doings + 1 || a.fate != Attachment::Open) return;
        a.fate = Attachment::Gone;
        if (coversAll(*a.view)) a.view->resource->undefined = true;
    });
    inPass_ = false;
    look_ = true;
    // A chip with nothing to do may as well begin with what there is of the frame.
    if (++passes_ >= 3 && cut && !submitting_ && !towardsScreen_ && clears_.empty() && gpu.completed() + 1 >= gpu.recording) submit();
}

VkClearColorValue Renderer::clearValue(const Format& format, const std::array<float, 4>& color) {
    VkClearColorValue out;
    for (int i = 0; i < 4; i++) {
        if (format.numbers == Format::Unsigned) out.uint32[i] = uint32_t(std::max(0.f, color[i]));
        else if (format.numbers == Format::Signed) out.int32[i] = int32_t(color[i]);
        else out.float32[i] = color[i];
    }
    // The only channel of such a texture is its opacity.
    if (format.swizzle.a == VK_COMPONENT_SWIZZLE_R) out.float32[0] = color[3];
    return out;
}

void Renderer::clearAlone(const PendingClear& c) {
    View& view = *c.view;
    need(*view.resource, Want::Exact);
    if (!view.view) return;
    Image& i = *view.resource->image();
    // As small as that will be which is drawn over it.
    bool small = !i.inFull || scene_.holds(i);
    if (c.aspects == view.format.aspects)
        small = scene_.level() && !order_.over() && scene_.fits(i) && steady(i, GetTickCount64()) && (same(i.little.size, scene_.size()) || i.lessen(scene_.size()));
    if (conflicts(i, true)) barrier();
    Step& p = nextPass();
    const bool color = view.format.aspects & VK_IMAGE_ASPECT_COLOR_BIT;
    Attachment& a = color ? p.colors[0] : p.depth;
    if (c.aspects & (VK_IMAGE_ASPECT_COLOR_BIT | VK_IMAGE_ASPECT_DEPTH_BIT)) a.load = VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (c.aspects & VK_IMAGE_ASPECT_STENCIL_BIT) a.stencilLoad = VK_ATTACHMENT_LOAD_OP_CLEAR;
    a.value = c.value;
    attach(a, view, true, small);
    VkExtent3D size = i.extent(view.mip);
    p.count = color;
    p.size = small ? i.little.size : VkExtent2D{size.width, size.height};
    p.layers = view.layers;
    p.samples = i.desc.samples;
    doneStages_ |= DRAWING;
    look_ = true;
}

void Renderer::flushClears(const Resource* only) {
    if (clears_.empty()) return;
    endPass();
    std::vector<PendingClear> now;
    for (auto& c : clears_)
        if (!only || c.view->resource == only) now.push_back(c);
    std::erase_if(clears_, [&](auto& c) { return !only || c.view->resource == only; });
    for (auto& c : now) c.view->resource->clearWaits = false;
    for (auto& c : now) clearAlone(c);
}

void Renderer::clearColor(Rtv& view, const std::array<float, 4>& color, const std::vector<VkRect2D>* rects) {
    VkClearValue value;
    value.color = clearValue(view.View::format, color);
    if (rects || attached(view)) {
        if (!attached(view)) {
            // A part of something not being drawn into: a pass of its own for it.
            endPass();
            if (view.View::resource->clearWaits) flushClears(view.View::resource.get());
            auto colors = colors_;
            auto depth = depth_;
            setTargets({Ref<Rtv>(&view)}, nullptr);
            needTargets();
            if (conflicts(*view.View::resource, true)) barrier();
            beginPass();
            clearColor(view, color, rects);
            endPass();
            setTargets(colors, depth);
            return;
        }
        VkClearAttachment what = {VK_IMAGE_ASPECT_COLOR_BIT, 0, value};
        while (!(passColors_[what.colorAttachment] == &view)) what.colorAttachment++;
        steps_[open_].colors[what.colorAttachment].written = true;
        std::vector<VkClearRect> where;
        if (rects)
            for (auto& r : *rects) where.push_back({scaled(r), 0, view.layers});
        else where.push_back({scaled({{0, 0}, view.size}), 0, view.layers});
        if (where.empty()) return;
        steps_[open_].doings++;
        put([what, count = uint32_t(where.size()), where = arena_.keep(where.data(), where.size())](const Vk& vk, VkCommandBuffer c) {
            vk.CmdClearAttachments(c, 1, &what, count, where);
        });
        return;
    }
    std::erase_if(clears_, [&](auto& c) { return c.view == static_cast<View*>(&view); });
    clears_.push_back({&view, VK_IMAGE_ASPECT_COLOR_BIT, value});
    view.View::resource->clearWaits = true;
    look_ = true;
}

void Renderer::clearDepth(Dsv& view, VkImageAspectFlags aspects, float depth, uint8_t stencil, const std::vector<VkRect2D>* rects) {
    aspects &= view.View::format.aspects;
    if (!aspects) return;
    VkClearValue value;
    value.depthStencil = {std::clamp(depth, 0.f, 1.f), stencil};
    if (rects || attached(view)) {
        if (!attached(view)) {
            endPass();
            if (view.View::resource->clearWaits) flushClears(view.View::resource.get());
            auto colors = colors_;
            auto old = depth_;
            setTargets({}, &view);
            needTargets();
            if (conflicts(*view.View::resource, true)) barrier();
            beginPass();
            clearDepth(view, aspects, depth, stencil, rects);
            endPass();
            setTargets(colors, old);
            return;
        }
        VkClearAttachment what = {aspects, 0, value};
        steps_[open_].depth.used = steps_[open_].depth.written = true;
        std::vector<VkClearRect> where;
        if (rects)
            for (auto& r : *rects) where.push_back({scaled(r), 0, view.layers});
        else where.push_back({scaled({{0, 0}, view.size}), 0, view.layers});
        if (where.empty()) return;
        steps_[open_].doings++;
        put([what, count = uint32_t(where.size()), where = arena_.keep(where.data(), where.size())](const Vk& vk, VkCommandBuffer c) {
            vk.CmdClearAttachments(c, 1, &what, count, where);
        });
        return;
    }
    // Depth and stencil may be cleared one after the other, to be done at once.
    for (auto& c : clears_) {
        if (!(c.view == static_cast<View*>(&view))) continue;
        if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) c.value.depthStencil.depth = value.depthStencil.depth;
        if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) c.value.depthStencil.stencil = stencil;
        c.aspects |= aspects;
        return;
    }
    clears_.push_back({&view, aspects, value});
    view.View::resource->clearWaits = true;
    look_ = true;
}

// ================ Drawing ================

bool Renderer::stageConflicts(Stage stage, bool mark) {
    auto& s = stages_[int(stage)];
    if (!s.code) return false;
    bool found = false;
    auto look = [&](Resource& r, bool write) {
        if (!mark) touched_.push_back({&r, write});
        // What a pass writes by itself is in order within it.
        if (inPass_ && r.passOf == pass_) {
            if (mark) use(r, write);
            return;
        }
        if (mark) {
            use(r, write);
            if (write && inPass_) r.passOf = pass_;
        } else {
            found |= clashes(r, write);
        }
    };
    for (auto& b : s.code->info.bindings) {
        switch (b.kind) {
        case Binding::Kind::Constants:
            if (auto buffer = s.constants[b.slot].buffer.get()) look(*buffer, false);
            break;
        case Binding::Kind::Texture: case Binding::Kind::TypedBuffer: case Binding::Kind::RawBuffer:
            if (auto view = s.views[b.slot].get()) {
                if (!mark && b.kind == Binding::Kind::Texture) needSampled(*view->View::resource, s, b, stage);
                if (!mark && view->View::resource->clearWaits) flushClears(view->View::resource.get());
                if (Image* i = mark ? nullptr : view->View::resource->image(); i && !i->inFull) {
                    if (!seesLittle(*i, s, b, stage)) grow(*i, b.exact ? "read-texel-by-texel" : b.measured ? "read-and-measured" : "read-sharply");
                    // The mean of samples is taken by the shader, for more pixels than there are.
                    else if (i->desc.samples > 1 && !i->depth && !small_ && aim_.width > i->little.size.width) strange(*i);
                }
                look(*view->View::resource, false);
            }
            break;
        case Binding::Kind::RwTexture: case Binding::Kind::RwTypedBuffer: case Binding::Kind::RwRawBuffer: case Binding::Kind::Counter:
            if (auto view = uavs_[stage == Stage::Compute][b.slot].get()) {
                if (!mark) need(*view->View::resource, Want::Exact);
                if (!mark && view->View::resource->clearWaits) flushClears(view->View::resource.get());
                if (Image* i = mark ? nullptr : view->View::resource->image()) complete(*i);
                Resource* r = b.kind == Binding::Kind::Counter ? view->counter.get() : view->View::resource.get();
                if (r) look(*r, b.writes);
            }
            break;
        default: break;
        }
    }
    return found;
}

bool Renderer::drawConflicts(bool mark) {
    if (mark) {
        for (auto [r, write] : touched_) {
            use(*r, write);
            if (write && inPass_) r->passOf = pass_;
        }
        return false;
    }
    touched_.clear();
    bool found = false;
    auto look = [&](Buffer* b, bool write) {
        if (!b) return;
        touched_.push_back({b, write});
        found |= clashes(*b, write);
    };
    for (uint32_t i = 0; i < GRAPHICS; i++) found |= stageConflicts(Stage(i), false);
    if (layout_)
        for (auto& e : layout_->elements)
            if (Buffer* b = vertexBuffers_[e.slot].buffer.get()) {
                touched_.push_back({b, false});
                found |= clashes(*b, false);
            }
    if (Buffer* b = indexBuffer_.get()) {
        touched_.push_back({b, false});
        found |= clashes(*b, false);
    }
    if (!inPass_) {
        for (auto& c : colors_)
            if (c) found |= conflicts(*c->View::resource, true);
        if (depth_) found |= conflicts(*depth_->View::resource, !depth_->readOnly);
    }
    for (auto& s : streams_) {
        if (!s.buffer) continue;
        if (inPass_ && s.buffer->passOf == pass_) {
            // It is in order within the pass, but is marked anew should the pass end after all.
            touched_.push_back({s.buffer.get(), true});
            if (Buffer* counter = s.buffer->counter.get()) touched_.push_back({counter, true});
            continue;
        }
        look(s.buffer.get(), true);
        look(s.buffer->counter.get(), true);
    }
    return found;
}

Renderer::Depths Renderer::depths() const {
    if (!depth_) return {};
    const DepthState* d = depthState_.get();
    const bool test = d ? d->desc.DepthEnable : true, stencil = d && d->desc.StencilEnable;
    const bool write = test && !depth_->readOnly && (d ? d->desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL : true);
    // One that everything passes does nothing unless it writes.
    return {write || stencil || (test && (d ? d->compare : VK_COMPARE_OP_LESS) != VK_COMPARE_OP_ALWAYS), write || (stencil && !depth_->readOnly)};
}

Pipeline* Renderer::choosePipeline() {
    GraphicsKey key;
    memset(&key, 0, sizeof key);
    for (uint32_t i = 0; i < GRAPHICS; i++) key.stages[i] = stages_[i].code.get();
    auto& geometry = key.stages[int(Stage::Geometry)];
    // A vertex shader handed over as a geometry shader only has its output written down as well.
    if (geometry && geometry->info.stage != Stage::Geometry) {
        key.stages[int(geometry->info.stage)] = geometry;
        geometry = nullptr;
    }
    if (!key.stages[int(Stage::Vertex)]) return nullptr;
    if (!key.stages[int(Stage::Hull)] || !key.stages[int(Stage::Domain)]) key.stages[int(Stage::Hull)] = key.stages[int(Stage::Domain)] = nullptr;
    VkPrimitiveTopology topology = topologyOf(topology_);
    key.topology = topologyClass(topology);
    if ((key.topology == 3) != (key.stages[int(Stage::Hull)] != nullptr)) return nullptr;
    if (key.topology == 3) key.patchSize = uint8_t(topology_ - D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST + 1);
    key.layout = layout_.get();
    key.blend = blend_.get();
    key.sampleMask = sampleMask_;
    auto& pixel = key.stages[int(Stage::Pixel)];
    if (key.blend && key.blend->dualSource && pixel && pixel->dualSource) pixel = pixel->dualSource.get();
    for (uint32_t i = 0; i < 8; i++) key.colors[i] = colors_[i] ? colors_[i]->seenAs : VK_FORMAT_UNDEFINED;
    key.depth = depth_ ? depth_->View::format.vk : VK_FORMAT_UNDEFINED;
    key.samples = uint8_t(passSamples_);
    if (raster_) {
        if (raster_->desc.FillMode == D3D11_FILL_WIREFRAME) key.raster |= GraphicsKey::Wireframe;
        if (!raster_->desc.DepthClipEnable) key.raster |= GraphicsKey::NoDepthClip;
    }
    shorter_ = false;
    if (variant_ && pixel == stages_[int(Stage::Pixel)].code.get()) {
        GraphicsKey shorter = key;
        shorter.stages[int(Stage::Pixel)] = variant_;
        if (Pipeline* p = pipelines_.whenReady(shorter)) {
            shorter_ = true;
            return p;
        }
    }
    return pipelines_.graphics(key);
}

void Renderer::setState() {
    if (dirty_ & VIEWPORTS) {
        VkViewport viewports[16];
        VkRect2D scissors[16];
        uint32_t count = std::clamp(viewportCount_, 1u, gpu.caps.features.multiViewport ? 16u : 1u);
        bool cut = raster_ && raster_->desc.ScissorEnable;
        for (uint32_t i = 0; i < count; i++) {
            D3D11_VIEWPORT none = {0, 0, 1, 1, 0, 1};
            viewports[i] = flipped(i < viewportCount_ ? viewports_[i] : none);
            D3D11_RECT r = {0, 0, 32767, 32767};
            if (!viewportCount_) r = {};
            else if (cut) r = i < scissorCount_ ? scissors_[i] : D3D11_RECT{};
            r.left = std::max<LONG>(r.left, 0);
            r.top = std::max<LONG>(r.top, 0);
            scissors[i] = scaled({{r.left, r.top}, {uint32_t(std::max<LONG>(0, r.right - r.left)), uint32_t(std::max<LONG>(0, r.bottom - r.top))}});
            if (!small_) continue;
            viewports[i].x *= scene_.across();
            viewports[i].width *= scene_.across();
            viewports[i].y *= scene_.down();
            viewports[i].height *= scene_.down();
        }
        put([count, v = arena_.keep(viewports, count), s = arena_.keep(scissors, count)](const Vk& vk, VkCommandBuffer c) {
            vk.CmdSetViewportWithCount(c, count, v);
            vk.CmdSetScissorWithCount(c, count, s);
        });
    }
    if (dirty_ & RASTER) {
        D3D11_RASTERIZER_DESC2 plain = {};
        plain.CullMode = D3D11_CULL_BACK;
        auto& d = raster_ ? raster_->desc : plain;
        const VkCullModeFlags cull = d.CullMode == D3D11_CULL_NONE ? VK_CULL_MODE_NONE : d.CullMode == D3D11_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
        const VkFrontFace front = d.FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        put([cull, front, constant = float(d.DepthBias), most = gpu.caps.features.depthBiasClamp ? d.DepthBiasClamp : 0.f,
             // From one of fewer pixels to the next it is further down the slope.
             slope = d.SlopeScaledDepthBias * (small_ ? scene_.down() : 1.f)](
                const Vk& vk, VkCommandBuffer c) {
            vk.CmdSetCullMode(c, cull);
            vk.CmdSetFrontFace(c, front);
            vk.CmdSetDepthBiasEnable(c, constant != 0 || slope != 0);
            vk.CmdSetDepthBias(c, constant, most, slope);
        });
    }
    if (dirty_ & DEPTH) {
        const DepthState* d = depthState_.get();
        const bool test = d ? d->desc.DepthEnable : true, stencil = d && d->desc.StencilEnable, only = depth_ && depth_->readOnly;
        const bool write = test && !only && (d ? d->desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL : true);
        depths_ = depths();
        const VkStencilOpState keep = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xFF, 0xFF, 0};
        VkStencilOpState front = stencil ? d->front : keep, back = stencil ? d->back : keep;
        if (only) front.writeMask = back.writeMask = 0;
        put([test, write, stencil, front, back, compare = d ? d->compare : VK_COMPARE_OP_LESS, reference = stencilReference_ & 0xFF](const Vk& vk, VkCommandBuffer c) {
            vk.CmdSetDepthTestEnable(c, test);
            vk.CmdSetDepthWriteEnable(c, write);
            vk.CmdSetDepthCompareOp(c, compare);
            vk.CmdSetStencilTestEnable(c, stencil);
            for (int i = 0; i < 2; i++) {
                auto face = i ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
                auto& s = i ? back : front;
                vk.CmdSetStencilOp(c, face, s.failOp, s.passOp, s.depthFailOp, s.compareOp);
                vk.CmdSetStencilCompareMask(c, face, s.compareMask);
                vk.CmdSetStencilWriteMask(c, face, s.writeMask);
            }
            vk.CmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, reference);
        });
    }
    if (dirty_ & FACTOR) put([factor = factor_](const Vk& vk, VkCommandBuffer c) { vk.CmdSetBlendConstants(c, factor.data()); });
    if (dirty_ & TOPOLOGY)
        put([t = topologyOf(topology_)](const Vk& vk, VkCommandBuffer c) {
            vk.CmdSetPrimitiveTopology(c, t);
            vk.CmdSetPrimitiveRestartEnable(c, strip(t));
        });
}

bool Renderer::prepareDraw(bool indexed, uint32_t corners, uint32_t instances) {
    if (gpu.lost) return false;
    meter::count(meter::Draws);
    if ((dirty_ & TARGETS) && inPass_) {
        bool same = passDepth_ == depth_.get();
        for (size_t i = 0; i < 8; i++) same &= passColors_[i] == colors_[i].get();
        if (same) dirty_ &= ~TARGETS;
        else endPass();
    }
    if (indexed && !indexBuffer_) return false;
    place(corners, instances);
    if (inPass_ && depthOut_ && depths().act) endPass();
    // Looked at only when something could have changed; else every draw would go through all of it.
    if (look_ || !inPass_) {
        if (!clears_.empty()) {
            // A clear of what is about to be drawn into becomes the start of the pass, all others are done now.
            std::vector<const Resource*> others;
            for (auto& c : clears_) {
                bool target = c.view == static_cast<View*>(depth_.get());
                for (auto& t : colors_) target |= c.view == static_cast<View*>(t.get());
                bool same = false;
                if (!target) {
                    for (auto& t : colors_) same |= t && t->View::resource == c.view->resource.get();
                    same |= depth_ && depth_->View::resource == c.view->resource.get();
                }
                if (same) others.push_back(c.view->resource.get());
            }
            for (auto r : others) flushClears(r);
        }
        if (small_ && inPass_ && !fitsPass()) endPass();
        if (!inPass_) needTargets(true);
        if (drawConflicts(false)) barrier();
    }
    if (!inPass_) {
        // Often a new pass begins where a frame can be cut for the chip to start on it.
        beginPass();
        dirty_ |= PIPELINE;
        look_ = true;
    }
    if (look_) {
        drawConflicts(true);
        look_ = false;
    }
    if (startCounts_) startQueries();

    // One that is only right with certain numbers is asked about each time: a game may write new ones where they are.
    if (const auto& s = stages_[int(Stage::Pixel)]; variant_ || s.dirty || s.moved || dirty_ & PIPELINE)
        if (ShaderCode* variant = chooseVariant(); variant != std::exchange(variant_, variant)) dirty_ |= PIPELINE;
    if (dirty_ & PIPELINE) {
        pipeline_ = choosePipeline();
        if (!pipeline_) return false;
        colorWrites_ = 0;
        for (uint32_t i = 0; i < 8; i++)
            if (colors_[i] && stages_[int(Stage::Pixel)].code && (!blend_ || blend_->targets[i].colorWriteMask)) colorWrites_ |= 1u << i;
    } else if (!pipeline_) {
        return false;
    }
    if (VkPipeline handle = pipeline_->handle; handle != bound_ || computeBound_) {
        put([handle](const Vk& vk, VkCommandBuffer c) { vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, handle); });
        bound_ = handle;
        computeBound_ = false;
    }
    setState();
    uint32_t bind = 0;
    for (uint32_t i = 0; i < GRAPHICS; i++)
        if ((stages_[i].dirty || stages_[i].moved) && chooseSet(Stage(i))) bind |= 1u << i;
    const PipelineLayout& layout = *pipeline_->layout;
    if (&layout != boundLayout_) {
        // Behind the first set that is another kind nothing stays bound.
        bool same = boundLayout_ && boundLayout_->independent == layout.independent;
        for (uint32_t i = 0; i < GRAPHICS; i++) {
            same = same && boundLayout_->sets[i] == layout.sets[i];
            if (!same) bind |= 1u << i;
        }
        boundLayout_ = &layout;
    }
    for (uint32_t i = 0; i < GRAPHICS; i++)
        if (!layout.sets[i] || !stages_[i].set) bind &= ~(1u << i);
    if (bind) bindSets(bind, layout.handle);
    if (push_) {
        push_ = false;
        for (uint32_t i = 0; i < GRAPHICS; i++)
            if (stages_[i].set) pushStarts(Stage(i), layout.handle);
    }
    pushScales(layout.handle);
    if (dirty_ & (VERTICES | PIPELINE)) {
        VkBuffer buffers[32];
        VkDeviceSize offsets[32], sizes[32], strides[32];
        const uint32_t count = vertexSlots_ ? 32 - uint32_t(__builtin_clz(vertexSlots_)) : 0;
        for (uint32_t i = 0; i < std::max(count, 1u); i++) {
            auto& v = vertexBuffers_[i];
            // The last one stands in for whatever the shader reads and nothing provides.
            bool there = v.buffer && v.offset < v.buffer->desc.ByteWidth;
            buffers[i] = there ? v.buffer->slice.buffer : zeros_;
            offsets[i] = there ? v.buffer->slice.offset + v.offset : 0;
            sizes[i] = there ? v.buffer->desc.ByteWidth - v.offset : ZEROS;
            strides[i] = there ? v.stride : 0;
        }
        const uint32_t n = std::max(count, 1u);
        put([n, b = arena_.keep(buffers, n), o = arena_.keep(offsets, n), l = arena_.keep(sizes, n), s = arena_.keep(strides, n)](const Vk& vk, VkCommandBuffer c) {
            vk.CmdBindVertexBuffers2(c, 0, n, b, o, l, s);
        });
        if (count < 32 && !zerosBound_)
            put([zeros = zeros_](const Vk& vk, VkCommandBuffer c) {
                VkDeviceSize none = 0, size = ZEROS;
                vk.CmdBindVertexBuffers2(c, 31, 1, &zeros, &none, &size, &none);
            });
        zerosBound_ = count < 32;
    }
    if (indexed && (dirty_ & INDICES)) {
        // Told how long it is, the chip reads nothing of what lies behind it.
        const uint32_t start = std::min(indexOffset_, indexBuffer_->desc.ByteWidth), unit = indexType_ == VK_INDEX_TYPE_UINT32 ? 4 : 2;
        const VkDeviceSize size = (indexBuffer_->desc.ByteWidth - start) / unit * unit;
        put([b = indexBuffer_->slice.buffer, at = indexBuffer_->slice.offset + start, size, type = indexType_, sized = gpu.caps.maintenance5](const Vk& vk, VkCommandBuffer c) {
            if (sized && vk.CmdBindIndexBuffer2KHR) vk.CmdBindIndexBuffer2KHR(c, b, at, size, type);
            else vk.CmdBindIndexBuffer(c, b, at, type);
        });
    }
    uint32_t keep = indexed ? 0 : dirty_ & INDICES;
    dirty_ = keep;
    if (!streaming_) beginStreams();
    if (shorter_) meter::count(meter::Shorter);
    Step& p = steps_[open_];
    p.draws++;
    p.doings++;
    p.depth.used |= depths_.act;
    p.depth.written |= depths_.write;
    for (uint32_t left = colorWrites_; left; left &= left - 1) p.colors[__builtin_ctz(left)].written = true;
    if (p.timed && p.draws <= NOTED) note(p);
    if (watchNext_) beginWatch();
    if (asking_) beginAsk(corners * instances);
    return true;
}

// As "instructions+looks", with "=" behind what does no more than copy a texture: one look, next to nothing
// worked out of it and nothing mixed with what was there. Passes like that are what there may be to save.
void Renderer::note(Step& p) {
    ShaderCode* code = stages_[int(Stage::Pixel)].code.get();
    if (!code) return;
    const ShaderCost& cost = costOf(*code);
    const bool mixes = blend_ && blend_->targets[0].blendEnable;
    if (!p.note.empty()) p.note += "/";
    p.note += std::to_string(cost.instructions) + "+" + std::to_string(cost.looks);
    if (cost.looks == 1 && cost.instructions <= 2 && !mixes) p.note += "=";
}

void Renderer::draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance) {
    if (!vertices || !instances || inVain({vertices, firstVertex, 0, instances, firstInstance, false}) || !prepareDraw(false, vertices, instances)) return;
    put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdDraw(c, vertices, instances, firstVertex, firstInstance); });
    drawn();
}
void Renderer::drawIndexed(uint32_t indices, uint32_t instances, uint32_t firstIndex, int32_t base, uint32_t firstInstance) {
    if (!indices || !instances || inVain({indices, firstIndex, base, instances, firstInstance, true}) || !prepareDraw(true, indices, instances)) return;
    put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdDrawIndexed(c, indices, instances, firstIndex, base, firstInstance); });
    drawn();
}
void Renderer::drawIndirect(Buffer& arguments, uint32_t offset, bool indexed) {
    if (clashes(arguments, false)) barrier();
    vain_ = nullptr;   // what is set now is not looked at here
    if (!prepareDraw(indexed, 0, 1)) return;
    use(arguments, false);
    put([indexed, b = arguments.slice.buffer, at = arguments.slice.offset + offset](const Vk& vk, VkCommandBuffer c) {
        if (indexed) vk.CmdDrawIndexedIndirect(c, b, at, 1, 0);
        else vk.CmdDrawIndirect(c, b, at, 1, 0);
    });
    drawn();
}
void Renderer::drawAuto() {
    auto& v = vertexBuffers_[0];
    if (!v.buffer || !v.buffer->counter || !v.stride || !gpu.vk.CmdDrawIndirectByteCountEXT) return;
    Ref<Buffer> counter = v.buffer->counter;
    if (clashes(*counter, false)) barrier();
    vain_ = nullptr;
    if (!prepareDraw(false, 0, 1)) return;
    use(*counter, false);
    put([b = counter->slice.buffer, at = counter->slice.offset, start = v.offset, stride = v.stride](const Vk& vk, VkCommandBuffer c) {
        vk.CmdDrawIndirectByteCountEXT(c, 1, 0, b, at, start, stride);
    });
    drawn();
}

bool Renderer::prepareDispatch() {
    auto& s = stages_[int(Stage::Compute)];
    if (!s.code || gpu.lost) return false;
    meter::count(meter::Dispatches);
    endPass();
    here();
    touched_.clear();
    if (stageConflicts(Stage::Compute, false)) barrier();
    stageConflicts(Stage::Compute, true);
    VkPipeline pipeline = pipelines_.compute(*s.code);
    if (!pipeline) return false;
    if (pipeline != bound_ || !computeBound_) {
        put([pipeline](const Vk& vk, VkCommandBuffer c) { vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline); });
        bound_ = pipeline;
        computeBound_ = true;
    }
    const bool another = (s.dirty || s.moved) && chooseSet(Stage::Compute);
    if (s.set && (another || boundCompute_ != s.code->layout)) {
        put([layout = s.code->computeLayout, set = s.set, n = s.code->moving, offsets = arena_.keep(s.offsets, s.code->moving)](const Vk& vk, VkCommandBuffer c) {
            vk.CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, n, offsets);
        });
        boundCompute_ = s.code->layout;
    }
    if (s.set) pushStarts(Stage::Compute, s.code->computeLayout);
    doneStages_ |= COMPUTING;
    // Its push constants lie over those for drawing.
    look_ = true;
    return true;
}
void Renderer::dispatch(uint32_t x, uint32_t y, uint32_t z) {
    if (x && y && z && prepareDispatch()) put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdDispatch(c, x, y, z); });
}
void Renderer::dispatchIndirect(Buffer& arguments, uint32_t offset) {
    if (conflicts(arguments, false)) barrier();
    if (!prepareDispatch()) return;
    use(arguments, false);
    put([b = arguments.slice.buffer, at = arguments.slice.offset + offset](const Vk& vk, VkCommandBuffer c) { vk.CmdDispatchIndirect(c, b, at); });
}

// ================ Descriptors ================

// Where numbers are. If the place [moves] it is no part of what is told, and returned.
uint32_t Renderer::numbers(const StageState& s, const Binding& b, bool moves, Told& t) const {
    auto& c = s.constants[b.slot];
    const VkDeviceSize start = VkDeviceSize(c.first) * 16;
    uint64_t serial = 0;
    if (!c.buffer || start >= c.buffer->desc.ByteWidth) {
        t.buffer = {zeros_, 0, std::min<VkDeviceSize>(b.size, ZEROS)};
    } else {
        const Slice& at = c.buffer->slice;
        const VkDeviceSize size = std::min<VkDeviceSize>(alignUp<VkDeviceSize>(c.buffer->desc.ByteWidth, 16) - start, VkDeviceSize(c.count) * 16);
        t.buffer = {at.buffer, at.offset + start, std::min<VkDeviceSize>({size, b.size, 65536})};
        serial = at.serial;
    }
    const uint32_t offset = moves ? uint32_t(t.buffer.offset) : 0;
    t.buffer.offset -= offset;
    t.words[0] = serial << 32 | t.buffer.range;
    t.words[1] = t.buffer.offset;
    return offset;
}

static bool mayHalve(const Binding& b) { return b.kind == Binding::Kind::Texture && b.samplers && !b.exact && !b.measured && !b.leveled; }

// With which samplers textures are looked at that have a mip the game knows nothing of, where nothing else
// that is looked at with them would change.
uint32_t Renderer::halving(const StageState& s, const std::vector<Binding>& bindings) const {
    uint32_t unfit = 0, with = 0;
    bool any = false;
    for (auto& b : bindings) {
        if (b.kind != Binding::Kind::Texture || !s.views[b.slot]) continue;
        any |= s.views[b.slot]->more && mayHalve(b);
        if (s.views[b.slot]->mips > 1) unfit |= b.samplers;
    }
    if (!any) return 0;
    for (uint32_t k = 0; k < 16; k++)
        if (!s.samplers[k] || !s.samplers[k]->halving) unfit |= 1u << k;
    for (auto& b : bindings)
        if (mayHalve(b) && s.views[b.slot] && s.views[b.slot]->more && !(b.samplers & unfit)) with |= b.samplers;
    return with;
}

void Renderer::tell(const StageState& s, Stage stage, const Binding& b, Told& t, uint32_t* starts, uint32_t halving) {
    auto buffer = [&](uint64_t serial) {
        t.words[0] = serial << 32 | t.buffer.range;
        t.words[1] = t.buffer.offset;
    };
    // Raw words of a buffer, from a border the chip accepts; the shader is told how far to go on.
    auto words = [&](const View& v) {
        const Slice& slice = v.resource->buffer()->slice;
        const VkDeviceSize alignment = std::max<VkDeviceSize>(1, gpu.caps.properties.limits.minStorageBufferOffsetAlignment);
        const VkDeviceSize at = slice.offset + v.start, start = at / alignment * alignment;
        t.buffer = {slice.buffer, start, std::min<VkDeviceSize>(at + v.bytes - start, gpu.caps.properties.limits.maxStorageBufferRange)};
        buffer(slice.serial);
        if (b.offsetIndex != 255) starts[b.offsetIndex / 4] |= uint32_t((at - start) / 4) << (b.offsetIndex % 4 * 8);
    };
    auto image = [&](View* v) {
        if (const Image* i = v ? v->resource->image() : nullptr; i && b.kind == Binding::Kind::Texture && seesLittle(*i, s, b, stage) && v->small()) {
            t.image = {VK_NULL_HANDLE, v->small(), VK_IMAGE_LAYOUT_GENERAL};
            t.words[0] = v->littleSerial;
            t.words[1] = 1;
            if (b.exact || b.measured) smallSlots_ |= 1u << b.slot;
            return;
        }
        const bool there = v && v->view, more = there && v->more && mayHalve(b) && !(b.samplers & ~halving);
        t.image = {VK_NULL_HANDLE, more ? v->more : there ? v->view : missingImage(b.dim, b.returnType), VK_IMAGE_LAYOUT_GENERAL};
        t.words[0] = more ? v->moreSerial : there ? v->serial : uint64_t(b.dim) << 8 | b.returnType;
        t.words[1] = there;
    };
    auto texels = [&](View* v) {
        const View::Texels* there = v && !v->raw && v->resource->buffer() ? v->texels(v->resource->buffer()->slice) : nullptr;
        t.texels = there ? there->view : missingTexels(b.returnType);
        t.words[0] = there ? there->serial : b.returnType;
        t.words[1] = there != nullptr;
    };
    View* const seen = b.kind == Binding::Kind::Texture || b.kind == Binding::Kind::TypedBuffer || b.kind == Binding::Kind::RawBuffer ? s.views[b.slot].get() : nullptr;
    Uav* const open = b.kind >= Binding::Kind::RwTexture ? uavs_[stage == Stage::Compute][b.slot].get() : nullptr;
    switch (b.kind) {
    case Binding::Kind::Constants: break;
    case Binding::Kind::Sampler: {
        const SamplerState* sampler = s.samplers[b.slot].get();
        const bool half = halving >> b.slot & 1;
        t.image = {!sampler ? plainSampler_ : half ? sampler->halving : sampler->handle, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        t.words[0] = !sampler ? 0 : half ? sampler->halvingSerial : sampler->serial;
        t.words[1] = 0;
        break;
    }
    case Binding::Kind::Texture: image(seen); break;
    case Binding::Kind::TypedBuffer: texels(seen); break;
    case Binding::Kind::RawBuffer:
        if (seen && seen->resource->buffer()) return words(*seen);
        t.buffer = {zeros_, 0, 256};
        buffer(0);
        break;
    case Binding::Kind::RwTexture: image(open); break;
    case Binding::Kind::RwTypedBuffer: texels(open); break;
    case Binding::Kind::RwRawBuffer:
        if (open && open->View::resource->buffer()) return words(*open);
        t.buffer = {zeros_, ZEROS - 256, 256};
        buffer(0);
        break;
    case Binding::Kind::Counter:
        if (open && open->counter) {
            const Slice& at = open->counter->slice;
            t.buffer = {at.buffer, at.offset, 16};
            buffer(at.serial);
        } else {
            t.buffer = {zeros_, ZEROS - 256, 16};
            buffer(0);
        }
        break;
    }
}

bool Renderer::chooseSet(Stage stage) {
    auto& s = stages_[int(stage)];
    const bool all = s.dirty || !s.set;
    s.dirty = s.moved = false;
    ShaderCode* code = s.code.get();
    // A vertex shader in the place of a geometry shader has the set of a vertex shader.
    if (!code || code->info.stage != stage || code->info.bindings.empty()) {
        s.set = VK_NULL_HANDLE;
        return false;
    }
    auto& bindings = code->info.bindings;
    const size_t count = std::min(bindings.size(), MOST_BINDINGS);
    bool moved = false;
    if (!all) {
        // By far the most common: the same textures and other numbers.
        bool same = true;
        for (uint32_t k = 0; k < code->constants.size() && same; k++) {
            Told t;
            const uint32_t at = code->constants[k], offset = numbers(s, bindings[at], k < code->moving, t);
            same = !memcmp(t.words, &s.words[at * 2], sizeof t.words);
            if (k >= code->moving || s.offsets[k] == offset) continue;
            s.offsets[k] = offset;
            moved = true;
        }
        if (same) return moved;
    }
    if (stage == Stage::Pixel) smallSlots_ = 0;
    Told told[MOST_BINDINGS];
    uint32_t starts[STARTS] = {}, k = 0;
    const uint32_t halved = stage == Stage::Pixel ? halving(s, bindings) : 0;
    for (size_t i = 0; i < count; i++) {
        if (bindings[i].kind == Binding::Kind::Constants) {
            const bool moves = k < code->moving;
            const uint32_t offset = numbers(s, bindings[i], moves, told[i]);
            if (moves && std::exchange(s.offsets[k], offset) != offset) moved = true;
            k++;
        } else {
            tell(s, stage, bindings[i], told[i], starts, halved);
        }
        memcpy(&s.words[i * 2], told[i].words, sizeof told[i].words);
    }
    if (memcmp(s.starts, starts, sizeof starts)) {
        memcpy(s.starts, starts, sizeof starts);
        push_ = true;
    }
    bool fresh = false;
    const VkDescriptorSet before = std::exchange(s.set, sets_.find(code->layout, s.words, count * 2, fresh));
    if (!s.set) return false;
    if (fresh) {
        VkWriteDescriptorSet writes[MOST_BINDINGS];
        for (size_t i = 0; i < count; i++) {
            auto& w = writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = s.set;
            w.dstBinding = uint32_t(i);
            w.descriptorCount = 1;
            w.descriptorType = code->kinds[i];
            w.pBufferInfo = &told[i].buffer;
            w.pImageInfo = &told[i].image;
            w.pTexelBufferView = &told[i].texels;
        }
        gpu.vk.UpdateDescriptorSets(gpu.device, uint32_t(count), writes, 0, nullptr);
    }
    return moved || s.set != before;
}

void Renderer::bindSets(uint32_t stages, VkPipelineLayout layout) {
    // Those next to each other in one go: the driver has as much to do for one as for all of them.
    for (uint32_t i = 0; i < GRAPHICS; i++) {
        VkDescriptorSet sets[GRAPHICS];
        uint32_t offsets[GRAPHICS * MOST_MOVING], n = 0, m = 0;
        const uint32_t first = i;
        for (; i < GRAPHICS && (stages >> i & 1); i++) {
            auto& s = stages_[i];
            sets[n++] = s.set;
            for (uint32_t k = 0; k < s.code->moving; k++) offsets[m++] = s.offsets[k];
        }
        if (!n) continue;
        put([layout, first, n, m, sets = arena_.keep(sets, n), offsets = arena_.keep(offsets, m)](const Vk& vk, VkCommandBuffer c) {
            vk.CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, first, n, sets, m, offsets);
        });
    }
}

void Renderer::pushStarts(Stage stage, VkPipelineLayout layout) {
    const auto& s = stages_[int(stage)];
    uint32_t* known = &pushed_[size_t(stage) * STARTS];
    if (gpu.caps.properties.limits.minStorageBufferOffsetAlignment <= 4 || !memcmp(known, s.starts, sizeof s.starts)) return;
    memcpy(known, s.starts, sizeof s.starts);
    const bool compute = stage == Stage::Compute;
    std::array<uint32_t, STARTS> starts;
    memcpy(starts.data(), s.starts, sizeof s.starts);
    put([layout, starts, push = VkShaderStageFlags(compute ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_ALL_GRAPHICS),
         at = compute ? 0 : uint32_t(stage) * PUSH_BYTES_PER_STAGE](const Vk& vk, VkCommandBuffer c) {
        vk.CmdPushConstants(c, layout, push, at, uint32_t(sizeof starts), starts.data());
    });
    // The two kinds of work share these bytes.
    if (compute) std::fill_n(pushed_.begin(), GRAPHICS * starts.size(), ~0u), push_ = true, scalesTold_ = ~0ull;
    else std::fill_n(pushed_.begin() + int(Stage::Compute) * starts.size(), starts.size(), ~0u);
}

VkImageView Renderer::missingImage(Dim dim, uint8_t returnType) {
    auto& m = missing_[uint32_t(dim) << 8 | returnType];
    if (m.view) return m.view;
    VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    bool one = dim == DIM_1D || dim == DIM_1D_ARRAY, volume = dim == DIM_3D, cube = dim == DIM_CUBE || dim == DIM_CUBE_ARRAY;
    bool samples = dim == DIM_2DMS || dim == DIM_2DMS_ARRAY;
    info.imageType = one ? VK_IMAGE_TYPE_1D : volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = returnType == 3 ? VK_FORMAT_R32_SINT : returnType == 4 ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SFLOAT;
    info.extent = {1, 1, 1};
    info.mipLevels = 1;
    info.arrayLayers = cube ? 6 : 1;
    info.samples = samples ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (samples ? 0 : VK_IMAGE_USAGE_STORAGE_BIT);
    info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    if (gpu.vk.CreateImage(gpu.device, &info, nullptr, &m.image) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkImageMemoryRequirementsInfo2 which = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, nullptr, m.image};
    VkMemoryRequirements2 needs = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    gpu.vk.GetImageMemoryRequirements2(gpu.device, &which, &needs);
    if (!gpu.allocate(needs.memoryRequirements, Use::Image, false, VK_NULL_HANDLE, m.memory)) return VK_NULL_HANDLE;
    gpu.vk.BindImageMemory(gpu.device, m.image, m.memory.memory, m.memory.offset);
    gpu.early([&](VkCommandBuffer c) {
        VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = m.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = 1;
        d.pImageMemoryBarriers = &b;
        gpu.vk.CmdPipelineBarrier2(c, &d);
        VkClearColorValue zero = {};
        gpu.vk.CmdClearColorImage(c, m.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &b.subresourceRange);
    });
    static const VkImageViewType types[] = {
        VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D,
        VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
    };
    VkImageViewCreateInfo view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = m.image;
    view.viewType = types[std::min<uint32_t>(dim, 10)];
    view.format = info.format;
    // Nothing at all is there, not even opacity.
    if (samples) view.components = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO};
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
    gpu.vk.CreateImageView(gpu.device, &view, nullptr, &m.view);
    return m.view;
}

VkBufferView Renderer::missingTexels(uint8_t returnType) {
    auto& v = missingTexels_[returnType];
    if (v) return v;
    VkBufferViewCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    info.buffer = zeros_;
    info.format = returnType == 3 ? VK_FORMAT_R32_SINT : returnType == 4 ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SFLOAT;
    info.range = 256;
    gpu.vk.CreateBufferView(gpu.device, &info, nullptr, &v);
    return v;
}

// ================ Stream output ================

void Renderer::beginStreams() {
    ShaderCode* last = nullptr;
    for (Stage s : {Stage::Vertex, Stage::Domain, Stage::Geometry})
        if (auto c = stages_[int(s)].code.get()) last = c;
    if (!last || !last->info.streamOutput || !gpu.vk.CmdBeginTransformFeedbackEXT) return;
    std::array<VkBuffer, 4> counters = {};
    std::array<VkDeviceSize, 4> counterOffsets = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < 4; i++) {
        auto& s = streams_[i];
        VkBuffer buffer = s.buffer ? s.buffer->slice.buffer : zeros_;
        VkDeviceSize offset = s.buffer ? s.buffer->slice.offset + s.offset : 0;
        VkDeviceSize size = s.buffer ? s.buffer->desc.ByteWidth - std::min(s.offset, s.buffer->desc.ByteWidth) : 256;
        if (!s.buffer) continue;
        count = i + 1;
        put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdBindTransformFeedbackBuffersEXT(c, i, 1, &buffer, &offset, &size); });
        if (!s.fresh) {
            counters[i] = s.buffer->counter->slice.buffer;
            counterOffsets[i] = s.buffer->counter->slice.offset;
        }
    }
    if (!count) return;
    put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdBeginTransformFeedbackEXT(c, 0, count, counters.data(), counterOffsets.data()); });
    streaming_ = true;
}

void Renderer::endStreams() {
    if (!streaming_) return;
    std::array<VkBuffer, 4> counters = {};
    std::array<VkDeviceSize, 4> offsets = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < 4; i++) {
        auto& s = streams_[i];
        if (!s.buffer) continue;
        count = i + 1;
        counters[i] = s.buffer->counter->slice.buffer;
        offsets[i] = s.buffer->counter->slice.offset;
        s.fresh = false;
    }
    put([=](const Vk& vk, VkCommandBuffer c) { vk.CmdEndTransformFeedbackEXT(c, 0, count, counters.data(), offsets.data()); });
    streaming_ = false;
}

// ================ Queries ================

// A query begins and ends in the middle of a pass: to begin a new pass for each would make a phone
// carry the whole picture to memory and back.
void Renderer::startQueries() {
    startCounts_ = false;
    for (auto& q : active_) {
        auto kind = q->kind();
        uint32_t stream = q->stream();
        if (std::any_of(counts_.begin(), counts_.end(), [&](auto& c) { return c.kind == kind && c.stream == stream; })) continue;
        if (kind == QueryPools::Stream && !gpu.vk.CmdBeginQueryIndexedEXT) continue;
        auto slot = queryPools_.take(kind);
        if (!slot) continue;
        if (kind == QueryPools::Stream) {
            put([s = *slot, stream](const Vk& vk, VkCommandBuffer c) { vk.CmdBeginQueryIndexedEXT(c, s.pool, s.index, 0, stream); });
        } else {
            bool precise = gpu.caps.features.occlusionQueryPrecise &&
                           std::any_of(active_.begin(), active_.end(), [&](auto& a) { return a->kind() == kind && a->precise(); });
            put([s = *slot, how = precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0](const Vk& vk, VkCommandBuffer c) { vk.CmdBeginQuery(c, s.pool, s.index, VkQueryControlFlags(how)); });
        }
        counts_.push_back({kind, stream, std::move(slot)});
    }
}

void Renderer::stopCount(size_t index) {
    Count c = std::move(counts_[index]);
    counts_.erase(counts_.begin() + ptrdiff_t(index));
    put([s = *c.slot, streams = c.kind == QueryPools::Stream, stream = c.stream](const Vk& vk, VkCommandBuffer to) {
        if (streams) vk.CmdEndQueryIndexedEXT(to, s.pool, s.index, stream);
        else vk.CmdEndQuery(to, s.pool, s.index);
    });
    for (auto& q : active_) {
        if (q->kind() != c.kind || q->stream() != c.stream) continue;
        Guard guard(q->lock);
        q->slots.push_back({c.slot, small_ && c.kind == QueryPools::Occlusion ? 1 / (scene_.across() * scene_.down()) : 1});
        q->submission = gpu.recording;
    }
    startCounts_ = true;
}

void Renderer::stopQueries() {
    while (!counts_.empty()) stopCount(counts_.size() - 1);
    startCounts_ = !active_.empty();
}

void Renderer::beginQuery(Query& query) {
    if (!query.spans()) return;
    for (size_t i = 0; i < counts_.size(); i++) {
        if (counts_[i].kind != query.kind() || counts_[i].stream != query.stream()) continue;
        stopCount(i);
        break;
    }
    {
        Guard guard(query.lock);
        query.slots.clear();
    }
    active_.push_back(&query);
    startCounts_ = true;
}

void Renderer::endQuery(Query& query) {
    if (query.spans()) {
        for (size_t i = 0; i < active_.size(); i++) {
            if (!(active_[i] == &query)) continue;
            for (size_t c = 0; c < counts_.size(); c++) {
                if (counts_[c].kind != query.kind() || counts_[c].stream != query.stream()) continue;
                stopCount(c);
                break;
            }
            active_.erase(active_.begin() + ptrdiff_t(i));
            startCounts_ = !active_.empty();
            break;
        }
    } else if (query.desc.Query == D3D11_QUERY_TIMESTAMP) {
        auto slot = queryPools_.take(QueryPools::Timestamp);
        if (slot) put([s = *slot](const Vk& vk, VkCommandBuffer c) { vk.CmdWriteTimestamp2(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s.pool, s.index); });
        Guard guard(query.lock);
        query.slots.clear();
        if (slot) query.slots.push_back({std::move(slot)});
    }
    {
        Guard guard(query.lock);
        // With nothing recorded since the last submission there is nothing to wait for but that one.
        query.submission = started_ ? gpu.recording.load() : gpu.recording - 1;
    }
    query.done++;
}

// ================ Copies ================

void Renderer::betweenCopies(const Vk& vk, VkCommandBuffer c) {
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers = &b;
    vk.CmdPipelineBarrier2(c, &d);
}

void Renderer::updateBuffer(Buffer& buffer, uint32_t offset, uint32_t size, const Staging& from) {
    chipWrites(buffer);
    VkBufferCopy region = {from.offset, buffer.slice.offset + offset, size};
    // Not touched by this submission: it can be done before all of it, without leaving a pass.
    if (buffer.lastUse < gpu.recording && buffer.desc.Usage != D3D11_USAGE_STAGING) {
        gpu.early([&](VkCommandBuffer c) {
            if (buffer.earlyUse == gpu.recording) betweenCopies(gpu.vk, c);
            gpu.vk.CmdCopyBuffer(c, from.buffer, buffer.slice.buffer, 1, &region);
        });
        buffer.earlyUse = gpu.recording;
        return;
    }
    if (Reel* to = prepareTransfer({}, {&buffer}))
        put(*to, [a = from.buffer, b = buffer.slice.buffer, region](const Vk& vk, VkCommandBuffer c) { vk.CmdCopyBuffer(c, a, b, 1, &region); });
}

void Renderer::updateImage(Image& image, const ImageRegion& to, const Staging& from, uint32_t rowPitch, uint32_t slicePitch, std::shared_ptr<const Handed> all) {
    need(image, Want::Exact);
    if (image.altered) return;
    const uint32_t before = image.version;
    const VkExtent3D whole = image.extent(to.mip);
    image.look(to.mip, from.mapped, rowPitch, to.extent.width == whole.width && to.extent.height == whole.height);
    auto told = [&] {
        image.same.version = image.version;
        if (all) gpu.store->handed(image, to.mip, to.layer, std::move(all), before);
    };
    VkBufferImageCopy copy = {};
    copy.bufferOffset = from.offset;
    copy.bufferRowLength = rowPitch / image.format.bytes * image.format.block;
    copy.bufferImageHeight = slicePitch / rowPitch * image.format.block;
    copy.imageSubresource = {image.copyAspects(), to.mip - image.dropped, to.layer, to.layers};
    copy.imageOffset = to.offset;
    copy.imageExtent = to.extent;
    if (image.lastUse < gpu.recording && !image.clearWaits && image.inFull) {
        image.inLittle = false;
        gpu.early([&](VkCommandBuffer c) {
            // It may have been made, and filled, among the very same commands.
            betweenCopies(gpu.vk, c);
            gpu.vk.CmdCopyBufferToImage(c, from.buffer, image.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        });
        image.earlyUse = gpu.recording;
        image.version++;
        return told();
    }
    Reel* reel = prepareTransfer({}, {&image});
    if (!reel) {
        image.same.mips = 0;
        return;
    }
    put(*reel, [a = from.buffer, b = image.handle, copy](const Vk& vk, VkCommandBuffer c) { vk.CmdCopyBufferToImage(c, a, b, VK_IMAGE_LAYOUT_GENERAL, 1, &copy); });
    told();
}

void Renderer::copyBuffer(Buffer& to, uint32_t toOffset, Buffer& from, uint32_t fromOffset, uint32_t size) {
    if (!size) return;
    Reel* reel = prepareTransfer({&from}, {&to});
    if (!reel) return;
    chipWrites(to);
    VkBufferCopy region = {from.slice.offset + fromOffset, to.slice.offset + toOffset, size};
    put(*reel, [a = from.slice.buffer, b = to.slice.buffer, region](const Vk& vk, VkCommandBuffer c) { vk.CmdCopyBuffer(c, a, b, 1, &region); });
}

void Renderer::copyImage(Image& to, uint32_t toMip, uint32_t toLayer, VkOffset3D at, Image& from, uint32_t fromMip, uint32_t fromLayer, VkOffset3D start,
                         VkExtent3D size) {
    if (toMip < to.dropped || fromMip < from.dropped) return;
    toMip -= to.dropped;
    fromMip -= from.dropped;
    if (size.width == to.desc.width && size.height == to.desc.height && size.width == from.desc.width && size.height == from.desc.height &&
        to.subresources() == 1 && from.subresources() == 1 && to.desc.depth == 1 && from.desc.depth == 1 && !to.plain) {
        placeCopy(to, from);
        if (copySmall(to, from)) return;
        to.inFull = true;
    }
    Reel* reel = prepareTransfer({&from}, {&to});
    if (!reel) return;
    // A place in plain memory, as copies between it and images want it.
    auto plain = [](Image& i, uint32_t mip, uint32_t layer, VkOffset3D o) {
        auto& l = i.layouts[layer * i.desc.mips + mip];
        VkBufferImageCopy r = {};
        r.bufferOffset = l.offset + VkDeviceSize(o.z) * l.slicePitch + VkDeviceSize(o.y / i.format.block) * l.rowPitch + VkDeviceSize(o.x / i.format.block) * i.format.bytes;
        r.bufferRowLength = l.rowPitch / i.format.bytes * i.format.block;
        r.bufferImageHeight = l.slicePitch / l.rowPitch * i.format.block;
        return r;
    };
    if (from.plain && to.plain) {
        auto a = plain(from, fromMip, fromLayer, start), b = plain(to, toMip, toLayer, at);
        auto &la = from.layouts[fromLayer * from.desc.mips + fromMip], &lb = to.layouts[toLayer * to.desc.mips + toMip];
        uint32_t rows = (size.height + from.format.block - 1) / from.format.block, bytes = (size.width + from.format.block - 1) / from.format.block * from.format.bytes;
        std::vector<VkBufferCopy> regions;
        for (uint32_t z = 0; z < size.depth; z++)
            for (uint32_t y = 0; y < rows; y++)
                regions.push_back({a.bufferOffset + VkDeviceSize(z) * la.slicePitch + VkDeviceSize(y) * la.rowPitch,
                                   b.bufferOffset + VkDeviceSize(z) * lb.slicePitch + VkDeviceSize(y) * lb.rowPitch, bytes});
        put(*reel, [a = from.plainBuffer, b = to.plainBuffer, count = uint32_t(regions.size()), all = arena_.keep(regions.data(), regions.size())](
                       const Vk& vk, VkCommandBuffer c) { vk.CmdCopyBuffer(c, a, b, count, all); });
        return;
    }
    if (from.plain || to.plain) {
        Image& image = from.plain ? to : from;
        VkBufferImageCopy r = from.plain ? plain(from, fromMip, fromLayer, start) : plain(to, toMip, toLayer, at);
        r.imageSubresource = {image.copyAspects(), from.plain ? toMip : fromMip, from.plain ? toLayer : fromLayer, 1};
        r.imageOffset = from.plain ? at : start;
        r.imageExtent = size;
        // A block counts as one texel of what has none.
        if (from.format.block == 4 && to.format.block == 1 && from.plain) r.imageExtent = {(size.width + 3) / 4, (size.height + 3) / 4, size.depth};
        put(*reel, [r, in = from.plain, handle = image.handle, buffer = from.plain ? from.plainBuffer : to.plainBuffer](const Vk& vk, VkCommandBuffer c) {
            if (in) vk.CmdCopyBufferToImage(c, buffer, handle, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
            else vk.CmdCopyImageToBuffer(c, handle, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &r);
        });
        return;
    }
    if (from.format.aspects != to.format.aspects) {
        // Between depth and a colour of the same size, by way of plain memory.
        VkBuffer buffer;
        Memory memory;
        VkDeviceSize bytes = VkDeviceSize(size.width) * size.height * size.depth * std::max(from.format.bytes, to.format.bytes);
        if (!gpu.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Use::Upload, buffer, memory)) return;
        VkBufferImageCopy r = {}, w = {};
        r.imageSubresource = {from.copyAspects(), fromMip, fromLayer, 1};
        r.imageOffset = start;
        w.imageSubresource = {to.copyAspects(), toMip, toLayer, 1};
        w.imageOffset = at;
        r.imageExtent = w.imageExtent = size;
        put(*reel, [a = from.handle, b = to.handle, buffer, r, w](const Vk& vk, VkCommandBuffer c) {
            vk.CmdCopyImageToBuffer(c, a, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &r);
            betweenCopies(vk, c);
            vk.CmdCopyBufferToImage(c, buffer, b, VK_IMAGE_LAYOUT_GENERAL, 1, &w);
        });
        gpu.later([gpu = &gpu, buffer, memory] {
            gpu->vk.DestroyBuffer(gpu->device, buffer, nullptr);
            gpu->release(memory);
        });
        return;
    }
    VkImageCopy r = {};
    r.srcSubresource = {from.format.aspects, fromMip, fromLayer, 1};
    r.srcOffset = start;
    r.dstSubresource = {to.format.aspects, toMip, toLayer, 1};
    r.dstOffset = at;
    r.extent = size;
    put(*reel, [a = from.handle, b = to.handle, r](const Vk& vk, VkCommandBuffer c) {
        vk.CmdCopyImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    });
}

void Renderer::copyCount(Buffer& to, uint32_t offset, Uav& from) {
    if (from.counter) copyBuffer(to, offset, *from.counter, 0, 4);
}

// The mean of samples just drawn is best taken while they are still in the chip: on its way to memory
// goes one number for each pixel instead of all samples, and often these need not go there at all.
bool Renderer::resolveInPass(Image& to, uint32_t toMip, uint32_t toLayer, Image& from, uint32_t fromMip, uint32_t fromLayer, bool small) {
    if (from.drawn.tape != tape_ || !(to.bind & D3D11_BIND_RENDER_TARGET) || to.shares || to.depth || to.desc.depth > 1 || to.altered) return false;
    endPass(false);
    const uint32_t step = from.drawn.step;
    if (to.used.tape == tape_ && to.used.step >= step) return false;
    Step& p = steps_[step];
    Attachment* found = nullptr;
    p.each([&](Attachment& a) {
        if (a.view->resource == &from && a.view->mip == fromMip && a.view->layer == fromLayer && a.view->layers == 1) found = &a;
    });
    const VkExtent3D size = to.extent(toMip), all = from.extent(fromMip);
    if (!found || found == &p.depth || found->mean || found->discarded || p.layers != 1 || size.width != all.width || size.height != all.height ||
        !same(p.size, small ? scene_.size() : VkExtent2D{all.width, all.height}))
        return false;
    const Format& f = found->view->format;
    if (f.numbers != Format::Fraction || to.turned != from.turned ||
        !(f.vk == to.format.vk || ((to.format.typeless || to.dxgiOwner) && to.viewable(f.vk))))
        return false;
    found->mean = &to;
    found->meanOn = small ? to.little.handle : to.handle;
    found->meanMip = toMip;
    found->meanLayer = toLayer;
    p.fence |= to.used.tape == tape_;
    const bool whole = to.desc.mips == 1 && to.desc.layers == 1;
    if (whole) {
        overwritten(to);
        seen(to, true);
    } else {
        needed(to);
    }
    to.undefined = false;
    to.inLittle = small;
    to.inFull = !small;
    to.lastUse = gpu.recording;
    to.writtenIn = p.stretch;
    to.version++;
    to.used = {tape_, step};
    if (whole) to.whole = to.used;
    return true;
}

void Renderer::resolve(Image& to, uint32_t toMip, uint32_t toLayer, Image& from, uint32_t fromMip, uint32_t fromLayer, VkFormat) {
    need(to, Want::Exact);
    need(from, Want::Exact);
    const bool all = to.subresources() == 1 && to.desc.depth == 1;
    if (all) placeCopy(to, from);
    if (all && from.subresources() == 1 && staysSmall(to, from)) {
        if (resolveInPass(to, 0, 0, from, 0, 0, true)) return;
        overwritten(to);
        Reel* reel = transfer({&from}, {&to});
        VkImageResolve r = {};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {scene_.size().width, scene_.size().height, 1};
        put(*reel, [a = from.little.handle, b = to.little.handle, r](const Vk& vk, VkCommandBuffer c) {
            vk.CmdResolveImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        });
        to.inFull = false;
        to.inLittle = true;
        return;
    }
    if ((!to.clearWaits || all) && !from.clearWaits && from.inFull && (to.inFull || all) && resolveInPass(to, toMip, toLayer, from, fromMip, fromLayer, false)) return;
    Reel* reel = prepareTransfer({&from}, {&to});
    if (!reel) return;
    VkImageResolve r = {};
    r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, fromMip, fromLayer, 1};
    r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, toMip, toLayer, 1};
    r.extent = from.extent(fromMip);
    put(*reel, [a = from.handle, b = to.handle, r](const Vk& vk, VkCommandBuffer c) {
        vk.CmdResolveImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    });
}

void Renderer::clearUav(Uav& view, const std::array<uint32_t, 4>& bits, bool fraction) {
    Resource& r = *view.View::resource;
    Reel* reel = prepareTransfer({}, {&r});
    if (!reel) return;
    auto& f = view.View::format;
    if (Buffer* b = r.buffer()) {
        // One texel, as the format packs it.
        uint8_t texel[16] = {};
        uint32_t size = view.raw ? 4 : f.bytes;
        if (view.raw) {
            memcpy(texel, bits.data(), 4);
        } else {
            uint32_t channel = f.vk == VK_FORMAT_R32_UINT || f.vk == VK_FORMAT_R32_SINT || f.vk == VK_FORMAT_R32_SFLOAT || size == 16 || size == 12 ? 4
                               : f.vk >= VK_FORMAT_R16_UNORM && f.vk <= VK_FORMAT_R16G16B16A16_SFLOAT ? 2 : f.vk >= VK_FORMAT_R32_UINT && f.vk <= VK_FORMAT_R32G32B32A32_SFLOAT ? 4 : 1;
            for (uint32_t i = 0; i < size / channel; i++) {
                uint32_t v = bits[i];
                if (fraction && f.numbers == Format::Fraction && channel < 4) {
                    float x;
                    memcpy(&x, &v, 4);
                    if (channel == 2 && f.vk == VK_FORMAT_R16_SFLOAT + (size / 2 - 1) * 7) {
                        // Half precision, rounded toward zero.
                        uint32_t sign = v >> 16 & 0x8000;
                        int32_t exponent = int32_t(v >> 23 & 255) - 112;
                        v = exponent <= 0 ? sign : exponent >= 31 ? sign | 0x7C00 : sign | uint32_t(exponent) << 10 | (v >> 13 & 1023);
                    } else {
                        v = uint32_t(std::lround(std::clamp(x, 0.f, 1.f) * (channel == 2 ? 65535.f : 255.f)));
                    }
                } else if (fraction && f.numbers != Format::Fraction) {
                    float x;
                    memcpy(&x, &v, 4);
                    v = uint32_t(int32_t(x));
                }
                memcpy(texel + i * channel, &v, channel);
            }
        }
        VkDeviceSize start = b->slice.offset + view.start, bytes = view.bytes / 4 * 4;
        bool even = size <= 4 || (!memcmp(texel, texel + 4, 4) && (size < 12 || !memcmp(texel, texel + 8, size - 8)));
        if (even) {
            uint32_t word = 0;
            for (uint32_t i = 0; i < 4; i++) word |= uint32_t(texel[i % size]) << (i * 8);
            if (bytes) put(*reel, [to = b->slice.buffer, start, bytes, word](const Vk& vk, VkCommandBuffer c) { vk.CmdFillBuffer(c, to, start, bytes, word); });
            return;
        }
        Staging s = gpu.stage(view.bytes, 16);
        if (!s.buffer) return;
        for (VkDeviceSize i = 0; i + size <= view.bytes; i += size) memcpy(s.mapped + i, texel, size);
        VkBufferCopy region = {s.offset, start, view.bytes};
        put(*reel, [a = s.buffer, to = b->slice.buffer, region](const Vk& vk, VkCommandBuffer c) { vk.CmdCopyBuffer(c, a, to, 1, &region); });
        return;
    }
    Image& image = *r.image();
    VkClearColorValue value;
    memcpy(&value, bits.data(), 16);
    if (fraction && f.numbers != Format::Fraction)
        for (int i = 0; i < 4; i++) {
            float x;
            memcpy(&x, &bits[size_t(i)], 4);
            value.int32[i] = int32_t(x);
        }
    // The clear goes by the format of the image, not that of the view.
    if (!fraction && f.numbers != Format::Fraction && image.format.numbers == Format::Fraction) {
        if (image.format.bytes == 4 && image.format.vk == VK_FORMAT_R32_SFLOAT) {
            // The same bits either way.
        } else {
            for (int i = 0; i < 4; i++) value.float32[i] = float(bits[size_t(i)]) / (image.format.bytes == 4 ? 255.f : 65535.f);
        }
    }
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, view.mip, 1, view.layer, view.layers};
    put(*reel, [to = image.handle, value, range](const Vk& vk, VkCommandBuffer c) { vk.CmdClearColorImage(c, to, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range); });
}

void Renderer::blit(Image& to, uint32_t toMip, uint32_t toLayer, const VkOffset3D at[2], Image& from, uint32_t fromMip, uint32_t fromLayer, const VkOffset3D of[2],
                    bool smooth) {
    if (toMip < to.dropped || fromMip < from.dropped) return;
    const auto all = [](const Image& i, const VkOffset3D o[2]) {
        return !o[0].x && !o[0].y && o[1].x == int32_t(i.desc.width) && o[1].y == int32_t(i.desc.height) && i.subresources() == 1 && i.desc.depth == 1;
    };
    if (all(to, at) && all(from, of)) placeCopy(to, from);
    // No more of it is wanted than there is in the smaller one.
    bool small = false;
    if (scene_.holds(from) && all(from, of))
        small = uint32_t(std::abs(at[1].x - at[0].x)) <= from.little.size.width && uint32_t(std::abs(at[1].y - at[0].y)) <= from.little.size.height;
    Reel* reel = nullptr;
    if (small) {
        need(to, Want::Exact);
        if (to.turned) remake(to);
        complete(to);
        if (to.altered) return;
        to.inLittle = false;
        reel = transfer({&from}, {&to});
    } else {
        reel = prepareTransfer({&from}, {&to});
    }
    if (!reel) return;
    VkImageBlit r = {};
    r.srcSubresource = {from.format.aspects, fromMip - from.dropped, fromLayer, 1};
    r.dstSubresource = {to.format.aspects, toMip - to.dropped, toLayer, 1};
    for (int i = 0; i < 2; i++) {
        r.srcOffsets[i] = of[i];
        r.dstOffsets[i] = at[i];
    }
    if (small) r.srcOffsets[1] = {int32_t(from.little.size.width), int32_t(from.little.size.height), of[1].z};
    const VkFilter filter = smooth && from.format.aspects == VK_IMAGE_ASPECT_COLOR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    put(*reel, [a = small ? from.little.handle : from.handle, b = to.handle, r, filter](const Vk& vk, VkCommandBuffer c) {
        vk.CmdBlitImage(c, a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL, 1, &r, filter);
    });
}
void Renderer::generateMips(Srv& view) {
    if (!view.View::resource->image()) return;
    Image& image = *view.View::resource->image();
    if (image.format.block != 1 || image.depth) return;
    for (uint32_t i = 1; i < view.mips; i++) {
        Reel* reel = prepareTransfer({}, {&image});
        if (!reel) return;
        auto from = image.extent(view.mip + i - 1), to = image.extent(view.mip + i);
        VkImageBlit r = {};
        r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, view.mip + i - 1, view.layer, view.layers};
        r.srcOffsets[1] = {int32_t(from.width), int32_t(from.height), int32_t(from.depth)};
        r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, view.mip + i, view.layer, view.layers};
        r.dstOffsets[1] = {int32_t(to.width), int32_t(to.height), int32_t(to.depth)};
        put(*reel, [handle = image.handle, r, filter = image.format.numbers == Format::Fraction ? VK_FILTER_LINEAR : VK_FILTER_NEAREST](const Vk& vk, VkCommandBuffer c) {
            vk.CmdBlitImage(c, handle, VK_IMAGE_LAYOUT_GENERAL, handle, VK_IMAGE_LAYOUT_GENERAL, 1, &r, filter);
        });
    }
}

}  // namespace gd
