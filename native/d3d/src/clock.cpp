#include "clock.h"

#include "meter.h"
#include "ticks.h"

#include <algorithm>
#include <utility>

namespace gd {
namespace {

// How often it is tried while the figures of one time are gathered.
constexpr uint32_t TRIES = 20;

}  // namespace

ChipClock::~ChipClock() {
    auto& vk = gpu_.vk;
    vk.DestroyPipeline(gpu_.device, pipeline_, nullptr);
    vk.DestroyPipelineLayout(gpu_.device, layout_, nullptr);
    vk.DestroyDescriptorPool(gpu_.device, pool_, nullptr);
    vk.DestroyDescriptorSetLayout(gpu_.device, setLayout_, nullptr);
    vk.DestroyBuffer(gpu_.device, nowhere_, nullptr);
    gpu_.release(memory_);
}

bool ChipClock::prepare() {
    if (std::exchange(prepared_, true)) return pipeline_;
    auto& vk = gpu_.vk;
    const VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 1;
    set.pBindings = &binding;
    const VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pool = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (!gpu_.createBuffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Use::Upload, nowhere_, memory_) ||
        vk.CreateDescriptorSetLayout(gpu_.device, &set, nullptr, &setLayout_) != VK_SUCCESS || vk.CreateDescriptorPool(gpu_.device, &pool, nullptr, &pool_) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo one = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool_, 1, &setLayout_};
    if (vk.AllocateDescriptorSets(gpu_.device, &one, &set_) != VK_SUCCESS) return false;
    const VkDescriptorBufferInfo buffer = {nowhere_, 0, 256};
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &buffer;
    vk.UpdateDescriptorSets(gpu_.device, 1, &write, 0, nullptr);
    const VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Ticks)};
    VkPipelineLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = layout.pushConstantRangeCount = 1;
    layout.pSetLayouts = &setLayout_;
    layout.pPushConstantRanges = &push;
    if (vk.CreatePipelineLayout(gpu_.device, &layout, nullptr, &layout_) != VK_SUCCESS) return false;
    const std::vector<uint32_t> code = ticks();
    VkShaderModuleCreateInfo module = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module.codeSize = code.size() * 4;
    module.pCode = code.data();
    VkComputePipelineCreateInfo info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.pName = "main";
    info.layout = layout_;
    if (vk.CreateShaderModule(gpu_.device, &module, nullptr, &info.stage.module) != VK_SUCCESS) return false;
    if (vk.CreateComputePipelines(gpu_.device, gpu_.pipelineCache, 1, &info, nullptr, &pipeline_) != VK_SUCCESS) pipeline_ = VK_NULL_HANDLE;
    else gpu_.newPipelines++;
    vk.DestroyShaderModule(gpu_.device, info.stage.module, nullptr);
    return pipeline_;
}

void ChipClock::measure(VkCommandBuffer c, bool often) {
    if (!runs_.empty()) return;
    // The first figures are of a game that only begins.
    if (meter::wanted() && period_ != meter::period) {
        period_ = meter::period;
        tries_ = TRIES;
    }
    if (const ULONGLONG now = often ? GetTickCount64() : 0; now > next_) {
        next_ = now + 5000;
        tries_ = TRIES;
    }
    if (!tries_ || !prepare()) return;
    tries_--;
    Run run = {gpu_.recording, {}};
    for (auto& s : run.stamps)
        if (!(s = pools_.take(QueryPools::Timestamp))) return;
    auto& vk = gpu_.vk;
    const auto stamp = [&](uint32_t n) {
        // With nothing else at work before or behind.
        VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &b;
        vk.CmdPipelineBarrier2(c, &d);
        vk.CmdWriteTimestamp2(c, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, run.stamps[n]->pool, run.stamps[n]->index);
    };
    vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vk.CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    const auto work = [&](uint32_t rounds) {
        Ticks numbers;
        numbers.rounds = rounds;
        vk.CmdPushConstants(c, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof numbers, &numbers);
        vk.CmdDispatch(c, GROUPS, 1, 1);
    };
    // Once for nothing, as whatever was at rest has to wake up first.
    work(1);
    stamp(0);
    for (uint32_t n = 0; n < 2; n++) {
        work(ROUNDS[n]);
        stamp(n + 1);
    }
    runs_.push_back(std::move(run));
}

void ChipClock::read(uint64_t completed) {
    for (; !runs_.empty() && runs_.front().submission <= completed; runs_.pop_front()) {
        uint64_t at[3] = {};
        bool known = !gpu_.lost;
        for (uint32_t n = 0; n < 3 && known; n++) {
            const auto& s = *runs_.front().stamps[n];
            known = gpu_.vk.GetQueryPoolResults(gpu_.device, s.pool, s.index, 1, sizeof at[n], &at[n], sizeof at[n], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
        }
        if (!known || at[1] <= at[0] || at[2] <= at[1]) continue;
        // The second part has three times the rounds. When it did not take about that much longer something else
        // came between, and what is left of it says nothing. Then it is measured again.
        const double longer = double(at[2] - at[1]) / double(at[1] - at[0]);
        if (longer < 2 || longer > 3.5) continue;
        tries_ = 0;
        const double time = double(at[2] - at[1] - (at[1] - at[0])) * double(gpu_.caps.properties.limits.timestampPeriod);
        const double work = double(THREADS) * GROUPS * NUMBERS * STEPS * (ROUNDS[1] - ROUNDS[0]) / time;
        best_ = std::max(best_, work);
        last_[1] = last_[0] > 0 ? last_[0] : work;
        last_[0] = work;
        meter::speed = uint32_t(work / best_ * 100 + 0.5);
    }
}

}  // namespace gd
