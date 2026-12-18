#include "HierarchySelection.hpp"

namespace Editor
{
    Vector<int> HierarchySelection::Nodes() const
    {
        Vector<int> result(GLOBAL_ALLOC);
        for (auto [kind, i] : rows)
            if (kind == HierarchyRow::Node)
                result.push_back(i);
        return result;
    }

    mat4 HierarchySelection::Alignment(SceneData const& scene, int primary, Transform view)
    {
        auto const& node = scene.nodes[primary];
        auto from = Transform::FromMatrix(glm::scale(node.world, sign(node.pose.scale)));
        from.scale = view.scale = float3(1);
        return view.Matrix() * inverse(from.Matrix());
    }

    Transform HierarchySelection::TransformRoot(SceneData const& scene, int i, mat4 const& delta, bool scale, bool body)
    {
        auto const& node = scene.nodes[i];
        mat4 target = delta * node.world;
        if (body)
            return Transform::FromMatrix(target);
        if (node.parent >= 0)
            target = inverse(scene.nodes[node.parent].world) * target;
        // Remove local reflections before extracting a rotation and retain the original scale signs.
        auto signs = sign(node.pose.scale);
        auto pose = Transform::FromMatrix(glm::scale(target, signs));
        pose.scale = scale ? pose.scale * signs : node.pose.scale;
        return pose;
    }

    // Accumulate all primitives of each object in one pass. Meshless objects have a pivot
    // for framing but no geometry center to assign.
    static auto ObjectBounds(SceneData const& scene, HierarchySelection const& selection, bool world)
    {
        Vector<FSerializedBounds> boxes(scene.nodes.size(), FSerializedBounds::Empty(), GLOBAL_ALLOC);
        bool all = world && selection.PrimaryNode() < 0;
        auto space = [&](int i) { return world ? scene.nodes[i].world : mat4(1); };
        for (auto const& instance : scene.instances)
            if (all || selection.ContainsNode(instance.node))
                boxes[instance.node] += scene.meshes[instance.mesh].Bounds(space(instance.node));
        for (auto const& volume : scene.volumes)
            if (all || selection.ContainsNode(volume.node))
                boxes[volume.node] += volume.Bounds(space(volume.node));
        for (auto& region : scene.probeRegions)
            if (region.node >= 0 && (all || selection.ContainsNode(region.node)))
            {
                auto box = world ? scene.ProbeWorldGrid(region) : region.grid;
                for (float3 corner : box.Corners())
                    boxes[region.node] += corner;
            }
        return boxes;
    }

    FSerializedBounds HierarchySelection::FrameBounds(SceneData const& scene) const
    {
        auto boxes = ObjectBounds(scene, *this, true);
        auto bounds = FSerializedBounds::Empty();
        for (auto const& box : boxes)
            bounds += box;
        if (PrimaryNode() >= 0)
            for (int i : Nodes())
                if (!boxes[i].IsValid())
                {
                    float3 pivot(scene.nodes[i].OriginWorld()[3]);
                    bounds += pivot - float3(.2f);
                    bounds += pivot + float3(.2f);
                }
        return bounds;
    }

    bool HierarchySelection::SetOrigins(SceneData& scene, bool geometry) const
    {
        Vector<FSerializedBounds> boxes(GLOBAL_ALLOC);
        if (geometry)
            boxes = ObjectBounds(scene, *this, false);
        bool changed = false;
        for (int i : Nodes())
        {
            auto& node = scene.nodes[i];
            if (geometry ? !boxes[i].IsValid() : determinant(mat3(node.world)) == 0)
                continue;
            float3 origin = geometry ? (boxes[i].min + boxes[i].max) * .5f : float3(inverse(node.world)[3]);
            changed |= origin != node.origin;
            node.origin = origin;
        }
        return changed;
    }
} // namespace Editor
