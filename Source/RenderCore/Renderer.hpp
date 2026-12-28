/**
 * @file
 * @brief Frame graph scheduling and rendering passes.
 * @note References:
 *  - Khronos subpasses and dynamic rendering local reads, for tile-local data reuse
 *    - https://github.com/KhronosGroup/Vulkan-Samples/blob/main/samples/performance/subpasses/README.adoc
 *    - https://github.com/KhronosGroup/Vulkan-Docs/blob/main/appendices/VK_KHR_dynamic_rendering_local_read.adoc
 *  - NVIDIA, Advanced API Performance, on async compute and overlap
 *    - https://developer.nvidia.com/blog/advanced-api-performance-async-compute-and-overlap/
 */

#pragma once
#include <Core/AllocatorStack.hpp>
#include <Core/JobSystem.hpp>
#include <Core/Logging.hpp>
#include <Core/ThreadPool.hpp>
#include <RHICore/Application.hpp>
#include <RHICore/Command.hpp>
#include <RHICore/Descriptor.hpp>
#include <RHICore/Device.hpp>
#include <RHICore/PipelineState.hpp>
#include "PipelineCache.hpp"
#include "Shader.hpp"

using namespace Foundation;
using namespace RHI;
/**
 * @brief Core functionalities for rendering, including the Frame Graph implementation.
 */
namespace Foundation::RenderCore
{
    class Presenter;
    class Renderer;
    using PassHandle = Handle; // Index in the pass definitions vector
    using ResourceHandle = Handle; // Index in the resource definitions vector
    class TemporalResourceHandle
    {
        friend class Renderer;
        ResourceHandle mCurrent{kInvalidHandle};
        ResourceHandle mPrevious{kInvalidHandle};

        TemporalResourceHandle(ResourceHandle current, ResourceHandle previous) :
            mCurrent(current), mPrevious(previous)
        {
        }

    public:
        TemporalResourceHandle() = default;
        [[nodiscard]] ResourceHandle Current() const { return mCurrent; }
        [[nodiscard]] ResourceHandle Previous() const { return mPrevious; }
        [[nodiscard]] bool IsValid() const
        {
            return mCurrent != kInvalidHandle && mPrevious != kInvalidHandle;
        }
    };
    // Auto minimizes planned bytes. Ties favor exclusive history, then zero offsets.
    enum class TransientMemoryMode { Independent, ZeroOffset, Offset, Auto };

    struct TransientMemoryStats
    {
        // All graph-owned allocations, including exclusive resources. Imported storage is excluded.
        // The first three counters are estimates. allocatedBytes counts actual backing once.
        uint64_t logicalBytes{}, zeroOffsetBytes{}, offsetBytes{}, allocatedBytes{};
        uint64_t exclusiveHistoryBytes{}; // Same placement mode with both history slots reserved.
        size_t sharedObjects{}, nonzeroOffsets{}, rotatingAliases{}, fallbacks{};
    };

    /**
     * @brief Parameters for @ref Renderer creation
     */
    struct RendererDesc
    {
        /**
         * @brief Enable Async Compute support.
         *
         * @note This requires the underlying RHI device to support an async compute queue, and
         *       the @ref Renderer having passes that's scheduled on the compute queue. (see @ref createPass).
         *
         * @note Expect fallback to single-queue operation if this is not the case, and potential
         *       performance regression if your render graph doesn't have enough compute work to
         *       balance out the synchronization overhead, or your scheduling is not optimal, e.g.
         *       overlapping bandwidth/ALU bound Graphics/Compute work together (see @ref createPassPriority).
         *
         * @note Always examine the generated execution groups (see @ref DbgDumpExecutionGroups) and _PROFILE_
         *       to verify that your render graph is scheduled as expected.
         */
        bool asyncCompute{true};
        /**
         * @brief Number of worker threads to use for recording command lists.
         * @note Set this to 0 to disable multithreaded command recording.
         */
        uint32_t threadCount{4u};
        /**
         * @brief Optional caller-owned driver cache for pipeline compilation during setup.
         */
        RHIPipelineStateCache* pipelineCache{nullptr};
        /**
         * @brief Enable or disable GPU profiling for the frame graph execution.
         *
         * @note When enabled, each pass will be wrapped in GPU timestamp queries,
         *       and the results can be retrieved via @ref DbgProfilePassTiming().
         *
         * @note This may introduce some overhead, especially with a large number of passes.
         *       And may not be supported by all platforms.
         */
        bool profilePasses{true};
        /// Add a timestamp after graph transitions when profiling. No extra ordering barriers are inserted.
        bool profilePassSetup{false};
        /// Share live PSOs across renderers on the same device. The cache must outlive the renderer.
        /// When omitted, the renderer owns a local cache and can use pipelineCache as its driver backing.
        PipelineCache* sharedPipelineCache{nullptr};
        TransientMemoryMode transientMemory{TransientMemoryMode::Auto};
        /// Command and fence slots without a swapchain. The caller must protect CPU updates to in-flight data.
        uint32_t headlessFramesInFlight{1};
        /// Allow frame-local scratch to use idle portions of double-buffered histories.
        bool aliasTemporal{true};
    };
    /* -- Constants -- */
    // Maximum number of render passes per frame
    // NOTE: The limit here is mostly arbitrary - and is only used
    //       for the default priority heuristic when determining pass order.
    constexpr size_t kMaxRenderPasses = 1024;
    // Maximum number of command lists per frame
    constexpr size_t kMaxCommandListsPerThread = kMaxRenderPasses;
    // Maximum size of the per-frame transient arena (16MB)
    constexpr size_t kExecuteArenaSize = 16 * (1 << 20);
    const RHIPipelineStage kComputeStagesMask = RHIPipelineStageBits::FragmentShader |
        RHIPipelineStageBits::VertexShader | RHIPipelineStageBits::MeshShader | RHIPipelineStageBits::RayTracingShader |
        RHIPipelineStageBits::AllGraphics;
    const RHIResourceAccessBits kAllShaderWrites = RHIResourceAccessBits::ShaderWrite |
        RHIResourceAccessBits::RenderTargetWrite | RHIResourceAccessBits::DepthStencilWrite |
        RHIResourceAccessBits::TransferWrite | RHIResourceAccessBits::HostWrite;
    const RHIResourceAccessBits kAllShaderReads = RHIResourceAccessBits::ShaderRead |
        RHIResourceAccessBits::RenderTargetRead | RHIResourceAccessBits::DepthStencilRead |
        RHIResourceAccessBits::UniformRead | RHIResourceAccessBits::TransferRead | RHIResourceAccessBits::HostRead;
    using ResourceDefinition =
        Variant<RHIBufferDesc,
                RHITextureDesc, /* RHIAccelerationStructureDesc - not yet. Do we want to do this in RG at all? */
                RHIBuffer*, RHITexture*, RHIAccelerationStructure*>;
    const size_t kTextureAspectCount = 3; // Color, depth, stencil @ref RHITextureAspectFlag
    // Queue-local ticks count passes and group-exit transitions. A wait joins the source clock.
    // Aspnes, "Vector clocks", section 6.2.3
    // https://cs-www.cs.yale.edu/homes/aspnes/classes/465/notes.pdf#page=84
    struct QueueClock
    {
        uint32_t ticks[2]{};

        void Merge(QueueClock const& other)
        {
            for (size_t i = 0; i < 2; ++i)
                ticks[i] = std::max(ticks[i], other.ticks[i]);
        }
    };

    // Wu, "Resource Management with Frame Graph in Messiah", GPU Zen 3
    // https://www.amazon.com/dp/B0DNXNM14K
    // Independent mip writers can have different predecessors. Only the common predecessors
    // of every access are guaranteed to finish before this resource starts.
    struct ResourceLifetime
    {
        QueueClock before{{UINT32_MAX, UINT32_MAX}}, last{};

        void Include(QueueClock const& start, QueueClock const& end)
        {
            for (size_t i = 0; i < 2; ++i)
                before.ticks[i] = std::min(before.ticks[i], start.ticks[i]);
            last.Merge(end);
        }

        [[nodiscard]] bool Used() const { return last.ticks[0] || last.ticks[1]; }

        [[nodiscard]] bool EndsBefore(ResourceLifetime const& other) const
        {
            return Used() && other.Used() && last.ticks[0] <= other.before.ticks[0] &&
                last.ticks[1] <= other.before.ticks[1];
        }
    };

    /**
     * @brief Internal tracking information for a resource in the frame graph.
     */
    struct TrackedResource
    {
        ResourceHandle handle; // Index to tracked resources
        String name;
        ResourceDefinition desc;
        ResourceHandle temporalFamily{kInvalidHandle};
        uint8_t temporalFramesAgo{0};
        // Scratch borrowed from a history slot has two bindings but no history of its own.
        ResourceHandle alternatePhysical{kInvalidHandle};
        [[nodiscard]] bool Alternates() const
        {
            return temporalFamily != kInvalidHandle || alternatePhysical != kInvalidHandle;
        }
        bool hasComputeUsage{false}; // Used in a compute pass?
        bool hasGraphicsUsage{false}; // Used in a graphics pass?
        ResourceLifetime lifetime{}; // Logical accesses within this frame, including pre-transitions.
        bool persistent{}; // In-place history or exported to a consumer outside this graph.
        bool readsInitialContents{};
        bool aliasesMemory{};
        // Final binding after allocation fallbacks. A history owner is a logical slot:
        // its borrowers rotate with it. Imported and inactive resources have no placement.
        struct Placement
        {
            ResourceHandle owner{kInvalidHandle};
            uint64_t offset{}, bytes{};

            [[nodiscard]] bool OverlapsBytes(Placement const& other) const
            {
                return owner != kInvalidHandle && owner == other.owner && bytes && other.bytes &&
                    offset < other.offset + other.bytes && other.offset < offset + bytes;
            }
        } placement;
        RHIPipelineStage stages[2]{};
        // The two queue scopes can contain independent readers. A write must cover both.
        struct Scope
        {
            RHIResourceAccess access{};
            RHIPipelineStage stage{};
        };
        struct PhysicalState
        {
            // With Scope queues[2]{}, GCC 13.1 rejects state = {} and can ICE in gimple_add_tmp_var
            // on repeated assignments of PhysicalState{}. See https://godbolt.org/z/jGo19bjz9
            Array<Scope, 2> queues{};
            RHITextureLayout layout{};
        };
        struct BufferState
        {
            PassHandle producer{kInvalidHandle}; // Setup only
            PhysicalState submitted{}; // Last submission touching this physical slot
        } lastBufferState{};

        uint32_t textureLayers{0}, textureMips{0};
        struct SubresourceState : BufferState
        {
            size_t layer{0}, mip{0};
            RHITextureAspectFlagBits aspect{};
            [[nodiscard]] RHITextureSubresourceRange ToRange() const;
        };
        // [mip...,
        //   layer...,
        //      aspect...]
        Vector<SubresourceState> lastSubresourceStates;
        auto GetLastSubresourceStateOf(RHITextureSubresourceRange const& range)
        {
            auto [mip_begin, mip_end] = range.GetMipLevelRange();
            auto [layer_begin, layer_end] = range.GetArrayLayerRange();
            CHECK(mip_end < textureMips);
            CHECK(layer_end < textureLayers);
            uint32_t mip_stride = textureLayers * kTextureAspectCount;
            return std::views::all(Span<SubresourceState>(lastSubresourceStates.begin() + mip_begin * mip_stride,
                                                     lastSubresourceStates.begin() + (mip_end + 1) * mip_stride)) |
                std::views::filter(
                       [=](const SubresourceState& state)
                       {
                           return (RHITextureAspectFlag(state.aspect) & range.layer.aspect) && state.mip >= mip_begin &&
                               state.mip <= mip_end && state.layer >= layer_begin && state.layer <= layer_end;
                       });
        }

        void ResetStates()
        {
            lastBufferState = {};
            for (auto& sta : lastSubresourceStates)
                sta.submitted = {};
        }
        TrackedResource(ResourceHandle handle, StringView name, const ResourceDefinition& resourceDesc,
                        Allocator* alloc);
    };
    /**
     * @brief Helper class containing runtime resources either imported, or created by the @ref Renderer
     */
    struct ExecuteResources
    {
        using TextureViewHandle = Variant<RHITextureScopedHandle<RHITextureView>, RHITextureHandle<RHITextureView>>;
        struct TextureViews
        {
            TextureViewHandle slots[2];
            bool temporal{false};
        };
        Vector<Variant<RHIBuffer*, RHIDeviceScopedHandle<RHIBuffer>, RHITexture*, RHIDeviceScopedHandle<RHITexture>,
                       RHIAccelerationStructure*>>
            resources;
        // Destroy views first, then the alias objects, then their allocation owners.
        Vector<RHIBufferScopedHandle<RHIBuffer>> bufferAliases;
        Vector<RHITextureScopedHandle<RHITexture>> textureAliases;
        Vector<TextureViews> views;
        Vector<RHIDeviceScopedHandle<RHIDeviceSampler>> samplers;
        explicit ExecuteResources(Allocator* allocator) :
            resources(allocator), bufferAliases(allocator), textureAliases(allocator), views(allocator), samplers(allocator)
        {
        }
        void fit(ResourceHandle handle)
        {
            resources.resize(std::max(resources.size(), static_cast<size_t>(handle + 1)));
            views.resize(std::max(views.size(), static_cast<size_t>(handle + 1)));
            samplers.resize(std::max(samplers.size(), static_cast<size_t>(handle + 1)));
        }
    };
    /**
     * @brief Interface for a render pass.
     */
    class RenderPass : public RHIObject
    {
    public:
        /**
         * @brief Constructor. You may also create resources here for early setup.
         * However, access declaration must be done in Setup().
         */
        RenderPass() = default;
        /**
         * @brief Perform any setup required for this pass.
         * This may include creating resources, declaring resource accesses, etc.
         *
         * @note This is only executed during the Setup phase of the render graph,
         * and is always called from the main (renderer's) thread.
         */
        virtual void Setup(PassHandle self, Renderer* r) = 0;
        /**
         * @brief Record the commands of this pass into the given command list.
         *
         * This is only executed after EndSetup() has been called,
         * and when the render graph is actually executed.
         *
         * @note This may be called from multiple threads concurrently, and thus
         * should ensure thread safety if accessing shared data.
         */
        virtual void Record(PassHandle self, Renderer* r, RHICommandList* cmd) = 0;
    };
    /**
     * @brief Default "no-op" functor for Setup()
     */
    struct FSetupDefault
    {
        void operator()(PassHandle, Renderer*) const { /* nop */ }
    };
    /**
     * @brief Default "no-op" functor for Record()
     */
    struct FRecordDefault
    {
        void operator()(PassHandle, Renderer*, RHICommandList*) const { /* nop */ }
    };
    /**
     * @brief Functional wrapper for a render pass
     *
     * This is a convenience wrapper for stateless passes, and should be created via @ref Renderer::CreatePass()
     */
    template <typename FSetup, typename FRecord>
    struct LambdaPass : RenderPass
    {
        FSetup mSetup;
        FRecord mRecord;
        LambdaPass(FSetup&& setup, FRecord&& record) :
            mSetup(std::forward<FSetup>(setup)), mRecord(std::forward<FRecord>(record))
        {
        }
        void Setup(PassHandle self, Renderer* r) override { mSetup(self, r); }
        void Record(PassHandle self, Renderer* r, RHICommandList* cmd) override { mRecord(self, r, cmd); }
    };
    /**
     * @brief Internal tracking information for a render pass in the frame graph.
     */
    struct TrackedPass
    {
        String name;
        PassHandle handle; // Index to tracked passes
        size_t priority{0}; // Descending within each depth and queue, then creation order.
        // The queue to run this pass on
        RHIDeviceQueueType queue;
        bool used{false}; // Culled?
        bool unCullable{false}; // Acts as an additional execution root
        // Backbuffer specializations
        Optional<RHIPipelineState::PipelineStateDesc::Attachment::Blending> backbufferRTV{}; // opt: blending mode
        Optional<String> backbufferUAV; // opt: shader variable name
        uint32_t backbufferUAVSet{}; // Resolved at PSO build time.
        // Uses compute shader? (not necessarily in a compute queue)
        // Should be mutually exclusive with write_backbuffer and other graphics states
        bool isComputePass{false};
        // Uses RayGen/RayHit/RayMiss at all?
        // Should be compatible with most graphics states, and can be run on either queue
        bool isRayTracingPass{false};
        // Local size for compute/mesh shaders
        Tuple<uint32_t, uint32_t, uint32_t> groupLocalSize{};
        size_t depth{}; // Depth in RG
        size_t ord{}; // Execution order
        /* -- Resources -- */
        Vector<PassHandle> bindPasses; // Referenced, explicit pass execute-before.
        Vector<Tuple<ResourceHandle, RHIResourceAccess, RHIPipelineStage, RHITextureSubresourceRange,
                     RHITextureLayout>>
            textureUsages; // Referenced texture sub resources
        Vector<Tuple<ResourceHandle, RHIResourceAccess,
                     RHIPipelineStage>> bufferUsages; // Referenced buffers
        Vector<Tuple<ResourceHandle, RHIResourceAccess,
                     RHIPipelineStage>>
            asUsages; // Referenced Acceleration Structures
        // Unique referenced resources (tex/buf/AS)
        Vector<ResourceHandle> resources;
        struct AliasDependency
        {
            RHIPipelineStage src{}, dst{};
            bool crossQueue{};
        } aliasDependency;
        // Unique texture views
        Vector<ResourceHandle> texviews;
        /* -- Pipeline -- */
        // Shader [path, entry point, stage, specialization data, RT hit group, RT hit group type]
        Vector<Tuple<String, String, RHIShaderStage, Vector<char>, uint32_t,
                     RHIPipelineState::PipelineStateDesc::RayTracingHitGroupType>>
            shaders;
        // Bind points [view(tex) or buffer(buf), desc type, binding point]
        Vector<Tuple<ResourceHandle, RHIDescriptorType, String>> textureBindings, bufferBindings, asBindings;
        // External sets [shader variable, layout ptr, resolved set, layout binding, logical set name].
        // Variables with the same logical set name share a descriptor set.
        // Sorted lexicographically if the pipeline is built.
        Vector<Tuple<String, RHIDeviceDescriptorSetLayout*, int, uint32_t, String>> externalBindings;
        // Samplers
        Vector<Pair<ResourceHandle, String>> samplers;
        // Push Constant
        Vector<RHIPipelineState::PipelineStateDesc::PushConstant> pushConstants;
        // Specialization Constants by [stage, offset, value]
        Vector<Tuple<RHIShaderStage, size_t, Vector<char>>> specializationConstants;
        // (Graphics Only) Render Target View[s], Blending Op
        Vector<Pair<ResourceHandle, RHIPipelineState::PipelineStateDesc::Attachment::Blending>> rtvs;
        // (Graphics Only) Depth Stencil View
        ResourceHandle dsv{kInvalidHandle};
        bool isDepthReadOnly{false};
        // (Graphics Only) Vertex Input assembly
        Vector<RHIPipelineState::PipelineStateDesc::VertexInput::Binding> vertexInputBindings;
        Vector<RHIVertexAttribute> vertexInputAttributes;
        /* --- */
        UniquePtr<RenderPass> pass;
        TrackedPass(Allocator* alloc, PassHandle handle, StringView name, RHIDeviceQueueType queue,
                    UniquePtr<RenderPass> renderPass, size_t priority);
        /* -- Pipeline states (built at PSO setup) -- */
        int groupIndex{}; // executionGroup index
        // All stages used in this pass
        RHIPipelineStage pipelineStages{};
        // Pipeline states for the entire pass
        RHIDeviceHandle<RHIPipelineState> pso;
        // PSO Creation parameters
        RHIPipelineState::PipelineStateDesc::Rasterizer psoRasterizer{};
        RHIPipelineState::PipelineStateDesc::DepthStencil psoDepthStencil{};
        RHIPipelineState::PipelineStateDesc::Topology psoTopology{RHIPipelineState::PipelineStateDesc::TriangleList};
        // Pointers. Can also contain external sets
        Vector<RHIDeviceDescriptorSetLayout*> pDescriptorLayouts;
        // Sets created by ourselves, with an alternate mapping for temporal resources
        Vector<RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet>> descriptorSets, alternateDescriptorSets;
        Vector<RHIDeviceDescriptorSet*> pDescriptorSets, pAlternateDescriptorSets;
        // [Set Index, Set, Layout], correspond to externalBindings
        Vector<Tuple<size_t, RHIDeviceDescriptorSetLayout*>> pExternalDescriptorSets;


        RHIDevicePipelineType GetPipelineType() const
        {
            if (isComputePass)
                return RHIDevicePipelineType::Compute;
            if (isRayTracingPass)
                return RHIDevicePipelineType::RayTracing;
            return RHIDevicePipelineType::Graphics;
        }
        void ResetPipeline();
    };
    /**
     * @brief Renderer implementing a Frame Graph system with automatic resource tracking and synchronization.
     *
     * The Renderer is responsible for managing rendering passes, resources, and synchronization on both
     * the Graphics queue and an optional Async Compute queue (if enabled and supported).
     *
     * Do note - that the Transfer queue is not used in the Renderer. As such, you're free to use it
     * for asynchronous resource uploads.
     */
    class Renderer
    {
        /**
         * @brief Helper class containing all states pertaining to @ref Renderer's Setup phase
         */
        struct RendererSetup
        {
            Vector<Vector<Pair<PassHandle, ResourceHandle>>> graph;
            Vector<PassHandle> in;
            Vector<TrackedPass> trackedPasses;
            Vector<TrackedResource> trackedResources;
            struct TemporalResourceFamily
            {
                ResourceHandle slots[2];
                uint64_t invalidatedFrame{0};
            };
            Vector<TemporalResourceFamily> temporalResources;
            // Backbuffer specializations
            PassHandle lastBackbufferProducer{kInvalidHandle};
            // [resource, view desc]
            Vector<Pair<ResourceHandle, RHITextureViewDesc>> trackedViews;
            Vector<RHIDeviceSampler::SamplerDesc> trackedSamplers;
            // [resource, ord range]
            Map<ResourceHandle, Pair<PassHandle, PassHandle>> activeResources;
            Map<uintptr_t, PassHandle> descriptorSetWriters;
            // Passes ordered by pass.ord
            Vector<PassHandle> execution;
            Map<RHIDescriptorType, uint32_t> bindingCounts;
            PassHandle epilogue{kInvalidHandle};
            // A sentinel resource denotes the dynamically acquired backbuffer.
            struct Transition
            {
                ResourceHandle resource;
                RHICommandList::TransitionDesc desc;
                size_t boundary{SIZE_MAX};
            };
            using TransitionBatch = Vector<Transition>;
            Vector<TransitionBatch> passTransitions;
            struct Boundary
            {
                ResourceHandle resource;
                size_t subresource; // SIZE_MAX for a buffer or acceleration structure
                TrackedResource::PhysicalState finalState{};
            };
            Vector<Boundary> boundaries;
            struct ExecutionGroup
            {
                int groupIndex;
                RHIDeviceQueueType queue;
                Vector<PassHandle> passes;
                TransitionBatch exitTransitions;
                uint64_t signalOrdinal{};
                // Only one other timeline exists. Ordinal zero denotes its previous frame tail.
                uint64_t waitOrdinal{};
                RHIPipelineStage stages{};
                bool acquire{};
                bool present{};

                ExecutionGroup(int index, RHIDeviceQueueType queue, Allocator* allocator) :
                    groupIndex(index), queue(queue), passes(allocator), exitTransitions(allocator)
                {
                }
                [[nodiscard]] size_t QueueIndex() const { return queue == RHIDeviceQueueType::Graphics ? 0 : 1; }
            };
            Vector<ExecutionGroup> executionGroups;
            uint64_t groupCounts[2]{};
            void add_edge(const PassHandle u, const PassHandle v, const ResourceHandle hdl)
            {
                CHECK(u < kMaxRenderPasses && v < kMaxRenderPasses);
                while (u >= graph.size())
                    graph.emplace_back(graph.get_allocator());
                graph[u].emplace_back(v, hdl);
                while (v >= in.size())
                    in.push_back(0);
                in[v]++;
            }
            explicit RendererSetup(Allocator* allocator) :
                graph(allocator), in(allocator), trackedPasses(allocator), trackedResources(allocator),
                temporalResources(allocator), trackedViews(allocator), trackedSamplers(allocator), activeResources(allocator),
                descriptorSetWriters(allocator), execution(allocator), bindingCounts(allocator),
                passTransitions(allocator), boundaries(allocator), executionGroups(allocator)
            {
            }
        };

    public:
        enum class State
        {
            Undefined, // Initialized
            Setup, // During BeginSetup(), EndSetup(). No work on the GPU yet.
            PostSetup, // Safe state (with a device wait), after EndSetup(), EndExecute()
            Execute // During BeginExecute(), EndExecute()
        };

    private:
        State mState;
        Allocator* mAllocator{nullptr};
        Core::JobSystem* mJobs{nullptr};
        Atomic<bool> mPipelineStateCompilationComplete{false};

        RendererDesc mDesc{};
        UniquePtr<PipelineCache> mLocalPipelineCache;

        uint64_t mFrameSwapped{0}; // Frame rendered in the current Swapchain

        uint32_t mFrameSwaps{1}; // Max frames in flight
        uint32_t mCurrentSync{0};
        uint32_t mCurrentSwap{0};
        RHIDeviceSemaphore* mExecuteImageAcquire{nullptr};

        UniquePtr<ExecuteResources> mResources;
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> mDescPool;
        Mutex mDescPoolMutex;
        // Per swap primitives
        struct FrameSyncObjects
        {
            // Index of this swap
            const size_t swapIndex;
            RHIDeviceScopedHandle<RHIDeviceSemaphore> render{};
            RHIDeviceScopedHandle<RHIDeviceFence> graphicsFence{}, computeFence{};
            // Texture view for the backbuffer
            RHITextureScopedHandle<RHITextureView> view{};
            RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet> viewSet{};
            // Tracked backbuffer handle
            ResourceHandle backbuffer{kInvalidHandle};
            // [Profiling] Timestamp Query Pool
            RHIDeviceScopedHandle<RHIDeviceQueryPool> dbgQueryPool{};
            Vector<uint64_t> dbgQueryPassTimestampsResults;

            FrameSyncObjects(size_t swapIndex, Allocator* alloc) :
                swapIndex(swapIndex), dbgQueryPassTimestampsResults(alloc)
            {
            }
        };
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> mSwapDescriptorPool;
        RHIDeviceHandle<RHIDeviceDescriptorSetLayout> mSwapDescriptorSetLayout;

        Vector<FrameSyncObjects> mSwaps;
        // Semaphore for async compute
        RHIDeviceScopedHandle<RHIDeviceSemaphore> mGraphicsTimeline{}, mComputeTimeline{};
        RHIApplicationHandle<RHIDevice> mDevice{};
        RHIDeviceHandle<RHISwapchain> mSwapchain{};
        RHIDeviceQueue *mGraphicsQueue{}, *mComputeQueue{};

        UniquePtr<RendererSetup> mSetup;
        TransientMemoryStats mTransientMemory{};
        void AllocateResources();
        // Setup
        [[nodiscard]] ResourceHandle CreateTextureView(PassHandle pass, ResourceHandle handle,
                                                       RHITextureViewDesc const& desc) const;
        // PostSetup
        void CullPasses(PassHandle epilogue) const;
        void CompileSynchronization();
        void AnalyzeLifetimes();
        void BuildPipelineState(PassHandle pass);
        Core::JobBarrier BuildPipelineStateAll();
        void FinalizeResources();
        void FinalizePasses();
        // Temporary memory arena for execution
        ScopedArena mExecuteArena;
        // Temporary allocator for execution
        // This is reset every frame, and only guaranteed to be valid during Execute state.
        AllocatorStack mExecuteAlloc;
        // The renderer owns the submitted states. Workers only read them until EndExecute joins.
        Span<TrackedResource::PhysicalState*> mBoundaryStates;
        Span<Span<RHICommandList*>> mGroupCommands;
        // Thread pool for concurrent command list recording
        ThreadPool mExecuteThreadPool;
        struct ExecutePerThreadCommandLists
        {
            RHIDeviceScopedHandle<RHICommandPool> graphicsPool{}, computePool{};
            Vector<RHICommandPoolScopedHandle<RHICommandList>> graphicsCmds, computeCmds;
            // Resets every frame
            size_t graphicsCtr{}, computeCtr{};
            ExecutePerThreadCommandLists(RHIDevice* device, size_t maxPerThread, Allocator* alloc);
            void Reset();
            RHICommandList* AllocateGraphics();
            RHICommandList* AllocateCompute();
        };
        // [current sync][thread id]
        Vector<Vector<UniquePtr<ExecutePerThreadCommandLists>>> mExecutePerSwapCmds;
        /**
         * @param thread_id -1 for main thread, [0, kRecordThreadpoolSize] for workers
         * @note  The lifetime of the command list is only valid between @ref ExecuteBegin calls.
         *        Proper CPU-GPU synchronization is required to avoid race.
         * @return A command list allocated from the appropriate pool only used for the specified thread_id (dense)
         */
        RHICommandList* ExecuteAllocateCommandList(RHIDeviceQueueType queue, int thread_id = -1);
        void RecordTransitions(RHICommandList* cmd, size_t queue, const RendererSetup::TransitionBatch& batch) const;
        [[nodiscard]] ResourceHandle ResolveResourceHandle(ResourceHandle handle, uint64_t frame) const;
        [[nodiscard]] Variant<RHIBuffer*, RHITexture*, RHIAccelerationStructure*>
        DerefPhysicalResource(ResourceHandle handle) const;
        [[nodiscard]] Variant<RHIBuffer*, RHITexture*, RHIAccelerationStructure*>
        DerefResourceAtFrame(ResourceHandle handle, uint64_t frame) const;
        [[nodiscard]] RHITextureView* DerefTextureViewAtFrame(ResourceHandle handle, uint64_t frame) const;
        /**
         * @brief Waits for the GPU fences of the sync slot about to be reused.
         *        Internal. Called by @ref BeginExecute.
         */
        void WaitSync();
        /**
         * @brief Resets the GPU fences of the current sync slot after @ref WaitSync.
         *        Internal. Called once the frame is committed (acquire succeeded, or headless).
         */
        void ResetSync();
        /**
         * @brief Waits then resets the current sync slot. Headless @ref BeginExecute path.
         */
        void AcquireSync();
        /**
         * @brief Core implementation of @ref BeginExecute.
         *
         * Resets the temporary execution allocator and selects the acquired swapchain image
         * (when a swapchain is bound).
         *
         * @param swapImageIndex Image index from @ref RHISwapchain::GetNextImage. Ignored when headless.
         * @param imageAcquire   Binary semaphore signaled by @ref RHISwapchain::GetNextImage. May be
         *                       null when headless. The first submit using the image waits on it.
         *
         * @note This is the private core; the public entry points are @ref BeginExecute() (headless)
         *       and @ref BeginExecute(Presenter*) (present loop).
         */
        void BeginExecute(uint32_t swapImageIndex, RHIDeviceSemaphore* imageAcquire);
        /**
         * @brief Sets backbuffer views and sync primitives
         */
        void SetFrameSyncObjects();
        /**
         * @brief Explicitly declares that this pass will access the buffer in the specified stage with the specified
         * access.
         *
         * This is only available at Setup time.
         *
         * This does not bind the buffer to any shader - use BindBuffer...() for that.
         */
        void DeclareBufferAccess(PassHandle pass, ResourceHandle handle, RHIPipelineStage stage,
                                 RHIResourceAccess access = RHIResourceAccessBits::ShaderRead) const;
        /**
         * @brief Declares that this pass will access the texture in the specified stage with the specified access.
         *
         * This is only available at Setup time.
         *
         * This does not bind the texture to any shader - use BindTexture...() for that.
         */
        void DeclareTextureAccess(PassHandle pass, ResourceHandle handle, RHIPipelineStage stage,
                                  RHITextureSubresourceRange range = {},
                                  RHIResourceAccess access = RHIResourceAccessBits::ShaderRead,
                                  RHITextureLayout layout = RHITextureLayout::ShaderReadOnly) const;
        RHIDeviceIdleGuard mWaitIdle; // Ensure device is idle on destruction
    public:
        Renderer() = delete;
        Renderer(RendererDesc const& desc, RHIApplicationHandle<RHIDevice> device,
                 RHIDeviceHandle<RHISwapchain> swapchain, Core::JobSystem* jobs, Allocator* allocator);

#pragma region Render Graph Setup
        /**
         * @brief Begins the setup phase of the render graph.
         *
         * @note You MUST call this before any other Create..., Bind..., or Declare... functions.
         */
        void BeginSetup();
        /**
         * @brief Create a render pass from a RenderPass* implementation and add it to the render graph.
         *
         * This is only available at Setup time.
         *
         * @tparam T Type of @ref RenderPass to create.
         * @param queue Queue to prefer running this pass in - this is a hint, and might be ignored if async compute is
         * disabled.
         * @param priority Higher values run earlier at the same graph depth on the same queue.
         */
        template <typename T, typename... Args>
            requires std::is_base_of_v<RenderPass, T>
        PassHandle CreatePassImpl(StringView name, RHIDeviceQueueType queue, size_t priority, Args&&... args)
        {
            CHECK(mState == State::Setup);
            CHECK_MSG(queue == RHIDeviceQueueType::Graphics || queue == RHIDeviceQueueType::Compute,
                      "Invalid queue type. Only Graphics and Compute queues are supported.");
            PassHandle handle = mSetup->trackedPasses.size();
            CHECK_MSG(handle < kMaxRenderPasses, "Exceeded maximum number of render passes ({})", kMaxRenderPasses);
            if (!mDesc.asyncCompute)
                queue = RHIDeviceQueueType::Graphics; // Force graphics queue if async compute is disabled
            mSetup->trackedPasses.emplace_back(
                mAllocator, handle, name, queue,
                ConstructUniqueBase<RenderPass, T>(mAllocator, std::forward<Args>(args)...), priority);
            mSetup->epilogue = handle;
            return handle;
        }
        /**
         * @brief Create a render pass from a Setup(Renderer*, PassHandle) and Record(Renderer*, PassHandle,
         * RHICommandList*) lambda.
         *
         * NOTE: Prefer using this over CreatePass<T>() for stateless passes
         *
         * This can be called inside a pass's Setup() function, or after CreatePass() but before EndSetup().
         *
         *
         * @param queue Queue to prefer running this pass in - this is a hint, and might be ignored if async compute is
         * disabled.
         * @param priority Higher values run earlier at the same graph depth on the same queue.
         * @param setup Lambda of type `void(PassHandle self, Renderer*)` called at Setup time.
         * @param record Lambda of type `void(PassHandle self, Renderer*, RHICommandList*)` called at Record time.
         */
        template <typename FSetup, typename FRecord>
        PassHandle CreatePass(StringView name, RHIDeviceQueueType queue, size_t priority, FSetup&& setup,
                              FRecord&& record)
        {
            return CreatePassImpl<LambdaPass<FSetup, FRecord>>(name, queue, priority, std::forward<FSetup>(setup),
                                                               std::forward<FRecord>(record));
        }
        /**
         * @brief Create a new resource to be used in the render graph.
         *
         * This is only available at Setup time.
         * No allocation is performed until EndSetup() is called.
         *
         * Owned contents are frame-local by default. Declare every access and initialize
         * the contents before reading them. Use CreatePersistentResource for exports or
         * in-place accumulation and CreateTemporalResource for double-buffered history.
         *
         * @param desc An RHIBufferDesc or RHITextureDesc for owned storage. For borrowed
         * buffers, textures and acceleration structures, prefer ImportResource(name, ptr).
         *
         * @note ALWAYS ENSURE that your IMPORTED resources OUTLIVE the @ref Renderer. There's
         *       NO reference counting or tracking of the underlying resource lifetime.
         */
        template <typename T>
        [[nodiscard]] ResourceHandle CreateResource(StringView name, T const& desc)
        {

            CHECK(mState == State::Setup);

            ResourceHandle index = mSetup->trackedResources.size();
            mSetup->trackedResources.emplace_back(index, name, desc, mAllocator);
            return mSetup->trackedResources.size() - 1;
        }
        template <typename T>
        [[nodiscard]] ResourceHandle CreatePersistentResource(StringView name, T const& desc)
        {
            static_assert(std::is_same_v<T, RHIBufferDesc> || std::is_same_v<T, RHITextureDesc>);
            const auto handle = CreateResource(name, desc);
            mSetup->trackedResources[handle].persistent = true;
            return handle;
        }
        template <typename T>
        [[nodiscard]] ResourceHandle ImportResource(StringView name, T* resource)
        {
            return CreateResource(name, resource);
        }
        /**
         * @brief Creates a double-buffered resource with frame-relative handles.
         *
         * Current() resolves to the resource written this frame and Previous() resolves to
         * the resource written one frame earlier. Initialize every subresource that
         * Previous() reads. The graph may lend the slot to scratch before the first
         * Current() write or after the final Previous() read.
         */
        template <typename T>
        [[nodiscard]] TemporalResourceHandle CreateTemporalResource(StringView name, T const& desc)
        {
            static_assert(std::is_same_v<T, RHIBufferDesc> || std::is_same_v<T, RHITextureDesc>,
                          "Temporal resources currently support owned buffers and textures only");
            CHECK(mState == State::Setup);

            ResourceHandle current = CreateResource(Format("{} [0]", name), desc);
            ResourceHandle previous = CreateResource(Format("{} [1]", name), desc);
            ResourceHandle family = mSetup->temporalResources.size();
            mSetup->temporalResources.push_back({{current, previous}, mFrameSwapped});
            mSetup->trackedResources[current].temporalFamily = family;
            mSetup->trackedResources[current].temporalFramesAgo = 0;
            mSetup->trackedResources[previous].temporalFamily = family;
            mSetup->trackedResources[previous].temporalFramesAgo = 1;
            return TemporalResourceHandle(current, previous);
        }
        /**
         * @brief Creates a sampler with the specified name and descriptor.
         *
         * This is only available at Setup time.
         * No allocation is performed until EndSetup() is called.
         *
         * @ref createSampler() should be generally preferred over this.
         */
        [[nodiscard]] ResourceHandle CreateSampler(RHIDeviceSampler::SamplerDesc const& desc) const;
#pragma region Resource Binding
        /**
         * @brief Declares an inter-pass dependency, where the *other* pass should execute-before the current pass.
         * @note  This is especially useful with passes without in-graph resource dependency, or the transitions are
         *        difficult to track within the Renderer.
         *        The GPU observes this dependency. CPU recording jobs can still run concurrently.
         */
        void BindPass(PassHandle pass, PassHandle other);
        /// Submit an independent producer of downstream work first, allowing the two queues to overlap.
        /// This keeps the earlier pass live. Use BindPass for dependencies that require a device wait.
        void OrderPassSubmission(PassHandle pass, PassHandle earlier);
        /**
         * @brief Binds shader file path to a certain pass at a certain stage.
         *
         * This is only available at Setup time.
         * No allocation, or parsing of shader is performed until EndSetup() is called.
         *
         * Shaders are unique per stage, and may be omitted e.g. there's only a copy.
         *
         * @param specializationData Binary blob of specialization data, if any. Must be bound in shader at
         *                           ID 0, offset 0.
         */
        void BindShader(PassHandle pass, RHIShaderStage stage, StringView entry_point, StringView shader_path,
                        Span<const char> specializationData = {}, uint32_t rtHitGroupIndex = 0,
                        RHIPipelineState::PipelineStateDesc::RayTracingHitGroupType rtHitGroupType =
                            RHIPipelineState::PipelineStateDesc::RayTracingHitGroupType::Triangles) const;
        /**
         * @brief Declares a range of Push Constant used in a stage.
         *
         * This is only available at Setup time.
         *
         * You MUST bind a valid range if Push Constants are used in shaders,
         * i.e. before calling CmdSetPushConstant()
         */
        void BindPushConstant(PassHandle pass, RHIShaderStage stage, size_t offset, size_t size) const;
        /**
         * @brief Associates Vertex Input description with this pass.
         *
         * This is only available at Setup time.
         *
         * This only applies to passes on Graphics queues. And will CHECK
         * otherwise.
         *
         * You MUST bind a valid VertexInput at creation time if cmd->Draw[Indexed]
         * is used.
         *
         * This can be automatically bound to the pipeline with CmdBeginGraphics().
         */
        void BindVertexInput(PassHandle pass, RHIPipelineState::PipelineStateDesc::VertexInput const& info) const;
        /**
         * @brief Binds a uniform buffer to a specified binding point in a rendering pass.
         *
         * This is only available at Setup time.
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         *
         * This can be automatically bound to the pipeline with CmdSetPipeline()
         */
        void BindBufferUniform(PassHandle pass, ResourceHandle buffer, RHIPipelineStage stage,
                               StringView bind_point) const;
        /**
         * @brief Binds a read-only storage buffer to a specified binding point.
         *
         * This is only available at Setup time.
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         *
         * This can be automatically bound to the pipeline with CmdSetPipeline()
         */
        void BindBufferStorageRead(PassHandle pass, ResourceHandle buffer, RHIPipelineStage stage,
                                   StringView bind_point) const;
        /**
         * @brief Binds a buffer for unordered (UAV) access from shaders (read and/or write in any order).
         *
         * This is only available at Setup time.
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         *
         * This can be automatically bound to the pipeline with CmdSetPipeline()
         */
        void BindBufferUnordered(PassHandle pass, ResourceHandle buffer, RHIPipelineStage stage,
                                 StringView bind_point) const;
        /**
         * @brief Declares this pass has shaders that will read from this buffer.
         * e.g. Vertex, Index
         *
         * This by itself has no effect on binding. You need to call
         * cmd->BindVertexBuffer(), cmd->BindIndexBuffer() at Record time to
         * use the buffer.
         */
        void BindBufferShaderRead(PassHandle pass, ResourceHandle buffer, RHIPipelineStage stage) const;
        /**
         * @brief Declares that this pass will consume this buffer as the source of an indirect draw/dispatch command.
         *
         * This does not bind the buffer to any shader. You must call cmd->DrawIndirect(),
         * cmd->DrawMeshTasksIndirect(), or cmd->DispatchIndirect() at Record time to consume it.
         */
        void BindBufferIndirectRead(PassHandle pass, ResourceHandle buffer) const;
        /**
         * @brief Declares that this pass will write to the buffer via copy.
         *
         * This MUST be called before calling cmd->CopyBuffer(), etc. at Record time.
         */
        void BindBufferCopyDst(PassHandle pass, ResourceHandle buffer) const;
        /**
         * @brief Declares that this pass will read from the buffer via copy
         *
         * This MUST be called before calling cmd->CopyBuffer(), etc. at Record time.
         */
        void BindBufferCopySrc(PassHandle pass, ResourceHandle buffer) const;
        /**
         * @brief Binds a sampler to the shader.
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         */
        void BindTextureSampler(PassHandle pass, ResourceHandle sampler, StringView bind_point) const;
        /**
         * @brief Binds an externally managed descriptor set that this pass writes.
         *
         * This creates an execution dependency from the previous writer of the same layout.
         * It does not transition or otherwise synchronize the descriptor set's resources.
         * Call @ref CmdBindDescriptorSet at Record time to bind the set.
         *
         * @param reading_layout If provided, the @ref Renderer will ensure this pass become the new writer of `reading_layout`
         *                       as well as a dependency of the last writer of `reading_layout` and `layout`.
         * @param binding_index Binding in the supplied layout; shader coordinates are relocated to match it.
         * @param set_name Logical set identity for sharing a multi-binding layout; defaults to `bind_point`.
         */
        void BindDescriptorSetWrite(PassHandle pass, StringView bind_point, RHIDeviceDescriptorSetLayout* layout,
                                    RHIDeviceDescriptorSetLayout* reading_layout = nullptr,
                                    uint32_t binding_index = 0, StringView set_name = {});
        /**
         * @brief Declares an external descriptor-set write without binding it to a pipeline.
         *
         * This only establishes pass dependencies. Resource transitions remain the caller's responsibility.
         */
        void BindDescriptorSetWrite(PassHandle pass, RHIDeviceDescriptorSetLayout* layout,
                                    RHIDeviceDescriptorSetLayout* reading_layout = nullptr);
        /**
         * @brief Binds an externally managed descriptor set that this pass reads.
         *
         * This creates an execution dependency from the last writer of the same layout.
         * It does not transition or otherwise synchronize the descriptor set's resources.
         * Call @ref CmdBindDescriptorSet at Record time to bind the set.
         *
         * @param binding_index Binding in the supplied layout; shader coordinates are relocated to match it.
         * @param set_name Logical set identity for sharing a multi-binding layout; defaults to `bind_point`.
         */
        void BindDescriptorSetRead(PassHandle pass, StringView bind_point, RHIDeviceDescriptorSetLayout* layout,
                                   uint32_t binding_index = 0, StringView set_name = {});
        /**
         * @brief Marks a pass as "uncullable", meaning it will always be executed even if it has no dependencies.
         *
         * This is useful for passes that produces resources that's *only* used on the next frame, or have side effects
         * that are not tracked by the Renderer, e.g. async readback, timestamp queries, etc.
         */
        void MakePassUncullable(PassHandle pass) const;
        /**
         * @brief Binds a texture as a Shader Resource View (read-only sampling / fetch).
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         *
         * No view is created until EndSetup() is called.
         */
        void BindTextureSRV(PassHandle pass, ResourceHandle texture, StringView bind_point, RHIPipelineStage stage,
                            RHITextureViewDesc const& desc) const;
        /**
         * @brief Binds a texture for unordered (UAV) read-write access in shaders.
         *
         * Bind points are effectively shader variable names, which will be automatically dereferenced.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         *
         * Declares ShaderRead | ShaderWrite access and sets layout to General (or equivalent),
         * bound as StorageImage, and creates a view.
         *
         * No view is created until EndSetup() is called.
         */
        void BindTextureUAV(PassHandle pass, ResourceHandle texture, StringView bind_point, RHIPipelineStage stage,
                            RHITextureViewDesc const& desc) const;
        // Declare a view for a pass which supplies its own descriptor sets.
        ResourceHandle BindTextureShaderView(PassHandle pass, ResourceHandle texture, RHIPipelineStage stage,
                                             RHITextureViewDesc const& desc, bool writable) const;
        /**
         * @brief Declares a shader read dependency for a texture without creating an internal binding.
         *
         * Use this when an external descriptor set samples a renderer-managed texture.
         */
        void BindTextureShaderRead(PassHandle pass, ResourceHandle texture, RHIPipelineStage stage,
                                   RHITextureSubresourceRange const& range) const;
        /**
         * @brief Binds a texture as a Render Target View (color attachment) for a graphics pass.
         *
         * The pass must execute on a graphics-capable queue. Multiple RTVs may be bound.
         * Returns the created/assigned view handle (auto-created if needed).
         *
         * This can be automatically bound to the pipeline with CmdBeginGraphics().
         *
         * The order of multiple render targets is the same as the insertion order of the RTVs.
         */
        void BindTextureRTV(PassHandle pass, ResourceHandle texture, RHITextureViewDesc const& desc,
                            RHIPipelineState::PipelineStateDesc::Attachment::Blending const& blending = {}) const;
        /**
         * @brief Binds a texture as a Depth-Stencil View for a graphics pass.
         *
         * Only one DSV may be active per pass. Layout transitions include depth / stencil write or read.
         * A read-only DSV preserves depth and can also be sampled via BindTextureSRV in the same pass.
         *
         * This can be automatically bound to the pipeline with CmdBeginGraphics().
         */
        void BindTextureDSV(PassHandle pass, ResourceHandle texture, RHITextureViewDesc const& desc,
                            bool readOnly = false) const;
        /**
         * @breif Binds the backbuffer as the first Render Target.
         * @note  If this is used, the first RTV will always be the Backbuffer itself.
         *
         *        This can be automatically bound to the pipeline with CmdBeginGraphics().
         */
        void BindBackbufferRTV(PassHandle pass,
                               RHIPipelineState::PipelineStateDesc::Attachment::Blending const& blending = {}) const;
        /**
         * @brief Binds the backbuffer as RW access to the named shader variable.
         * @note Its descriptor set is allocated automatically after generated and external sets.
         */
        void BindBackbufferUAV(PassHandle pass, StringView bind_point) const;
        /**
         * @brief Declares that this pass will write to the texture via copy / blit (transfer destination).
         *
         * Sets TransferWrite access over the specified subresource range (all if empty).
         * No view is created; raw resource state tracking is updated.
         */
        void BindTextureCopyDst(PassHandle pass, ResourceHandle texture,
                                RHITextureSubresourceRange const& range = {}) const;
        /**
         * @brief Declares that this pass will read from the texture via copy / blit (transfer source).
         *
         * Sets TransferRead access over the specified subresource range (all if empty).
         * No view is created; raw resource state tracking is updated.
         */
        void BindTextureCopySrc(PassHandle pass, ResourceHandle texture,
                                RHITextureSubresourceRange const& range = {}) const;
        /**
         * @brief Declares that this pass will build, or update the AS.
         */
        void BindAccelerationStructureWrite(PassHandle pass, ResourceHandle as) const;
        /**
         * @brief Declares that this pass has shaders that will read from this AS.
         *
         * Multiple bind declarations to the same bind point will create array-style bindings,
         * indexed by order of declaration.
         */
        void BindAccelerationStructureSRV(PassHandle pass, ResourceHandle as, RHIPipelineStage stage,
                                          StringView bind_point) const;

#pragma endregion
#pragma region PSO Flags
        /**
         * @brief Sets the rasterizer and depth-stencil state for a graphics pass.
         *
         * If shaders are bound to the pass, a pipeline state object will be automatically created.
         * The parameters here will be used for the PSO creation, instead of the defaults.
         */
        void PassSetRasterizerFlags(PassHandle pass,
                                    RHIPipelineState::PipelineStateDesc::Rasterizer const& rasterizer = {},
                                    RHIPipelineState::PipelineStateDesc::DepthStencil const& depth_stencil = {}) const;
        /**
         * @brief Sets the input assembly topology for a graphics pass (TriangleList, LineList, etc.).
         */
        void PassSetTopology(PassHandle pass, RHIPipelineState::PipelineStateDesc::Topology topology) const;
#pragma endregion
        /**
         * @brief Finish setting up the render graph.
         *
         * The **last** created pass is used as the epilogue (final) pass,
         * and will be used to determine active passes and resource lifetimes.
         *
         * You must call this before Execute().
         *
         * @param wait Wait for pipeline state compilation before returning.
         * @return A barrier covering all pipeline state compilation jobs.
         */
        Core::JobBarrier EndSetup(bool wait = true);
#pragma endregion
#pragma region Diagnostics
        // Stable addresses used as RHIResourceDesc::userData for renderer-owned allocations.
        static constexpr char kTextureAllocationTag[] = "Renderer Textures";
        static constexpr char kBufferAllocationTag[] = "Renderer Buffers";

        struct MemoryStat
        {
            String name;
            size_t bytes;
        };
        void DbgGetMemoryStatistics(Vector<MemoryStat>& outStats) const;
        [[nodiscard]] TransientMemoryStats const& GetTransientMemoryStats() const { return mTransientMemory; }
#pragma endregion
#pragma region Swapchain
        /**
         * @brief Get the @ref RHIDevice this @ref Renderer was constructed with.
         */
        // All command lists using this graph and its outputs have completed. Destroy it before recording again.
        void ReleaseAfterGPUCompletion() { mWaitIdle.mDevice = nullptr; }
        [[nodiscard]] RHIDevice* GetDevice() const { return mDevice.Get(); }
        [[nodiscard]] PipelineCache& GetPipelineCache() const { return *mDesc.sharedPipelineCache; }
        /**
         * @brief Get the @ref RHIApplication this @ref Renderer was constructed with.
         */
        [[nodiscard]] const RHIApplication* GetApplication() const { return &mDevice->mApp; }
        /**
         * @brief Get the current swapchain extents.
         * @note Requires a bound swapchain. Headless callers should track extents themselves.
         */
        [[nodiscard]] RHIExtent2D GetSwapchainExtent() const
        {
            CHECK(mSwapchain && "Swapchain not initialized");
            return mSwapchain->mDesc.extents;
        }
        /**
         * @brief Get the current swapchain extents as a 3D extent with depth 1.
         * @note Requires a bound swapchain. Headless callers should track extents themselves.
         */
        [[nodiscard]] RHIExtent3D GetSwapchainExtent3D() const
        {
            CHECK(mSwapchain && "Swapchain not initialized");
            auto xy = mSwapchain->mDesc.extents;
            return {xy.x, xy.y, 1};
        }
#pragma endregion
#pragma region Render Graph Runtime
        /**
         * @brief Dereference a resource handle to its underlying RHI resource.
         *
         * This should only be called inside a pass's Record() function, or after EndSetup().
         *
         * @note Passes that use DerefResource() on a resource that was not declared with
         * Bind...() or Declare...() in the pass *may* be allowed, but the behaviour is undefined as
         * the transitions will then not be tracked.
         *
         * @note Resolve per frame. A frame-local handle can alternate between two objects.
         * @note This returns a rvalue @ref Variant - do not use a reference to the return value!
         */
        [[nodiscard]] Variant<RHIBuffer*, RHITexture*, RHIAccelerationStructure*>
        DerefResource(const ResourceHandle handle) const
        {
            return DerefResourceAtFrame(handle, mFrameSwapped);
        }
        /**
         * @brief Dereference a texture view handle to its underlying RHI texture view.
         *
         * This should only be called inside a pass's Record() function, or after EndSetup().
         */
        [[nodiscard]] RHITextureView* DerefTextureView(const ResourceHandle handle) const
        {
            return DerefTextureViewAtFrame(handle, mFrameSwapped);
        }
        /**
         * @brief Dereference a sampler handle to its underlying RHI sampler.
         *
         * This should only be called inside a pass's Record() function, or after EndSetup().
         */
        [[nodiscard]] RHIDeviceSampler* DerefSampler(const ResourceHandle handle) const
        {
            CHECK(mSetup && handle < mSetup->trackedSamplers.size());
            return mResources->samplers[handle].Get();
        }
        /**
         * @brief Dereference the automatically built pipeline state object handle associated with a given pass.
         */
        [[nodiscard]] RHIPipelineState* DerefPipelineState(const PassHandle pass) const
        {
            CHECK(mSetup && pass < mSetup->trackedPasses.size());
            auto& tpass = mSetup->trackedPasses[pass];
            return tpass.pso.Get();
        }
        /**
         * @brief Dereference the built descriptor sets associated with a given pass
         */
        [[nodiscard]] Vector<RHIDeviceDescriptorSet*> const& DerefDescriptorSets(const PassHandle pass) const
        {
            CHECK(mSetup && pass < mSetup->trackedPasses.size());
            auto& tpass = mSetup->trackedPasses[pass];
            return tpass.pDescriptorSets;
        }
        /**
         * @return The backing general-purpose allocator used for the Renderer
         */
        [[nodiscard]] Allocator* GetAllocator() const { return mAllocator; }
#pragma endregion
#pragma region Command Recording Helpers
        /**
         * @brief Helper that retrieves the local size declared by a compute pass.
         *
         * Calling this on a non-CS/Task/Mesh bound queue is incorrect, and will CHECK.
         */
        [[nodiscard]] RHIExtent3D CmdGetComputeLocalSize(PassHandle pass) const;
        /**
         * @brief Helper that dispatches a compute shader with the specified **THREAD** count
         * @note  To dispatch groups - use @ref RHICommandList::Dispatch as is!
         * @note A valid @ref CmdSetPipeline call MUST be made before this, or the behaviour is undefined.
         *
         * This is equivalent to calling:
         * @code{.cpp}
         *     auto local_size = CmdGetComputeLocalSize(pass);
         *     cmd->Dispatch(
         *         (thread_size.x + local_size.x - 1) / local_size.x,
         *         (thread_size.y + local_size.y - 1) / local_size.y,
         *         (thread_size.z + local_size.z - 1) / local_size.z
         *     );
         * @endcode
         */
        void CmdDispatch(PassHandle pass, RHICommandList* cmd, RHIExtent3D thread_size) const;
        /**
         * @brief Helper that sets the current pass's PSO and descriptor sets
         * to the current command list.
         */
        void CmdSetPipeline(PassHandle pass, RHICommandList* cmd) const;
        /**
         * @brief Helper that binds a single descriptor set to the current command list.
         */
        void CmdBindDescriptorSet(PassHandle pass, RHICommandList* cmd, uint32_t set_index,
                                  RHIDeviceDescriptorSet* descriptor_set) const;
        /**
         * @brief Helper that binds a single descriptor set to the set of the specified bind point.
         *
         * @note For this to work, the descriptor set MUST have been bound at Setup time with
         * @ref BindDescriptorSetRead() or @ref BindDescriptorSetWrite().
         */
        void CmdBindDescriptorSet(PassHandle pass, RHICommandList* cmd, StringView bind_point,
                                  RHIDeviceDescriptorSet* descriptor_set) const;
        /**
         * @brief Helper that pushes correct descriptor sets and PSO to the current command list, and
         * pushes correct BeginGraphics() commands with declared RTVs and DSVs to the current command list.
         *
         * @note: There MUST be a matching @ref RHICommandList::EndGraphics() call AFTER calling this, or the behaviour
         * is undefined.
         * @note: The Pipeline state MUST be set with @ref CmdSetPipeline() AFTER calling this, or the behaviour
         * is undefined.
         */
        void CmdBeginGraphics(PassHandle pass, RHICommandList* cmd, RHIExtent2D const& extent,
                              Span<const RHIColorAttachmentLoad> rtv_loads = {},
                              RHIDepthAttachmentLoad dsv_load = {RHIAttachmentLoadOp::Clear, {0.0f, 0u}});
        /**
         * @brief Helper that sets a Push Constant range data with a single l-value.
         * @note A valid @ref CmdSetPipeline call MUST be made before this, or the behaviour is undefined.
         * @note The @ref stage param must overlap with at least one stage that the PSO was created with,
         *       and must be a subset of a range declared with @ref BindPushConstant(), or the behaviour is undefined.
         */
        template <typename T>
        void CmdSetPushConstant(PassHandle pass, RHICommandList* cmd, RHIShaderStage stage, size_t offset,
                                T const& data)
        {
            CHECK(mState == State::Execute);
            auto& tpass = mSetup->trackedPasses[pass];
            cmd->PushConstant(tpass.pso.Get(), stage, static_cast<uint32_t>(offset),
                              {reinterpret_cast<const char*>(&data), sizeof(T)});
        }
#pragma endregion
#pragma region Frame Execution
        /**
         * @brief Retrieves the current state of the renderer.
         */
        [[nodiscard]] State GetState() const { return mState; }
        /**
         * @brief Get the number of frames that can be simultaneously in-flight.
         */
        [[nodiscard]] uint32_t GetFrameSwaps() const { return mFrameSwaps; }
        /**
         * @brief Retrieves the current frame number.
         *
         * This value is updated at @ref EndExecute(), and is guaranteed
         * to be monotonic.
         */
        [[nodiscard]] uint64_t GetFrame() const { return mFrameSwapped; }
        /**
         * @brief Returns whether Previous() contains a frame produced since the last invalidation.
         */
        [[nodiscard]] bool IsPreviousValid(TemporalResourceHandle resource) const;
        /**
         * @brief Invalidates Previous() until the current frame has produced a replacement.
         *
         * Must be called outside frame execution.
         */
        void InvalidateTemporalResource(TemporalResourceHandle resource);
        /**
         * @brief Retrieves the current swap index at the time of @ref ExecuteFrame().
         *
         * This value is associated with the current frame in flight.
         * It's guaranteed to be less than @ref GetFrameSwaps(), and starts from 0.
         *
         * @note This value is updated at @ref BeginExecute(), and remains
         *       the same until the next @ref BeginExecute() call.
         * @note See also @ref GetSync
         */
        [[nodiscard]] uint32_t GetSwap() const { return mCurrentSwap; }
        /**
         * @brief Retrieves the current synchronization index.
         *
         * This value is associated with the current synchronization primitives at the current time.
         * It's guaranteed to be less than @ref GetFrameSwaps(), and starts from 0.
         *
         * @note Values this returns can be used to index into per-swap resources,
         *       and is guaranteed to be not used by the GPU with values acquired
         *       after @ref BeginExecute(), and before @ref EndExecute().
         * @note This value is updated at @ref BeginExecute(), and remains
         *       the same until the next @ref BeginExecute() call.
         * @note This value is guaranteed to be monotonic.
         */
        [[nodiscard]] uint64_t GetSync() const { return mCurrentSync; }
        /** @brief Logical descriptions remain available after setup, even when storage has been reused. */
        [[nodiscard]] Span<const TrackedResource> GetTrackedResources() const
        {
            CHECK(mSetup);
            return mSetup->trackedResources;
        }
        /**
         * @brief Retrieves an internal tracked pass associated with the given handle, read-only.
         */
        TrackedPass const& GetTrackedPass(PassHandle pass)
        {
            CHECK_MSG(mSetup && pass < mSetup->trackedPasses.size(), "No passes available or out of bounds");
            return mSetup->trackedPasses[pass];
        }
        /**
         * @brief Returns whether async compute is enabled.
         *
         * If this returns false, all passes will be executed on the graphics queue,
         * and any queue hints passed during pass creation will be ignored.
         */
        [[nodiscard]] bool IsAsyncComputeEnabled() const { return mDesc.asyncCompute; }
        /**
         * @brief Returns whether a swapchain is bound.
         *
         * If this returns false, the Renderer is headless: no backbuffer waits/signals are
         * scheduled, and any passes that attempt to bind the backbuffer (@ref BindBackbufferRTV /
         * @ref BindBackbufferUAV) will CHECK at setup time.
         *
         * Acquire/Present are always the caller's responsibility when a swapchain is bound.
         */
        [[nodiscard]] bool IsPresentEnabled() const { return mSwapchain.IsValid(); }
        /**
         * @brief Update the swapchain to a new one.
         * You must call this when the window is resized or the swapchain is invalidated.
         *
         * @note This call will block if pending GPU work exists.
         *
         * @note Calling this before @ref BeginSetup only records the swapchain; setup binds it.
         *
         * @note You may want to re-create the entire @ref Renderer instead if your resources depend on
         *       the backbuffer size.
         */
        void SetSwapchain(RHIDeviceHandle<RHISwapchain> swapchain);
        /**
         * @brief Returns the currently used @ref RHISwapchain object.
         */
        RHISwapchain* GetSwapchain() const { return mSwapchain.Get(); }

        /**
         * @brief Binary semaphore signaled when GPU work for the current swap image is complete.
         */
        [[nodiscard]] RHIDeviceHandle<RHIDeviceSemaphore> GetRenderCompleteSemaphore() const;

        /**
         * @brief Blocks until the **most recently submitted** frame has finished executing on the GPU.
         *
         * This waits on the graphics / compute fences associated with the previous frame
         * (i.e. the frame submitted by the last @ref EndExecute() call), without resetting them
         * or advancing any per-frame state.
         *
         * Typical use cases:
         *  - Safely accessing GPU resources written by the previous frame from the CPU.
         *  - Forcing serialization between frames for debugging / profiling.
         *
         * @note Usage should be generally avoided in hot paths.         
         * @note This is a no-op if no frame has been submitted yet, or if the previous frame
         *       had no graphics / compute work scheduled.
         * @note This MUST NOT be called between @ref BeginExecute() and @ref EndExecute().
         *       It is safe to call in @ref State::PostSetup (i.e. after @ref EndSetup() or
         *       @ref EndExecute(), and before the next @ref BeginExecute()).
         * @note This does NOT wait for *all* in-flight frames; use @ref WaitIdle() / device idle
         *       for that.
         */
        void WaitForFrame();
        /**
         * @brief Begins execution for a headless (no swapchain) frame.
         *
         * Resets the temporary execution allocator and selects the default swap index (0) with no
         * acquire semaphore. This is the public entry point for headless renderers; see
         * @ref IsPresentEnabled().
         *
         * @note This MUST be called before entering Execute* functions.
         * @note This delegates to the private core @ref BeginExecute(uint32_t, RHIDeviceSemaphore*)
         *       with default arguments.
         */
        void BeginExecute();
        /**
         * @brief Convenience overload for the common present loop.
         * Waits for the synchronization slot being reused, then acquires the next swapchain image.
         * @return Acquire result; only enters Execute on RHISwapchainResultMayPresent.
         */
        RHISwapchainResult BeginExecute(Presenter* presenter);
        /**
         * @brief Executes all passes in the render graph for one frame.
         *
         * This includes recording command lists and submitting them to the appropriate queues.
         * The first submit using a swapchain image waits for acquisition. The last graphics submit
         * signals the render-complete semaphore for the caller to present.
         *
         * @note This is asynchronously executed - the function will return
         *       once all passes have been *scheduled* for recording.
         *       @ref EndExecute() is the synchronization point for the frame.
         *       Meaning - if work is required during the frame, you can do it *after*
         *       @ref ExecuteFrame() and *before* @ref EndExecute() to overlap recording work.
         * @note This MUST be called after BeginExecute(), and before EndExecute().      
         */
        void ExecuteFrame();
        /**
         * @brief Ends the execution phase and performs GPU submission.
         * @param waitQueues Device queues on which subsequent submissions must see this frame's work.
         *        The renderer's timeline semaphores must remain alive until these GPU waits complete.
         * @param waitFences Optional unsignaled fences, one per wait queue. These cover the
         *        handoffs too, so the caller can safely retire a short-lived graph without device idle.
         * @note This MUST be called after ExecuteFrame(), and before BeginExecute() of the next frame.
         * @note This function will block until all command list recording is finished, but will NOT wait for GPU.
         * @note Does not Present; the caller must Present using @ref GetRenderCompleteSemaphore.
         */
        void EndExecute(Span<RHIDeviceQueue* const> waitQueues = {}, Span<RHIDeviceFence* const> waitFences = {});
#pragma endregion
#pragma region Debugging
        struct DebugGraphNode
        {
            StringView name;
            PassHandle handle{kInvalidHandle};
            RHIDeviceQueueType queue{RHIDeviceQueueType::Undefined};
            bool used{};
            bool epilogue{};
            size_t depth{};
            size_t ord{};
            int groupIndex{};
            uint64_t signalOrdinal{};
            uint64_t waitOrdinal{}; // Zero means no same-frame wait on the other queue.
        };
        struct DebugGraphEdge
        {
            PassHandle consumer{kInvalidHandle};
            PassHandle producer{kInvalidHandle};
            StringView resourceName;
        };
        void DbgGetGraph(Vector<DebugGraphNode>& outNodes, Vector<DebugGraphEdge>& outEdges) const;
        [[nodiscard]] String DbgDumpGraphviz() const;
        [[nodiscard]] String DbgDumpActivePasses() const;
        [[nodiscard]] String DbgDumpExecutionGroups() const;
        /**
         * @brief Retrieves timings for all passes executed in the **last** frame
         *        associated with the specified sync index.
         *        The values are refreshed upon @ref BeginExecute() call.
         * @note  The values are laid out as follows:
         *        [pass 0 start tick] [pass 0 end tick] [pass 1 start tick] [pass 1 end tick] ...
         *        Starts include graph barriers. With profilePassSetup, commandStarts receives one tick per
         *        pass handle after graph transitions, before Record(). This is a pipeline marker, not a
         *        measurement of isolated shader time. Queue stalls and concurrent work can affect either interval.
         * @note  Empty spans indicate unavailable timing data. Unwritten query slots are zero.
         */
        Span<const uint64_t> DbgProfilePassTiming(uint64_t sync, float& resolutionNS,
                                                  Span<const uint64_t>* commandStarts = nullptr) const;

#pragma endregion
    };
    ENUM_NAME_CONV_BEGIN(Renderer::State)
    ENUM_NAME(Undefined);
    ENUM_NAME(Setup);
    ENUM_NAME(PostSetup);
    ENUM_NAME(Execute);
    ENUM_NAME_CONV_END();
} // namespace Foundation::RenderCore
