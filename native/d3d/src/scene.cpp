#include "scene.h"

#include "log.h"
#include "spirv.h"

#include <cmath>

namespace gd {
namespace {

using O = spv::Op;

// Three corners that cover everything, and where in the picture they are.
std::vector<uint32_t> cornerShader() {
    Spirv s;
    s.capability(spv::Capability::Shader);
    Id number = s.variable(s.tI32(), spv::StorageClass::Input), position = s.variable(s.tF32(4), spv::StorageClass::Output),
       place = s.variable(s.tF32(2), spv::StorageClass::Output);
    s.decorate(number, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::VertexIndex)});
    s.decorate(position, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::Position)});
    s.decorate(place, spv::Decoration::Location, {0});
    Id entry = s.id();
    s.run(O::OpFunction, {s.tVoid(), entry, 0, s.type(O::OpTypeFunction, {s.tVoid()})});
    s.label(s.id());
    Id n = s.op(O::OpLoad, s.tI32(), {number});
    Id x = s.op(O::OpConvertSToF, s.tF32(), {s.op(O::OpBitwiseAnd, s.tI32(), {s.op(O::OpShiftLeftLogical, s.tI32(), {n, s.i32(1)}), s.i32(2)})});
    Id y = s.op(O::OpConvertSToF, s.tF32(), {s.op(O::OpBitwiseAnd, s.tI32(), {n, s.i32(2)})});
    auto across = [&](Id v) { return s.op(O::OpFSub, s.tF32(), {s.op(O::OpFMul, s.tF32(), {v, s.f32(2)}), s.f32(1)}); };
    s.run(O::OpStore, {place, s.op(O::OpCompositeConstruct, s.tF32(2), {x, y})});
    s.run(O::OpStore, {position, s.op(O::OpCompositeConstruct, s.tF32(4), {across(x), across(y), s.f32(0), s.f32(1)})});
    s.run(O::OpReturn);
    s.run(O::OpFunctionEnd);
    return s.finish(spv::ExecutionModel::Vertex, entry);
}

// One look at each place, a little nearer to the middle of the closest texel than it is, so that the step
// from one texel to the next is shorter than the texture unit alone would make it. More looks make a better
// picture, but all of this is done only where the chip has too much to do as it is, and most of what takes it
// time are looks.
std::vector<uint32_t> growShader() {
    Spirv s;
    s.capability(spv::Capability::Shader);
    const Id f = s.tF32(), f2 = s.tF32(2), f4 = s.tF32(4);
    const Id image = s.type(O::OpTypeImage, {f, uint32_t(spv::Dim::Dim2D), 0, 0, 0, 1, uint32_t(spv::ImageFormat::Unknown)}), sampler = s.type(O::OpTypeSampler);
    Id place = s.variable(f2, spv::StorageClass::Input), out = s.variable(f4, spv::StorageClass::Output);
    Id picture = s.variable(image, spv::StorageClass::UniformConstant), how = s.variable(sampler, spv::StorageClass::UniformConstant);
    Id block = s.ownType(O::OpTypeStruct, {f4});
    s.decorate(block, spv::Decoration::Block);
    s.decorateMember(block, 0, spv::Decoration::Offset, {0});
    Id push = s.variable(block, spv::StorageClass::PushConstant);
    s.decorate(place, spv::Decoration::Location, {0});
    s.decorate(out, spv::Decoration::Location, {0});
    for (Id v : {picture, how}) {
        s.decorate(v, spv::Decoration::DescriptorSet, {0});
        s.decorate(v, spv::Decoration::Binding, {v == how ? 1u : 0u});
    }
    Id entry = s.id();
    s.mode(spv::ExecutionMode::OriginUpperLeft);
    s.run(O::OpFunction, {s.tVoid(), entry, 0, s.type(O::OpTypeFunction, {s.tVoid()})});
    s.label(s.id());

    auto pair = [&](float v) { return s.composite(f2, {s.f32(v), s.f32(v)}); };
    auto add = [&](Id a, Id b) { return s.op(O::OpFAdd, f2, {a, b}); };
    auto times = [&](Id a, Id b) { return s.op(O::OpFMul, f2, {a, b}); };
    Id sizes = s.op(O::OpLoad, f4, {s.op(O::OpAccessChain, s.pointer(spv::StorageClass::PushConstant, f4), {push, s.u32(0)})});
    Id size = s.op(O::OpVectorShuffle, f2, {sizes, sizes, 0, 1}), strength = s.op(O::OpVectorShuffle, f2, {sizes, sizes, 2, 3});
    Id at = s.op(O::OpLoad, f2, {place});
    // How far on from the middle of one texel to that of the next, straight on and in a curve that is steep half way.
    Id t = s.math(GLSLstd450Fract, f2, {add(times(at, size), pair(-0.5f))});
    Id curve = times(times(t, t), add(pair(3), times(t, pair(-2))));
    Id nearer = add(at, times(s.op(O::OpFSub, f2, {curve, t}), strength));
    Id source = s.op(O::OpSampledImage, s.type(O::OpTypeSampledImage, {image}), {s.op(O::OpLoad, image, {picture}), s.op(O::OpLoad, sampler, {how})});
    Id color = s.op(O::OpImageSampleExplicitLod, f4, {source, nearer, uint32_t(spv::ImageOperandsMask::Lod), s.f32(0)});
    // Colours need no more than half precision, with which these chips are twice as quick.
    s.decorate(color, spv::Decoration::RelaxedPrecision);
    s.run(O::OpStore, {out, color});
    s.run(O::OpReturn);
    s.run(O::OpFunctionEnd);
    return s.finish(spv::ExecutionModel::Fragment, entry);
}

// Of an image with several samples every one is what the nearest of the smaller image is: these are never
// looked at as they are, only what comes of all of them together.
std::vector<uint32_t> sampleShader(bool depth) {
    Spirv s;
    s.capability(spv::Capability::Shader);
    s.capability(spv::Capability::SampleRateShading);
    const Id f = s.tF32(), f2 = s.tF32(2), f4 = s.tF32(4);
    const Id image = s.type(O::OpTypeImage, {f, uint32_t(spv::Dim::Dim2D), 0, 0, 1, 1, uint32_t(spv::ImageFormat::Unknown)});
    Id place = s.variable(f4, spv::StorageClass::Input), number = s.variable(s.tI32(), spv::StorageClass::Input);
    Id out = s.variable(depth ? f : f4, spv::StorageClass::Output), picture = s.variable(image, spv::StorageClass::UniformConstant);
    Id block = s.ownType(O::OpTypeStruct, {f4});
    s.decorate(block, spv::Decoration::Block);
    s.decorateMember(block, 0, spv::Decoration::Offset, {0});
    Id push = s.variable(block, spv::StorageClass::PushConstant);
    s.decorate(place, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::FragCoord)});
    s.decorate(number, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::SampleId)});
    s.decorate(number, spv::Decoration::Flat);
    if (depth) s.decorate(out, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::FragDepth)});
    else s.decorate(out, spv::Decoration::Location, {0});
    s.decorate(picture, spv::Decoration::DescriptorSet, {0});
    s.decorate(picture, spv::Decoration::Binding, {0});
    Id entry = s.id();
    s.mode(spv::ExecutionMode::OriginUpperLeft);
    if (depth) s.mode(spv::ExecutionMode::DepthReplacing);
    s.run(O::OpFunction, {s.tVoid(), entry, 0, s.type(O::OpTypeFunction, {s.tVoid()})});
    s.label(s.id());
    Id sizes = s.op(O::OpLoad, f4, {s.op(O::OpAccessChain, s.pointer(spv::StorageClass::PushConstant, f4), {push, s.u32(0)})});
    Id at = s.op(O::OpLoad, f4, {place});
    Id texel = s.op(O::OpFMul, f2, {s.op(O::OpVectorShuffle, f2, {at, at, 0, 1}), s.op(O::OpVectorShuffle, f2, {sizes, sizes, 0, 1})});
    Id value = s.op(O::OpImageFetch, f4, {s.op(O::OpLoad, image, {picture}), s.op(O::OpConvertFToS, s.tI32(2), {texel}), uint32_t(spv::ImageOperandsMask::Sample),
                                          s.op(O::OpLoad, s.tI32(), {number})});
    s.run(O::OpStore, {out, depth ? s.op(O::OpCompositeExtract, f, {value, 0}) : value});
    s.run(O::OpReturn);
    s.run(O::OpFunctionEnd);
    return s.finish(spv::ExecutionModel::Fragment, entry);
}

}  // namespace

Scene::Scene(Gpu& gpu) : gpu_(gpu) {
    char value[4] = {};
    if (GetEnvironmentVariableA("GAMEDECK_TEST_LEVEL", value, sizeof value)) fixed_ = std::clamp(value[0] - '0', 0, int(Level::COUNT) - 1);
}

Scene::~Scene() {
    auto& vk = gpu_.vk;
    for (auto& [kind, m] : makers_) {
        if (m->thread) {
            WaitForSingleObject(m->thread, INFINITE);
            CloseHandle(m->thread);
        }
        vk.DestroyPipeline(gpu_.device, m->made.pipeline, nullptr);
    }
    vk.DestroyPipelineLayout(gpu_.device, layout_, nullptr);
    vk.DestroyDescriptorSetLayout(gpu_.device, set_, nullptr);
    vk.DestroySampler(gpu_.device, sampler_, nullptr);
    for (auto shader : {corners_, smooth_, samples_[0], samples_[1]}) vk.DestroyShaderModule(gpu_.device, shader, nullptr);
}

void Scene::shows(VkExtent2D screen, uint32_t period, uint32_t game) {
    period_ = std::max(period, 1000u);
    game_ = game;
    if (same(screen, screen_)) return;
    screen_ = whole_ = screen;
    resize();
}

void Scene::laid(VkExtent2D picture) {
    // Much smaller than that it is a part of what is shown, such as a sign, and larger it is no picture of the game's.
    const bool part = picture.width > screen_.width || picture.height > screen_.height ||
                      uint64_t(picture.width) * picture.height * 2 < uint64_t(screen_.width) * screen_.height;
    if (part || same(picture, whole_)) return;
    whole_ = picture;
    resize();
}

void Scene::resize() {
    // Even numbers, as many things games do go by halves.
    auto side = [&](uint32_t whole) { return std::min(whole, std::max(2u, uint32_t(std::lround(float(whole) * Level::SIDES[level_] / 2)) * 2)); };
    size_ = level_ ? VkExtent2D{side(whole_.width), side(whole_.height)} : whole_;
}

bool Scene::grows(const Image& i) {
    if (i.unfit || i.plain || i.shares || i.shared || i.desc.mips != 1 || i.desc.layers != 1 || i.desc.depth != 1 ||
        i.desc.dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D || (i.desc.bind & D3D11_BIND_UNORDERED_ACCESS) || i.format.block != 1 || i.format.planar ||
        i.desc.width != whole_.width || i.desc.height != whole_.height || (!i.depth && i.format.numbers != Format::Fraction))
        return false;
    const VkFormat format = i.keptAs();
    auto [at, fresh] = usable_.try_emplace(format, false);
    if (fresh) {
        VkFormatProperties2 p = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
        gpu_.vk.GetPhysicalDeviceFormatProperties2(gpu_.physical, format, &p);
        const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                            (i.depth ? 0 : VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
        at->second = (p.formatProperties.optimalTilingFeatures & needed) == needed;
    }
    if (!at->second) return false;
    // Depth with one sample is simply copied.
    return (i.depth && i.desc.samples == 1) || growing(i);
}

bool Scene::fits(const Image& i) {
    // Of what is in several samples much is lost when they are made more. So there must be nothing in them
    // at the beginning of a frame, as is so with nearly all of them.
    return !i.dxgiOwner && (i.desc.samples == 1 || i.anew >= 60) && grows(i);
}

bool Scene::next(bool any, bool apart) {
    // Between two scenes there is often a picture or a film for a while.
    without_ = any ? 0 : std::min(without_ + 1, 1000u);
    if (without_ && without_ < 300) return false;
    // When the text is part of the scene it has to stay readable.
    lowest_ = without_ ? 0 : apart ? Level::COUNT - 1 : 1;
    const uint32_t level = without_ ? 0 : fixed_ >= 0 ? uint32_t(fixed_) : std::min(steps_.now(), lowest_);
    if (level == level_) return false;
    level_ = level;
    resize();
    return true;
}

bool Scene::prepare() {
    if (std::exchange(prepared_, true)) return layout_;
    auto& vk = gpu_.vk;
    VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 2;
    set.pBindings = bindings;
    VkSamplerCreateInfo sampler = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.minFilter = sampler.magFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    auto shader = [&](const std::vector<uint32_t>& code, VkShaderModule& to) {
        VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = code.size() * 4;
        info.pCode = code.data();
        return vk.CreateShaderModule(gpu_.device, &info, nullptr, &to) == VK_SUCCESS;
    };
    if (vk.CreateDescriptorSetLayout(gpu_.device, &set, nullptr, &set_) != VK_SUCCESS || vk.CreateSampler(gpu_.device, &sampler, nullptr, &sampler_) != VK_SUCCESS ||
        !shader(cornerShader(), corners_) || !shader(growShader(), smooth_) ||
        !shader(sampleShader(false), samples_[0]) || !shader(sampleShader(true), samples_[1]))
        return false;
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    return vk.CreatePipelineLayout(gpu_.device, &layout, nullptr, &layout_) == VK_SUCCESS;
}

DWORD WINAPI Scene::make(void* given) {
    Maker& m = *static_cast<Maker*>(given);
    Scene& scene = *m.scene;
    auto& gpu = scene.gpu_;
    VkPipelineShaderStageCreateInfo stages[2] = {};
    for (int i = 0; i < 2; i++) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = !i ? scene.corners_ : m.samples == VK_SAMPLE_COUNT_1_BIT ? scene.smooth_ : scene.samples_[m.depth];
        stages[i].pName = "main";
    }
    VkPipelineVertexInputStateCreateInfo vertices = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = m.samples;
    VkPipelineDepthStencilStateCreateInfo depth = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = m.depth;
    depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState plain = {};
    plain.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = !m.depth;
    blend.pAttachments = &plain;
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT};
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, states};
    VkPipelineRenderingCreateInfo into = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    into.colorAttachmentCount = !m.depth;
    into.pColorAttachmentFormats = &m.format;
    if (m.depth) into.depthAttachmentFormat = m.format;
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &into};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertices;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = scene.layout_;
    VkPipeline made = VK_NULL_HANDLE;
    if (VkResult r = gpu.vk.CreateGraphicsPipelines(gpu.device, gpu.pipelineCache, 1, &info, nullptr, &made); r != VK_SUCCESS) {
        log("scenes of format %d stay as large as they are: %d", m.format, r);
        made = VK_NULL_HANDLE;
    } else {
        gpu.newPipelines++;
    }
    m.made = {made, scene.layout_, scene.set_, scene.sampler_};
    m.done = true;
    return 0;
}

const Scene::Growing* Scene::growing(const Image& i) {
    const VkFormat format = i.keptAs();
    auto& m = makers_[uint64_t(format) << 8 | i.desc.samples];
    if (!m) {
        m = std::make_unique<Maker>();
        m->scene = this;
        m->format = format;
        m->samples = VkSampleCountFlagBits(i.desc.samples);
        m->depth = i.depth;
        if (!prepare() || (i.desc.samples > 1 && !gpu_.caps.features.sampleRateShading)) m->done = true;
        else if (m->thread = CreateThread(nullptr, 0, make, m.get(), 0, nullptr); !m->thread) make(m.get());
    }
    return m->done && m->made.pipeline ? &m->made : nullptr;
}

}  // namespace gd
