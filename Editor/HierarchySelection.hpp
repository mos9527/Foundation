#pragma once
#include <algorithm>
#include <compare>
#include <cstdint>
#include <set>
#include <span>
#include <vector>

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
        std::set<HierarchyRow> rows;
        HierarchyRow primary, anchor;

        int PrimaryNode() const { return primary.kind == HierarchyRow::Node ? primary.index : -1; }
        bool ContainsNode(int node) const { return rows.contains({HierarchyRow::Node, node}); }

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
            std::set<HierarchyRow> live;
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

        void Click(HierarchyRow row, std::span<const HierarchyRow> displayed, bool toggle, bool range)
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
            if (mode == PickMode::Toggle)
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
        void BuildInstanceMask(std::span<const int> nodes, std::vector<uint32_t>& mask) const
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
} // namespace Editor
