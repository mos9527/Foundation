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
 * 2. *First Fit Decreasing* selects the allocation. Pack() visits scratch in
 *    decreasing size order, breaking ties by handle. It takes the first compatible
 *    allocation that fits or opens a new one. The first occupant owns the backing.
 *
 * 3. *Best Fit* selects the offset within an allocation. Offset sorts and merges
 *    ranges blocked by unordered occupants, then picks the smallest hole that fits
 *    after alignment. ZeroOffset requires every occupant to be ordered with the
 *    candidate. Auto picks the smaller valid plan for each history policy.
 *
 * 4. *Ping-Pong Aliasing* reserves Current from its first write to frame exit and
 *    Previous from frame entry to its last read. Scratch in either gap follows its
 *    owner on both parities. Ties favor exclusive history, then zero offsets.
 *
 * 5. *Alias Barriers* synchronize overlapping byte ranges. After binding and any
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
            ResourceLifetime lifetime;
            ResourceHandle partner{kInvalidHandle}; // Other physical slot of a history allocation.
            bool IsHistory() const { return partner != kInvalidHandle; }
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

        bool Ordered(Candidate const& a, Candidate const& b)
        {
            return a.lifetime.EndsBefore(b.lifetime) || b.lifetime.EndsBefore(a.lifetime);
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

        Plan Pack(Span<const Candidate> items, bool offsets, bool lendHistory, Allocator* allocator)
        {
            Plan plan(allocator);
            Vector<Vector<size_t>> blocks(allocator);
            Vector<Range> blocked(allocator);
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto const& item = items[i];
                // Each history slot owns a distinct allocation. Only scratch can join it.
                if (item.IsHistory())
                {
                    if (lendHistory)
                        blocks.emplace_back(allocator).push_back(i);
                    plan.placements.push_back({i, 0});
                    plan.bytes += item.memory.size;
                    continue;
                }
                for (auto& block : blocks)
                {
                    const size_t owner = block.front();
                    if (!Compatible(items[owner], item))
                        continue;
                    blocked.clear();
                    for (size_t j : block)
                    {
                        if (Ordered(items[j], item))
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

        bool OverlapsBytes(Span<const Candidate> items, Span<const Placement> placements, size_t i, size_t j)
        {
            auto a = placements[i], b = placements[j];
            return a.offset < b.offset + items[j].memory.size && b.offset < a.offset + items[i].memory.size;
        }

        bool Validate(Span<const Candidate> items, Plan const& plan)
        {
            if (plan.placements.size() != items.size())
                return false;
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto const [owner, offset] = plan.placements[i];
                auto const& item = items[i];
                if (owner > i || plan.placements[owner].owner != owner || (owner == i && offset) ||
                    (item.IsHistory() && owner != i) || !Compatible(items[owner], item) ||
                    offset % item.memory.alignment || offset > items[owner].memory.size - item.memory.size)
                    return false;
                for (size_t j = 0; j < i; ++j)
                    if (plan.placements[j].owner == owner && OverlapsBytes(items, plan.placements, i, j) &&
                        !Ordered(item, items[j]))
                        return false;
            }
            return true;
        }

        // Consider the exclusive plans first. A tie keeps their simpler bindings.
        // Within each pair of plans, prefer zero offsets on a tie.
        Vector<Placement> SelectPlacements(Span<const Candidate> items, RendererDesc const& desc,
                                           TransientMemoryStats& stats, Allocator* allocator)
        {
            using enum TransientMemoryMode;
            const auto mode = desc.transientMemory;
            Plan best(allocator);
            best.bytes = UINT64_MAX;
            auto consider = [&](bool offsets, bool lendHistory)
            {
                auto plan = Pack(items, offsets, lendHistory, allocator);
                if (!Validate(items, plan))
                    return;
                auto& estimate = offsets ? stats.offsetBytes : stats.zeroOffsetBytes;
                estimate = std::min(estimate, stats.allocatedBytes + plan.bytes);
                if ((mode == Auto || mode == (offsets ? Offset : ZeroOffset)) && plan.bytes < best.bytes)
                    best = std::move(plan);
            };

            stats.zeroOffsetBytes = stats.offsetBytes = stats.logicalBytes;
            consider(false, false);
            consider(true, false);
            stats.exclusiveHistoryBytes =
                best.bytes == UINT64_MAX ? stats.logicalBytes : stats.allocatedBytes + best.bytes;
            if (desc.aliasTemporal && !items.empty() && items.front().IsHistory())
            {
                consider(false, true);
                consider(true, true);
            }
            if (best.bytes == UINT64_MAX)
            {
                if (mode != Independent)
                {
                    LOG(Renderer, LogWarn, "Invalid transient memory plan, keeping independent allocations");
                    ++stats.fallbacks;
                }
                for (size_t i = 0; i < items.size(); ++i)
                    best.placements.push_back({i, 0});
            }
            return std::move(best.placements);
        }

        void CompileAliasDependencies(auto& setup, Span<const Candidate> items, Span<const Placement> placements,
                                      Allocator* allocator)
        {
            auto const& tracked = setup.trackedResources;
            // Every overlapping pair is ordered by the compiled schedule. Both directions
            // matter because the final occupant can precede the first in the next frame.
            // P1 already waits for the previous tail of the opposite queue.
            Vector<TrackedPass::AliasDependency> sources(tracked.size(), allocator);
            for (size_t i = 0; i < items.size(); ++i)
            {
                auto const& resource = tracked[items[i].handle];
                if (!resource.aliasesMemory || resource.temporalFramesAgo)
                    continue; // Current -> Previous keeps the ordinary physical state transition.
                auto const& owner = items[placements[i].owner];
                for (size_t j = 0; j < items.size(); ++j)
                {
                    // The slot used as Current today held Previous and its late scratch
                    // yesterday. Include their reads and writes before any early scratch.
                    const bool wrap = owner.IsHistory() && !tracked[owner.handle].temporalFramesAgo &&
                        items[placements[j].owner].handle == owner.partner;
                    if (i == j || (!wrap && placements[i].owner != placements[j].owner) ||
                        !OverlapsBytes(items, placements, i, j))
                        continue;
                    auto const& previous = tracked[items[j].handle];
                    auto& scope = sources[items[i].handle];
                    scope.src |= previous.stages[0] | previous.stages[1];
                    scope.crossQueue |=
                        (resource.stages[0] && previous.stages[1]) || (resource.stages[1] && previous.stages[0]);
                }
            }
            Vector<uint8_t> started(tracked.size(), 0, allocator);
            for (auto passHandle : setup.execution)
            {
                auto& pass = setup.trackedPasses[passHandle];
                const auto q = setup.executionGroups[pass.groupIndex].QueueIndex();
                auto& dependency = pass.aliasDependency;
                for (auto h : pass.resources)
                {
                    auto const& resource = tracked[h];
                    if (!resource.aliasesMemory || resource.temporalFramesAgo || (started[h] & (1u << q)))
                        continue;
                    started[h] |= 1u << q;
                    dependency.src |= sources[h].src;
                    dependency.dst |= resource.stages[q];
                    dependency.crossQueue |= sources[h].crossQueue;
                }
            }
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
            const auto bytes = DerefPhysicalResource(h).Visit([](RHIBuffer* b) { return b->GetAllocationSize(); },
                                                             [](RHITexture* t) { return t->GetAllocationSize(); },
                                                             [](RHIAccelerationStructure*) -> size_t { return 0; });
            resource.placement = {h, 0, bytes};
            return bytes;
        };

        // A Previous() read must have a producer for the same subresource in Current().
        // Keep partially declared histories exclusive even if another mip has a writer.
        auto const& families = mSetup->temporalResources;
        Vector<uint8_t> canLend(families.size(), 1, mAllocator);
        for (auto const& boundary : mSetup->boundaries)
        {
            if (boundary.resource == kInvalidHandle)
                continue;
            auto const& previous = tracked[boundary.resource];
            if (!previous.temporalFramesAgo)
                continue;
            auto const& current = tracked[families[previous.temporalFamily].slots[0]];
            auto producer = boundary.subresource == SIZE_MAX
                ? current.lastBufferState.producer
                : current.lastSubresourceStates[boundary.subresource].producer;
            if (producer == kInvalidHandle)
                canLend[previous.temporalFamily] = 0;
        }

        for (auto handle : mSetup->activeResources | std::views::keys)
        {
            auto& res = tracked[handle];
            if (res.temporalFramesAgo)
                continue; // Prepare both slots together using their identical creation parameters.
            const auto partner = ResolveResourceHandle(handle, 1);
            const bool history = partner != handle;
            auto prepare = [&](auto& desc)
            {
                auto& storage = desc.resource;
                if (res.hasGraphicsUsage && res.hasComputeUsage)
                {
                    storage.shared = true;
                    storage.sharedQueues = RHIDeviceQueueFlagsBits::Graphics | RHIDeviceQueueFlagsBits::Compute;
                }
                constexpr bool image = std::is_same_v<std::decay_t<decltype(desc)>, RHITextureDesc>;
                if (!storage.userData)
                    storage.userData = image ? kTextureAllocationTag : kBufferAllocationTag;
                if (history)
                    tracked[partner].desc = desc;
                bool eligible = !res.persistent && !res.readsInitialContents &&
                    (!history || (canLend[res.temporalFamily] && tracked[partner].lifetime.Used())) &&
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
                        items.push_back({handle, req, image, res.lifetime});
                        stats.logicalBytes += req.size;
                        if (history)
                        {
                            // A physical slot repeats the sequence
                            // early scratch -> Current -> frame boundary -> Previous -> late scratch.
                            // Extend only the placement clocks. Keep actual use clocks for diagnostics.
                            items.back().partner = partner;
                            items.back().lifetime.last = {{UINT32_MAX, UINT32_MAX}};
                            items.push_back({partner, req, image, tracked[partner].lifetime, handle});
                            items.back().lifetime.before = {};
                            stats.logicalBytes += req.size;
                        }
                        return;
                    }
                }
                auto bytes = allocate(handle, false);
                if (history)
                    bytes += allocate(partner, false);
                stats.allocatedBytes += bytes;
                stats.logicalBytes += bytes;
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

        Ranges::sort(items,
                     [](Candidate const& a, Candidate const& b)
                     {
                         if (a.IsHistory() != b.IsHistory())
                             return a.IsHistory();
                         return a.memory.size != b.memory.size ? a.memory.size > b.memory.size : a.handle < b.handle;
                     });
        auto placements = SelectPlacements(items, mDesc, stats, mAllocator);

        // Each placement is relative to a logical owner. On odd frames swap both the
        // owner and all of its borrowers. This permutation preserves every byte-range
        // and lifetime check because both backing allocations have identical requirements.
        Vector<uint8_t> owners(tracked.size(), 0, mAllocator);
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (placements[i].owner == i)
                continue;
            auto const& owner = items[placements[i].owner];
            owners[owner.handle] = 1;
            if (owner.IsHistory())
                owners[owner.partner] = 1;
        }

        for (size_t i = 0; i < items.size(); ++i)
        {
            auto handle = items[i].handle;
            const auto [ownerIndex, start] = placements[i];
            if (ownerIndex != i)
            {
                auto const& owner = items[ownerIndex];
                auto bind = [&](auto create, auto& storage)
                {
                    auto even = create(owner.handle);
                    if (!even.IsValid())
                        return false;
                    if (owner.IsHistory())
                    {
                        // Publish neither binding if either creation fails.
                        auto odd = create(owner.partner);
                        if (!odd.IsValid())
                            return false;
                        tracked[handle].alternatePhysical = objects.size();
                        objects.emplace_back(odd.Get());
                        storage.emplace_back(std::move(odd));
                        tracked[owner.partner].aliasesMemory = true;
                        ++stats.rotatingAliases;
                    }
                    objects[handle] = even.Get();
                    storage.emplace_back(std::move(even));
                    tracked[handle].aliasesMemory = tracked[owner.handle].aliasesMemory = true;
                    return true;
                };
                bool success;
                if (items[i].image)
                {
                    auto desc = tracked[handle].desc.Get<RHITextureDesc>();
                    desc.resource.isAlias = true;
                    success =
                        bind([&](ResourceHandle h)
                             { return DerefPhysicalResource(h).Get<RHITexture*>()->CreateAliasedTexture(desc, start); },
                             mResources->textureAliases);
                }
                else
                {
                    auto desc = tracked[handle].desc.Get<RHIBufferDesc>();
                    desc.resource.isAlias = true;
                    success =
                        bind([&](ResourceHandle h)
                             { return DerefPhysicalResource(h).Get<RHIBuffer*>()->CreateAliasedBuffer(desc, start); },
                             mResources->bufferAliases);
                }
                if (success)
                {
                    tracked[handle].placement = {owner.handle, start, items[i].memory.size};
                    ++stats.sharedObjects;
                    stats.nonzeroOffsets += start != 0;
                    continue;
                }
                placements[i] = {i, 0};
                ++stats.fallbacks;
            }
            stats.allocatedBytes += allocate(handle, owners[handle] != 0);
        }

        if (stats.sharedObjects)
            CompileAliasDependencies(*mSetup, items, placements, mAllocator);
        for (auto h : mSetup->activeResources | std::views::keys)
            if (tracked[h].desc.GetIf<RHIBufferDesc>() || tracked[h].desc.GetIf<RHITextureDesc>())
            {
                DerefPhysicalResource(h).Visit(
                    [&](auto* p) { p->DebugSetObjectName(Format("{} [{}]", tracked[h].name, h).c_str()); });
                if (tracked[h].alternatePhysical != kInvalidHandle)
                    DerefPhysicalResource(tracked[h].alternatePhysical)
                        .Visit([&](auto* p)
                               { p->DebugSetObjectName(Format("{} [{}] odd", tracked[h].name, h).c_str()); });
            }
        LOG(Renderer, LogDebug,
            "Graph memory (bytes) independent={} zero={} offset={} allocated={} aliases={} nonzero={} rotating={} "
            "fallback={}",
            stats.logicalBytes, stats.zeroOffsetBytes, stats.offsetBytes, stats.allocatedBytes, stats.sharedObjects,
            stats.nonzeroOffsets, stats.rotatingAliases, stats.fallbacks);
    }
} // namespace Foundation::RenderCore
