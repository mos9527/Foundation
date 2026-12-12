/**
 * @file TransientMemory.cpp
 * @brief Pack frame-local resources once at EndSetup() without adding queue waits.
 *
 * 1. *Vector Clock* orders resource lifetimes. AnalyzeLifetimes() in Renderer.cpp ticks
 *    the local clock once per pass and per group-exit transition batch. Only timeline
 *    waits import ticks from another queue. Each resource tracks the component-wise
 *    minimum before its uses and maximum after them.
 *    A and B may overlap in bytes if A.last <= B.before on every queue or vice versa.
 *    On one queue this reduces to disjoint half-open intervals.
 *
 * 2. *First Fit Decreasing* selects the allocation. Pack() visits candidates in
 *    decreasing size order, breaking ties by handle. It takes the first compatible
 *    allocation that fits or opens a new one. The first occupant owns the backing.
 *
 * 3. *Best Fit* selects the offset within an allocation. Offset sorts and merges
 *    ranges blocked by unordered occupants, then picks the smallest hole that fits
 *    after alignment. ZeroOffset requires every occupant to be ordered with the
 *    candidate. Auto picks the smaller valid plan, favoring zero offsets on ties.
 *
 * 4. *Alias Barriers* synchronize overlapping byte ranges. After binding and any
 *    fallbacks, fold overlapping pairs into barriers at first use on each queue.
 *    Include both directions for frame wrap.
 *
 * For N candidates and two queues, each ordering test is O(1). ZeroOffset, pairwise
 * validation and the overlap scan each take O(N^2) worst case. Offset can take
 * O(N^2 log N) because BestOffset() re-sorts the blocked ranges for each probe.
 * See QueueClock and ResourceLifetime in Renderer.hpp for background and references.
 */
#include "Renderer.hpp"
#include <algorithm>
#include <bit>
#include <tracy/Tracy.hpp>

namespace Foundation::RenderCore
{
    namespace
    {
        struct Candidate
        {
            ResourceHandle handle;
            RHIMemoryRequirements memory;
            bool image;
        };

        struct Placement
        {
            size_t owner;
            uint64_t offset;
        };

        struct Plan
        {
            Vector<Placement> placements;
            uint64_t bytes{};

            explicit Plan(Allocator* allocator) : placements(allocator) {}
        };

        // The first object owns the VMA allocation. Every memory type VMA could choose
        // for it must be legal for the other occupants, as must its base alignment.
        bool Compatible(Candidate const& owner, Candidate const& item)
        {
            return owner.image == item.image && owner.memory.size >= item.memory.size &&
                owner.memory.alignment % item.memory.alignment == 0 &&
                (owner.memory.memoryTypeBits & ~item.memory.memoryTypeBits) == 0;
        }

        bool Ordered(Candidate const& a, Candidate const& b, Span<const TrackedResource> resources)
        {
            auto const& x = resources[a.handle].lifetime;
            auto const& y = resources[b.handle].lifetime;
            return x.EndsBefore(y) || y.EndsBefore(x);
        }

        using Range = Pair<uint64_t, uint64_t>;

        // Only simultaneously live occupants obstruct a hole. Overlapping blocked intervals
        // are merged by advancing the cursor to the furthest end seen so far.
        uint64_t BestOffset(Vector<Range>& blocked, uint64_t capacity, RHIMemoryRequirements const& request)
        {
            Ranges::sort(blocked);
            uint64_t cursor = 0, result = UINT64_MAX, best = UINT64_MAX;
            auto consider = [&](uint64_t end)
            {
                if (end <= cursor)
                    return;
                const auto offset = (cursor + request.alignment - 1) & ~(request.alignment - 1);
                if (offset >= cursor && offset < end && request.size <= end - offset && end - cursor < best)
                {
                    best = end - cursor;
                    result = offset;
                }
            };
            for (auto const& [begin, end] : blocked)
            {
                consider(begin);
                cursor = std::max(cursor, end);
            }
            consider(capacity);
            return result;
        }

        Plan Pack(Span<const Candidate> items, Span<const TrackedResource> resources, bool offsets,
                  Allocator* allocator)
        {
            Plan plan(allocator);
            Vector<Vector<size_t>> blocks(allocator);
            Vector<Range> blocked(allocator);
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto const& item = items[i];
                for (auto& block : blocks)
                {
                    const size_t owner = block.front();
                    if (!Compatible(items[owner], item))
                        continue;
                    blocked.clear();
                    for (size_t j : block)
                    {
                        if (Ordered(items[j], item, resources))
                            continue;
                        const auto start = plan.placements[j].offset;
                        blocked.emplace_back(start, start + items[j].memory.size);
                        if (!offsets)
                            break;
                    }
                    if (!offsets && !blocked.empty())
                        continue;
                    const auto offset = BestOffset(blocked, items[owner].memory.size, item.memory);
                    if (offset == UINT64_MAX)
                        continue;
                    block.push_back(i);
                    plan.placements.push_back({owner, offset});
                    break;
                }
                if (plan.placements.size() == i)
                {
                    blocks.emplace_back(allocator).push_back(i);
                    plan.placements.push_back({i, 0});
                    plan.bytes += item.memory.size;
                }
            }
            return plan;
        }

        bool Intersects(Span<const Candidate> items, Span<const Placement> placements, size_t i, size_t j)
        {
            auto a = placements[i], b = placements[j];
            return a.owner == b.owner && a.offset < b.offset + items[j].memory.size &&
                b.offset < a.offset + items[i].memory.size;
        }

        bool Validate(Span<const Candidate> items, Span<const TrackedResource> resources, Plan const& plan)
        {
            if (plan.placements.size() != items.size())
                return false;
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto const [owner, offset] = plan.placements[i];
                auto const& item = items[i];
                if (owner > i || plan.placements[owner].owner != owner || (owner == i && offset) ||
                    !Compatible(items[owner], item) || offset % item.memory.alignment ||
                    offset > items[owner].memory.size - item.memory.size)
                    return false;
                for (size_t j = 0; j < i; ++j)
                    if (Intersects(items, plan.placements, i, j) && !Ordered(item, items[j], resources))
                        return false;
            }
            return true;
        }
    } // namespace

    void Renderer::AllocateResources()
    {
        ZoneScoped;
        auto& tracked = mSetup->trackedResources;
        auto& stats = mTransientMemory;
        auto& objects = mResources->resources;
        Vector<Candidate> items(mAllocator);
        auto allocate = [&](ResourceHandle h, bool canAlias)
        {
            auto& resource = tracked[h];
            auto create = [&](auto desc)
            {
                desc.resource.isAlias = canAlias;
                if constexpr (std::is_same_v<decltype(desc), RHIBufferDesc>)
                    objects[h] = mDevice->CreateBuffer(desc);
                else
                    objects[h] = mDevice->CreateTexture(desc);
            };
            resource.desc.VisitDefault([&](RHIBufferDesc const& d) { create(d); },
                                       [&](RHITextureDesc const& d) { create(d); });
            return DerefPhysicalResource(h).Visit([](RHIBuffer* b) { return b->GetAllocationSize(); },
                                                  [](RHITexture* t) { return t->GetAllocationSize(); },
                                                  [](RHIAccelerationStructure*) -> size_t { return 0; });
        };

        for (auto handle : mSetup->activeResources | std::views::keys)
        {
            auto& res = tracked[handle];
            auto prepare = [&](auto& desc)
            {
                auto& storage = desc.resource;
                if (res.hasGraphicsUsage && res.hasComputeUsage)
                {
                    storage.shared = true;
                    storage.sharedQueues = RHIDeviceQueueFlagsBits::Graphics | RHIDeviceQueueFlagsBits::Compute;
                }
                constexpr bool image = std::is_same_v<std::decay_t<decltype(desc)>, RHITextureDesc>;
                bool eligible = !res.persistent && !res.readsInitialContents && res.temporalFamily == kInvalidHandle &&
                    res.lifetime.Used() && storage.heap == RHIDeviceHeapType::Local && !storage.staging &&
                    !storage.coherent && storage.hostAccess == RHIResourceHostAccess::Invisible;
                if constexpr (image)
                    eligible &= desc.initialLayout == RHITextureLayout::Undefined;
                else
                    eligible &= !desc.deviceAddressTable &&
                        !(desc.usage &
                          (RHIBufferUsageBits::DeviceAddress | RHIBufferUsageBits::AccelerationStructureStorage |
                           RHIBufferUsageBits::ShaderBindingTable));
                if (eligible)
                {
                    auto query = desc;
                    query.resource.isAlias = true;
                    const auto req = mDevice->GetMemoryRequirements(query);
                    if (req.size && req.alignment && std::has_single_bit(req.alignment) && req.memoryTypeBits &&
                        !req.dedicated)
                    {
                        items.push_back({handle, req, image});
                        stats.logicalBytes += req.size;
                        return;
                    }
                }
                auto bytes = allocate(handle, false);
                stats.allocatedBytes += bytes;
                stats.logicalBytes += bytes;
                stats.offsetBytes += bytes;
                stats.zeroOffsetBytes += bytes;
            };
            if (auto* buffer = res.desc.GetIf<RHIBufferDesc>())
                prepare(*buffer);
            else if (auto* image = res.desc.GetIf<RHITextureDesc>())
                prepare(*image);
            else
                res.desc.VisitDefault([&](RHIBuffer* p) { objects[handle] = p; },
                                      [&](RHITexture* p) { objects[handle] = p; },
                                      [&](RHIAccelerationStructure* p) { objects[handle] = p; });
        }

        Ranges::sort(items, [](Candidate const& a, Candidate const& b)
                     { return a.memory.size != b.memory.size ? a.memory.size > b.memory.size : a.handle < b.handle; });
        auto zero = Pack(items, tracked, false, mAllocator);
        auto offset = Pack(items, tracked, true, mAllocator);
        stats.zeroOffsetBytes += zero.bytes;
        stats.offsetBytes += offset.bytes;
        using enum TransientMemoryMode;
        const bool zeroValid = Validate(items, tracked, zero);
        const bool offsetValid = Validate(items, tracked, offset);
        const bool useOffsets = mDesc.transientMemory == Offset ||
            (mDesc.transientMemory == Auto && offsetValid && (!zeroValid || offset.bytes < zero.bytes));
        auto& placements = useOffsets ? offset.placements : zero.placements;
        const bool enabled = mDesc.transientMemory != Independent && (useOffsets ? offsetValid : zeroValid);
        if (!enabled)
        {
            if (mDesc.transientMemory != Independent)
            {
                LOG(Renderer, LogWarn, "Invalid transient memory plan, keeping independent allocations");
                ++stats.fallbacks;
            }
            placements.resize(items.size());
            for (size_t i = 0; i < items.size(); ++i)
                placements[i] = {i, 0};
        }

        Vector<uint8_t> owners(items.size(), 0, mAllocator);
        for (size_t i = 0; i < items.size(); ++i)
            if (placements[i].owner != i)
                owners[placements[i].owner] = 1;
        for (size_t i = 0; i < items.size(); ++i)
        {
            auto handle = items[i].handle;
            const auto [owner, start] = placements[i];
            if (owner != i)
            {
                const auto parent = DerefPhysicalResource(items[owner].handle);
                auto bind = [&](auto alias, auto& storage)
                {
                    if (!alias.IsValid())
                        return false;
                    objects[handle] = alias.Get();
                    storage.emplace_back(std::move(alias));
                    return true;
                };
                bool success;
                if (items[i].image)
                {
                    auto desc = tracked[handle].desc.Get<RHITextureDesc>();
                    desc.resource.isAlias = true;
                    success =
                        bind(parent.Get<RHITexture*>()->CreateAliasedTexture(desc, start), mResources->textureAliases);
                }
                else
                {
                    auto desc = tracked[handle].desc.Get<RHIBufferDesc>();
                    desc.resource.isAlias = true;
                    success =
                        bind(parent.Get<RHIBuffer*>()->CreateAliasedBuffer(desc, start), mResources->bufferAliases);
                }
                if (success)
                {
                    ++stats.sharedObjects;
                    stats.nonzeroOffsets += start != 0;
                    continue;
                }
                placements[i] = {i, 0};
                ++stats.fallbacks;
            }
            stats.allocatedBytes += allocate(handle, owners[i] != 0);
        }

        if (stats.sharedObjects)
        {
            // Every overlapping pair is ordered by the compiled schedule. Both directions
            // matter because the final occupant can precede the first in the next frame.
            // P1 already waits for the previous tail of the opposite queue.
            Vector<TrackedPass::AliasDependency> sources(tracked.size(), mAllocator);
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto& resource = tracked[items[i].handle];
                for (size_t j = 0; j < items.size(); ++j)
                {
                    if (i == j || !Intersects(items, placements, i, j))
                        continue;
                    resource.aliasesMemory = true;
                    auto const& previous = tracked[items[j].handle];
                    auto& scope = sources[items[i].handle];
                    scope.src |= previous.stages[0] | previous.stages[1];
                    scope.crossQueue |=
                        (resource.stages[0] && previous.stages[1]) || (resource.stages[1] && previous.stages[0]);
                }
            }
            Vector<uint8_t> started(tracked.size(), 0, mAllocator);
            for (auto passHandle : mSetup->execution)
            {
                auto& pass = mSetup->trackedPasses[passHandle];
                const auto q = mSetup->executionGroups[pass.groupIndex].QueueIndex();
                auto& dependency = pass.aliasDependency;
                for (auto h : pass.resources)
                {
                    auto const& resource = tracked[h];
                    if (!resource.aliasesMemory || (started[h] & (1u << q)))
                        continue;
                    started[h] |= 1u << q;
                    dependency.src |= sources[h].src;
                    dependency.dst |= resource.stages[q];
                    dependency.crossQueue |= sources[h].crossQueue;
                }
            }
        }
        for (auto h : mSetup->activeResources | std::views::keys)
            if (tracked[h].desc.GetIf<RHIBufferDesc>() || tracked[h].desc.GetIf<RHITextureDesc>())
                DerefPhysicalResource(h).Visit(
                    [&](auto* p) { p->DebugSetObjectName(Format("{} [{}]", tracked[h].name, h).c_str()); });
        LOG(Renderer, LogDebug,
            "Graph memory (bytes) independent={} zero={} offset={} allocated={} aliases={} nonzero={} fallback={}",
            stats.logicalBytes, stats.zeroOffsetBytes, stats.offsetBytes, stats.allocatedBytes, stats.sharedObjects,
            stats.nonzeroOffsets, stats.fallbacks);
    }
} // namespace Foundation::RenderCore
