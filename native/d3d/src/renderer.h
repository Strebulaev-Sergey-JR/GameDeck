// Records for Vulkan what Direct3D is asked to do. Everything here runs on one thread.
//
// Images stay in one layout, and what depends on what is followed by numbers instead: every resource
// remembers in which stretch between two barriers it was last read and written. A phone's graphics
// chip draws tile by tile, so a pass is left only when it has to be: clears wait for the pass they
// belong to, and copies that have nothing to do with the pass go ahead of it. What a pass must fetch
// from memory and leave there is settled when the submission is put together from the tape.
#pragma once
#include "clock.h"
#include "cost.h"
#include "meter.h"
#include "order.h"
#include "pipeline.h"
#include "query.h"
#include "scene.h"
#include "sets.h"
#include "store.h"
#include "tape.h"
#include "vain.h"

#include <deque>
#include <unordered_map>

namespace gd {

struct VertexBuffer {
    Ref<Buffer> buffer;
    uint32_t stride = 0, offset = 0;
    bool operator==(const VertexBuffer& o) const { return buffer == o.buffer.get() && stride == o.stride && offset == o.offset; }
};

struct Constants {
    Ref<Buffer> buffer;
    uint32_t first = 0, count = 4096;  // in registers
    bool operator==(const Constants& o) const { return buffer == o.buffer.get() && first == o.first && count == o.count; }
};

struct ImageRegion {
    uint32_t mip, layer, layers;
    VkOffset3D offset;
    VkExtent3D extent;
};

class Renderer {
public:
    Renderer(Gpu& gpu, Pipelines& pipelines, QueryPools& queries);
    ~Renderer();

    // ---- What is bound ----
    void reset();
    void setShader(Stage stage, ShaderCode* code);
    void setConstants(Stage stage, uint32_t slot, Constants c);
    void setView(Stage stage, uint32_t slot, Srv* view);
    void setSampler(Stage stage, uint32_t slot, SamplerState* sampler);
    void setUav(bool compute, uint32_t slot, Uav* view, uint32_t count);
    void setTargets(const std::array<Ref<Rtv>, 8>& colors, Ref<Dsv> depth);
    void setBlend(BlendState* state, const std::array<float, 4>& factor, uint32_t mask);
    void setDepth(DepthState* state, uint32_t reference);
    void setRaster(RasterState* state);
    void setViewports(uint32_t count, const std::array<D3D11_VIEWPORT, 16>& viewports);
    void setScissors(uint32_t count, const std::array<D3D11_RECT, 16>& rects);
    void setLayout(InputLayout* layout);
    void setVertexBuffer(uint32_t slot, VertexBuffer buffer);
    void setIndexBuffer(Ref<Buffer> buffer, VkIndexType type, uint32_t offset);
    void setTopology(D3D11_PRIMITIVE_TOPOLOGY topology);
    void setStreamTarget(uint32_t slot, Ref<Buffer> buffer, uint32_t offset);

    // ---- What is done ----
    void draw(uint32_t vertices, uint32_t instances, uint32_t firstVertex, uint32_t firstInstance);
    void drawIndexed(uint32_t indices, uint32_t instances, uint32_t firstIndex, int32_t base, uint32_t firstInstance);
    void drawIndirect(Buffer& arguments, uint32_t offset, bool indexed);
    void drawAuto();
    void dispatch(uint32_t x, uint32_t y, uint32_t z);
    void dispatchIndirect(Buffer& arguments, uint32_t offset);

    void rename(Buffer& buffer, const Slice& slice, bool late = false);
    void updateBuffer(Buffer& buffer, uint32_t offset, uint32_t size, const Staging& from);
    void updateImage(Image& image, const ImageRegion& to, const Staging& from, uint32_t rowPitch, uint32_t slicePitch, std::shared_ptr<const Handed> all = nullptr);
    void copyBuffer(Buffer& to, uint32_t toOffset, Buffer& from, uint32_t fromOffset, uint32_t size);
    void copyImage(Image& to, uint32_t toMip, uint32_t toLayer, VkOffset3D at, Image& from, uint32_t fromMip, uint32_t fromLayer, VkOffset3D start, VkExtent3D size);
    void copyCount(Buffer& to, uint32_t offset, Uav& from);
    void resolve(Image& to, uint32_t toMip, uint32_t toLayer, Image& from, uint32_t fromMip, uint32_t fromLayer, VkFormat format);
    // With another size or format, which the chip changes on the way.
    void blit(Image& to, uint32_t toMip, uint32_t toLayer, const VkOffset3D at[2], Image& from, uint32_t fromMip, uint32_t fromLayer, const VkOffset3D of[2], bool smooth);
    void clearColor(Rtv& view, const std::array<float, 4>& color, const std::vector<VkRect2D>* rects);
    void clearDepth(Dsv& view, VkImageAspectFlags aspects, float depth, uint8_t stencil, const std::vector<VkRect2D>* rects);
    void clearUav(Uav& view, const std::array<uint32_t, 4>& bits, bool fraction);
    void generateMips(Srv& view);

    void beginQuery(Query& query);
    void endQuery(Query& query);

    // Sends off what was recorded. [wait] and [signal] are for the picture on the screen.
    void submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
    // The same, unless there is nothing to send. [why] is counted then.
    void flush(meter::Number why = meter::Submissions);
    // All of the game's frame has been sent off.
    void frameEnds();
    // What is in it is of no use any more. [view]: only this part of it.
    void discard(Resource& r, const View* view);
    // For a swap chain: outside of any pass and after everything that writes [image].
    template <class F>
    void forPresent(Image& image, F f) {
        endPass(false);
        await({&image}, {});
        put(f);
    }
    // A picture of the screen, and how it is seen with each of two formats, if at all.
    struct Shown {
        VkImage image = VK_NULL_HANDLE;
        VkImageView views[2] = {};
        VkFormat formats[2] = {};
    };
    // Whether all of [picture] is drawn in this submission and nobody looks at it on the way: then it can
    // as well be drawn straight into what the screen shows. [otherFormat]: but for the format it could.
    bool straight(const Image& picture, const Shown& to, bool& otherFormat) const;
    // Has it drawn there, in the general layout.
    void drawStraight(Image& picture, const Shown& to);
    // After all else in this submission.
    template <class F>
    void atEnd(F f) {
        endPass(false);
        put(f);
    }
    // Makes an image anew for all that was asked of it, in the order of bytes the game knows or [turned].
    void remake(Image& image, bool turned = false);
    // How long the chip is busy with a frame, in microseconds.
    uint32_t chipTime() const { return chipTime_; }
    // The size of the game's picture, how long the screen shows one, for how long the last frames at least
    // lay finished before anybody took them, and how long the game itself takes for one, in microseconds.
    void shows(VkExtent2D screen, uint32_t period, uint32_t waited, uint32_t game) {
        scene_.shows(screen, period, game);
        waited_ = waited;
    }
    // Sees to it that an image has in it all that was drawn, in the size the game knows.
    void complete(Image& image) {
        if (!image.inFull) grow(image, "needed-whole");
    }

    Gpu& gpu;

private:
    friend class Store;
    static constexpr uint32_t GRAPHICS = 5;
    static constexpr size_t MOST_BINDINGS = 14 + 16 + 128 + 64 * 2, MOST_MOVING = 8, STARTS = PUSH_BYTES_PER_STAGE / 4;

    struct StageState {
        Ref<ShaderCode> code;
        Constants constants[14];
        Ref<Srv> views[128];
        Ref<SamplerState> samplers[16];
        bool dirty = true;    // it may look at something else now
        bool moved = false;   // its numbers may lie elsewhere
        // The set for all that, what is in it, where its numbers are, and where in their first words its
        // raw buffers begin.
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint64_t words[MOST_BINDINGS * 2];
        uint32_t offsets[MOST_MOVING] = {}, starts[STARTS] = {};
    };
    // One place of a set, for the driver, and in words that tell it from any other there ever was.
    struct Told {
        union {
            VkDescriptorBufferInfo buffer;
            VkDescriptorImageInfo image;
            VkBufferView texels;
        };
        uint64_t words[2];
    };
    struct PendingClear {
        Ref<View> view;
        VkImageAspectFlags aspects;
        VkClearValue value;
    };

    // ---- The tape ----
    // Where commands go now, in the pass or behind the last one.
    Reel& here();
    template <class F>
    void put(Reel& to, const F& f) {
        to.add(arena_, f);
    }
    template <class F>
    void put(const F& f) {
        here().add(arena_, f);
    }
    // Gives everything on the tape to the driver. [over]: the game's frame ends with it.
    void play(bool over);
    void playPass(Step& pass, VkCommandBuffer c, bool over);
    bool stays(const Attachment& a, bool over) const;
    // Before anything looks at [r] that does not begin it anew.
    void needed(Resource& r);
    void seen(Resource& r, bool anew);
    void mark(Resource& r, bool write);
    void use(Resource& r, bool write);
    void attach(Attachment& a, View& view, bool write, bool small);
    Step& nextPass();
    // From here on nothing that was set counts.
    void nothingSet();

    // ---- A scene smaller than the game asked for, see Scene ----
    template <class F>
    void eachTarget(F f) {
        for (auto& c : colors_)
            if (c) f(static_cast<View&>(*c));
        if (depth_) f(static_cast<View&>(*depth_));
    }
    // Whether nothing of what is in there now will be there when it is drawn into next.
    bool anew(const View& view) const;
    // Whether an image is drawn into time and again.
    static bool steady(const Resource& r, ULONGLONG now);
    // Whether what is drawn next could be drawn smaller.
    bool fitsPass();
    // Settles the size of the next pass and has what it draws into ready for that. Outside of any pass.
    // [draws]: it begins with what is set now being drawn, and not with a clear.
    void sizePass(bool draws);
    // Whether a shader may look at the smaller image as it is.
    bool seesLittle(const Image& image, const StageState& s, const Binding& b, Stage stage) const;
    // Before each draw: finds out what it is in the order of the frame, and leaves the pass when the scene is over.
    void place(uint32_t corners, uint32_t instances);
    // The same for one that is left out as nothing would be seen of it. It has its place all the same: a frame
    // in which an effect fades to nothing is no other frame, and what comes after it is no part of the scene.
    void placeLeftOut(uint32_t corners, uint32_t instances);
    // Of all of a picture into another one: the same as if it had been drawn.
    void placeCopy(Image& to, const Image& from);
    // Whether a picture is about as large as the screen.
    bool aboutScreen(VkExtent2D size) const;
    // The picture drawn in this frame that what is drawn next may well show all of. Null when there is none.
    const Image* source(const Image& to) const;
    // Around a draw of which the chip is to count the pixels, and once it has.
    void beginWatch();
    void endWatch();
    void readWatched();
    // Whether depth or stencil have a part in what is drawn with what is set now, and whether that changes them.
    struct Depths {
        bool act = false, write = false;
    };
    Depths depths() const;
    // [upon]: the view a pass is about to draw into, when that pass can begin with making the image large.
    void grow(Image& image, const char* why, const View* upon = nullptr);
    // All it takes to draw one image large.
    struct Larger {
        Scene::Growing how;
        VkDescriptorSet set;
        std::array<float, 4> sizes;
        VkExtent2D to;
    };
    static void drawLarger(const Vk& vk, VkCommandBuffer c, const Larger& larger);
    // Waiting for the pass that is about to begin, and the picture it is for.
    Larger larger_ = {};
    const Image* largerIn_ = nullptr;
    void shrink(Image& image);
    // Has to do again and again what would not be needed were it as large as the game asked for.
    void strange(Image& image);
    // Whether all that goes from one image to the other can stay as small as it is.
    bool staysSmall(Image& to, Image& from);
    bool copySmall(Image& to, Image& from);
    // All that is in it, or waits to be cleared, nobody will see.
    void overwritten(Image& image);
    void pushScales(VkPipelineLayout layout);
    VkRect2D scaled(VkRect2D r) const;

    // Has the store bring back what is about to be used, and an image made anew for its latest views.
    void need(Resource& r, Want want);
    void needTargets(bool draws = false);
    // The same for a texture that a shader looks at.
    void needSampled(Resource& r, const StageState& s, const Binding& b, Stage stage);
    // Whether what is drawn now is drawn anew many times a second, so that nothing of it lasts.
    bool fleeting() const;
    bool conflicts(const Resource& r, bool write) const;
    // Whether the pass has to be left for it. For what was done before the pass it need only begin later.
    bool clashes(Resource& r, bool write);
    // Makes everything done so far visible to what follows.
    void barrier();
    // Before copies that read and write these. Null when there is no memory for them.
    Reel* prepareTransfer(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes);
    // The same when all are known to be there.
    Reel* transfer(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes);
    // Whether they can be made ahead of the pass that is open.
    bool goesAhead(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes);
    void await(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes);
    // The same outside of any pass, for commands given to the driver at once.
    VkCommandBuffer prepare(std::initializer_list<Resource*> reads, std::initializer_list<Resource*> writes);

    // [corners]: of each of the [instances], as far as that is known.
    bool prepareDraw(bool indexed, uint32_t corners, uint32_t instances);
    bool prepareDispatch();
    // Looks at everything a stage has bound; true when a barrier must come first.
    bool stageConflicts(Stage stage, bool mark);
    bool drawConflicts(bool mark);
    // What the last look for conflicts went over, and whether it is written.
    std::vector<std::pair<Resource*, bool>> touched_;
    void beginPass();
    // [cut]: the chip may begin with what there is if it has nothing else to do.
    void endPass(bool cut = true);
    void flushClears(const Resource* only = nullptr);
    void clearAlone(const PendingClear& clear);
    bool attached(const View& view) const;
    Pipeline* choosePipeline();
    ShaderCode* chooseVariant();
    bool valueOf(const StageState& s, const Binding& b, uint32_t at, uint32_t& bits) const;
    std::string foundNow() const;
    // What was known of the numbers in it is not any more.
    void chipWrites(Buffer& buffer) {
        buffer.copied = true;
        for (uint32_t i = 0; i < STAGES; i++) stages_[i].moved |= buffer.stages >> i & 1;
    }
    // Whether nothing at all would come of a draw, see Vain.
    bool inVain(const Corners& corners);
    const Vain* chooseVain();
    bool holds(const Look& look, const Corners& corners) const;
    // Finds the set for what a stage looks at now. True when that is another one, or its numbers lie elsewhere.
    bool chooseSet(Stage stage);
    uint32_t numbers(const StageState& s, const Binding& b, bool moves, Told& told) const;
    uint32_t halving(const StageState& s, const std::vector<Binding>& bindings) const;
    void tell(const StageState& s, Stage stage, const Binding& b, Told& told, uint32_t* starts, uint32_t halving);
    void bindSets(uint32_t stages, VkPipelineLayout layout);
    void pushStarts(Stage stage, VkPipelineLayout layout);
    void beginStreams();
    void endStreams();
    void startQueries();
    void stopQueries();
    void stopCount(size_t index);
    static VkClearColorValue clearValue(const Format& format, const std::array<float, 4>& color);
    void setState();
    VkImageView missingImage(Dim dim, uint8_t returnType);
    VkBufferView missingTexels(uint8_t returnType);
    static void betweenCopies(const Vk& vk, VkCommandBuffer c);
    static void afterAll(const Vk& vk, VkCommandBuffer c);
    bool resolveInPass(Image& to, uint32_t toMip, uint32_t toLayer, Image& from, uint32_t fromMip, uint32_t fromLayer, bool small);

    Pipelines& pipelines_;
    QueryPools& queryPools_;
    ChipClock clock_;
    // How long the chip was at work on each submission, for the report.
    struct Work {
        uint64_t submission, frame;
        QueryPools::Shared from, to;
        uint32_t level;
        bool scene;
        uint32_t draws, passes;
    };
    std::deque<Work> work_;
    uint32_t drawsSent_ = 0, passesSent_ = 0;    // in the submission that is being made
    uint32_t frameDraws_ = 0, framePasses_ = 0;  // and in the frame whose work is being added up
    QueryPools::Shared workFrom_;
    // When the last ended and when the last of the frame before did, and the work so far for one frame in nanoseconds.
    uint64_t workEnd_ = 0, frameEnd_ = 0, busy_ = 0, busyFrame_ = 0;
    uint32_t busyLevel_ = 0, waited_ = 0;
    bool busyScene_ = false;
    uint32_t chipTime_ = 0;
    void measureWork();
    bool numberOf(const QueryPools::Shared& slot, uint64_t& number) const;
    // Every so often a frame is measured pass by pass. The chip empties itself before and after each
    // pass of such a frame, so this one frame takes a little longer.
    struct PassTime {
        std::string what;
        QueryPools::Shared from, to;
        uint32_t number = ~0u;  // among the game's passes, unless it is none
        VkExtent2D size = {};
    };
    std::vector<PassTime> timed_;
    uint64_t timedIn_ = 0;
    uint32_t timedPeriod_ = 0;
    // The frame whose draws are asked about one by one takes several times as long as others, which is seen.
    static constexpr uint32_t ASK_EVERY = 12;
    uint32_t timedFrames_ = 0;
    bool timing_ = false;
    QueryPools::Shared stamp(VkCommandBuffer c);
    void tellPasses();
    // In the frame after that the draws of the two passes that took longest are looked at one by one, as far
    // as these are there again. How long each took no chip can tell that draws tile by tile, but for how many
    // pixels its shader ran, and what that has to do for each.
    static constexpr uint32_t DEAREST = 2, DRAWS_TOLD = 8;
    // A pass of no more draws than this has each of them noted down, see Step::note.
    static constexpr uint32_t NOTED = 3;
    void note(Step& p);
    struct Dear {
        uint32_t number;
        VkExtent2D size;
    };
    std::vector<Dear> dear_;
    struct Asked {
        uint32_t pass, nth, corners;
        Ref<ShaderCode> vertex, pixel;
        std::string blending;
        Depths depths;
        VkExtent2D largest;    // of the textures it looks at
        QueryPools::Shared slot;
        bool statistics;       // or else only the pixels that were seen of it
        std::string found;     // the numbers and textures it was given
    };
    std::vector<Asked> asked_;
    std::unordered_map<uint64_t, ShaderCost> costs_;  // by the first half of a shader's key
    const ShaderCost& costOf(ShaderCode& code);
    uint64_t askedIn_ = 0;
    bool asking_ = false, askOpen_ = false;
    uint32_t passNumber_ = 0;
    void beginAsk(uint32_t corners);
    // What follows each draw.
    void drawn();
    void tellDraws();

    // ---- Recording ----
    std::deque<Gpu::CommandPool> pools_;
    VkCommandBuffer commands_ = VK_NULL_HANDLE;  // null until something is given to the driver
    Arena arena_;
    std::vector<Step> steps_;
    uint64_t tape_ = 1, frame_ = 1;
    uint32_t open_ = 0;     // the pass that is open
    uint64_t stretch_ = 1, pass_ = 0;
    VkPipelineStageFlags2 doneStages_ = 0;
    uint32_t passes_ = 0;   // since the last submission
    bool started_ = false;  // whether this submission has anything in it
    bool submitting_ = false;
    bool towardsScreen_ = false;  // whether what is shown is being drawn, which is not to be cut in two
    // What is drawn into this from this step on goes straight to the screen.
    Ref<Image> straight_;
    uint32_t straightFrom_ = 0;
    Shown shown_;

    // ---- A scene smaller than the game asked for ----
    Scene scene_;
    bool small_ = false;           // whether the pass is one of it
    VkExtent2D aim_ = {};          // how large that is which it draws into, as the game knows it
    uint32_t smallSlots_ = 0;      // which textures the pixel shader has to be told about
    uint64_t scalesTold_ = ~0ull;
    uint64_t sizedIn_ = 0;         // the frame since which sizes are as they are
    bool sceneSeen_ = false;
    Order order_;
    // What is drawn next leaves nothing of what was there before.
    bool replaces_ = false;
    void laidBy(const Image& screen);
    // The pass goes without the depth that is set, which has no part in it and would have to be made another size.
    bool depthOut_ = false;
    // Whether a kind of draw goes over a whole picture, as the chip counts its pixels now and then: how often on
    // end that was so, how often it has to be before it is believed, and from which frame on to count again.
    // Some games leave a narrow border, which makes no other thing of it unless [every] pixel matters.
    struct Cover {
        uint32_t whole = 0, needed = 1;
        uint64_t again = 0;
        bool every = false;
        // A shader that weighs more than this is dearer than making a picture large, even when little is saved.
        static constexpr uint64_t DEAR = 100;
        uint64_t weight = ~0ull;  // of its pixel shader, unknown at first
        bool all() const { return whole >= needed; }
    };
    std::unordered_map<uint64_t, Cover> covers_;
    struct Watched {
        uint64_t kind, pixels, submission;
        QueryPools::Shared slot;
    };
    std::deque<Watched> watched_;
    uint64_t watchNext_ = 0;       // the kind of the next draw, if it is to be counted
    QueryPools::Shared watching_;

    // ---- What is bound ----
    StageState stages_[STAGES];
    Ref<Uav> uavs_[2][64];
    std::array<Ref<Rtv>, 8> colors_;
    Ref<Dsv> depth_;
    Ref<BlendState> blend_;
    std::array<float, 4> factor_ = {1, 1, 1, 1};
    uint32_t sampleMask_ = ~0u;
    Ref<DepthState> depthState_;
    uint32_t stencilReference_ = 0;
    Ref<RasterState> raster_;
    uint32_t viewportCount_ = 0, scissorCount_ = 0;
    std::array<D3D11_VIEWPORT, 16> viewports_ = {};
    std::array<D3D11_RECT, 16> scissors_ = {};
    Ref<InputLayout> layout_;
    VertexBuffer vertexBuffers_[32];
    uint32_t vertexSlots_ = 0;  // a bit for each that has a buffer
    Ref<Buffer> indexBuffer_;
    VkIndexType indexType_ = VK_INDEX_TYPE_UINT16;
    uint32_t indexOffset_ = 0;
    D3D11_PRIMITIVE_TOPOLOGY topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    struct StreamTarget {
        Ref<Buffer> buffer;
        uint32_t offset = 0;
        bool fresh = false;   // starts at [offset] rather than where the last draw ended
    } streams_[4];

    // ---- What changed since the last draw ----
    enum : uint32_t {
        TARGETS = 1, PIPELINE = 2, VIEWPORTS = 4, RASTER = 8, DEPTH = 16, FACTOR = 32, VERTICES = 64, INDICES = 128, TOPOLOGY = 256,
        ALL = 511,
    };
    uint32_t dirty_ = ALL;
    bool look_ = true;             // whether resources have to be looked at again for conflicts
    bool inPass_ = false, streaming_ = false;
    Depths depths_;
    uint32_t colorWrites_ = 0;     // which colours are drawn into
    // What the pass draws into, which outlasts a game's setting other targets and these again.
    std::array<Ref<Rtv>, 8> passColors_;
    Ref<Dsv> passDepth_;
    uint32_t passSamples_ = 1;
    Pipeline* pipeline_ = nullptr;
    ShaderCode* variant_ = nullptr;   // of the pixel shader, for the numbers there are now, see Variants
    bool shorter_ = false;            // whether that is what is drawn with
    std::unordered_map<VainKey, std::shared_ptr<Vain>, VainHash> vains_;
    const Vain* vain_ = nullptr;   // of what is set now
    VkPipeline bound_ = VK_NULL_HANDLE;
    const PipelineLayout* boundLayout_ = nullptr;
    VkDescriptorSetLayout boundCompute_ = VK_NULL_HANDLE;
    bool computeBound_ = false, zerosBound_ = false;
    bool push_ = false;   // whether where buffers start has to be told again
    std::array<uint32_t, STAGES * 4> pushed_ = {};
    std::vector<PendingClear> clears_;

    std::vector<Ref<Query>> active_;
    // What the chip counts just now: Vulkan has only one count of a kind at a time.
    struct Count {
        QueryPools::Kind kind;
        uint32_t stream;
        QueryPools::Shared slot;
    };
    std::vector<Count> counts_;
    bool startCounts_ = false;

    // ---- Descriptors ----
    Sets sets_;

    // ---- In place of what a game leaves unbound ----
    VkBuffer zeros_ = VK_NULL_HANDLE;
    Memory zerosMemory_;
    static constexpr VkDeviceSize ZEROS = 65536;
    VkSampler plainSampler_ = VK_NULL_HANDLE;
    struct Missing {
        VkImage image = VK_NULL_HANDLE;
        Memory memory;
        VkImageView view = VK_NULL_HANDLE;
    };
    std::map<uint32_t, Missing> missing_;
    std::map<uint32_t, VkBufferView> missingTexels_;
};

}  // namespace gd
