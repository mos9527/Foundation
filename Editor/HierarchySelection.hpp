#pragma once
#include "Scene.hpp"
#include <algorithm>
#include <compare>
#include <cstdint>

namespace Editor
{
    enum class PickMode { Single, Toggle, ContextMenu };

    struct HierarchyRow
    {
        enum Kind { Node, Viewport } kind{Node};
        int index{-1};
        auto operator<=>(HierarchyRow const&) const = default;
    };

    struct HierarchySelection
    {
        Set<HierarchyRow> rows{GLOBAL_ALLOC};
        HierarchyRow primary, anchor;

        int PrimaryNode() const { return primary.kind == HierarchyRow::Node ? primary.index : -1; }
        bool ContainsNode(int node) const { return rows.contains({HierarchyRow::Node, node}); }
        bool MultipleNodes() const
        {
            // Node rows sort before workspace viewports.
            return rows.size() > 1 && std::next(rows.begin())->kind == HierarchyRow::Node;
        }
        Vector<int> Nodes() const;
        FSerializedBounds FrameBounds(SceneData const& scene) const;
        void SetNodeVisibility(SceneData& scene, int node, bool shown, bool recursive) const;
        bool SetOrigins(SceneData& scene, bool geometry) const;
        static mat4 Alignment(SceneData const& scene, int primary, Transform view, bool keepRotation = false);
        static Transform TransformRoot(SceneData const& scene, int i, mat4 const& delta, bool scale, bool body);

        // Descendants follow a selected ancestor. A simulated body starts its own world-space hierarchy.
        template <class IsBody, class F>
        void ForTransformRoots(SceneData const& scene, IsBody body, F apply) const
        {
            for (auto [kind, i] : rows)
            {
                if (kind != HierarchyRow::Node)
                    continue;
                int root = i;
                while (!body(root) && scene.nodes[root].parent >= 0)
                {
                    root = scene.nodes[root].parent;
                    if (ContainsNode(root))
                        break;
                }
                if (root == i || !ContainsNode(root))
                    apply(i);
            }
        }

        void Replace(HierarchyRow row = {})
        {
            rows.clear();
            if (row.index >= 0)
                rows.insert(row);
            primary = anchor = row;
        }

        void Remove(HierarchyRow row)
        {
            rows.erase(row);
            if (primary == row)
                primary = rows.empty() ? HierarchyRow{} : *rows.begin();
            if (anchor == row)
                anchor = primary;
        }

        template <class F>
        void RemapNodes(F&& resolve)
        {
            auto remap = [&](HierarchyRow row)
            {
                if (row.kind == HierarchyRow::Node && row.index >= 0)
                    row.index = resolve(row.index);
                return row;
            };
            Set<HierarchyRow> live(GLOBAL_ALLOC);
            for (auto old : rows)
                if (auto row = remap(old); row.index >= 0)
                    live.insert(row);
            rows.swap(live);
            primary = remap(primary);
            if (primary.index < 0 && !rows.empty())
                primary = *rows.begin();
            anchor = remap(anchor);
            if (anchor.index < 0)
                anchor = primary;
        }

        void Click(HierarchyRow row, Span<const HierarchyRow> displayed, bool toggle, bool range)
        {
            if (range)
            {
                auto from = std::find(displayed.begin(), displayed.end(), anchor);
                auto to = std::find(displayed.begin(), displayed.end(), row);
                if (from != displayed.end() && to != displayed.end())
                {
                    if (!toggle)
                        rows.clear();
                    if (from > to)
                        std::swap(from, to);
                    rows.insert(from, to + 1);
                    primary = row;
                    return;
                }
            }
            if (!toggle)
                Replace(row);
            else if (!range && rows.contains(row))
                Remove(row);
            else
            {
                rows.insert(row);
                primary = anchor = row;
            }
        }

        void PickNode(int node, PickMode mode)
        {
            HierarchyRow row{HierarchyRow::Node, node};
            if (mode == PickMode::ContextMenu && rows.contains(row))
            {
                if (PrimaryNode() < 0)
                    primary = row;
            }
            else if (mode == PickMode::Toggle)
            {
                if (node >= 0)
                    Click(row, {}, true, false);
            }
            else if (mode == PickMode::Single && rows.size() == 1 && primary == row)
                Replace();
            else
                Replace(row);
        }

        // The ID attachment indexes visible instances. A node can own several of them.
        void BuildInstanceMask(Span<const int> nodes, Vector<uint32_t>& mask) const
        {
            mask.clear();
            if (rows.empty() || rows.begin()->kind != HierarchyRow::Node)
                return;
            for (size_t i = 0; i < nodes.size(); ++i)
            {
                if (!ContainsNode(nodes[i]))
                    continue;
                size_t word = i / 32;
                if (word >= mask.size())
                    mask.resize(word + 1);
                mask[word] |= 1u << (i % 32);
            }
        }

        // Scene objects and workspace cameras have separate visibility controls.
        template <class F>
        void ForVisibilityTargets(HierarchyRow row, F&& apply) const
        {
            if (rows.contains(row))
            {
                for (auto item : rows)
                    if (item.kind == row.kind)
                        apply(item.index);
            }
            else
                apply(row.index);
        }
    };

    FSerializedBounds VisibleMeshBounds(SceneData const& scene, mat4 const& fromWorld,
                                        HierarchySelection const* selection = nullptr);
    const char* FitReflectionProbe(SceneData const& scene, Node const& owner, ReflectionProbeSettings& probe,
                                   HierarchySelection const* selection = nullptr);
} // namespace Editor
