#include <cmath>
#include "Scene.hpp"

namespace Editor
{
    const char* SceneData::BindIK(uint64_t owner, const IKSettings& k, IKConstraint* out) const
    {
        auto index = [&](uint64_t id)
        {
            if (id)
                for (int i : order)
                    if (size_t(i) < nodes.size() && nodes[i].documentID == id)
                        return i;
            return -1;
        };
        int tip = index(k.joint), target = index(k.target), pole = index(k.pole);
        if ((k.target && target < 0) || (k.pole && pole < 0))
            return "The IK target or pole is missing.";
        int animator = AnimatorFor(tip);
        if (animator < 0 || nodes[animator].documentID != owner || !nodes[tip].joint)
            return "Choose an IK joint owned by this Animator.";
        int mid = -1, root = tip;
        if (!k.axis)
        {
            mid = nodes[tip].parent;
            if (AnimatorFor(mid) != animator || !nodes[mid].joint ||
                AnimatorFor(root = nodes[mid].parent) != animator || !nodes[root].joint)
                return "Two-bone IK needs a tip with two consecutive parent joints on this rig.";
        }
        if (k.axis < 0 || k.axis > 6)
            return "Unknown aim axis.";
        if (!out)
            return nullptr;
        *out = {.name = k.name,
                .owner = owner,
                .root = root,
                .middle = mid,
                .tip = tip,
                .target = target,
                .pole = pole,
                .weight = k.weight,
                .enabled = target >= 0,
                .usePole = pole >= 0};
        if (k.axis)
            out->axis[(k.axis - 1) / 2] = k.axis % 2 ? 1.f : -1.f;
        // Compile a parent-first propagation list once, including sockets and non-joint descendants.
        Vector<bool> below(nodes.size(), false, GLOBAL_ALLOC);
        for (int i : order)
        {
            if (size_t(i) >= nodes.size())
                continue;
            int parent = nodes[i].parent;
            if (i == root || (size_t(parent) < below.size() && below[parent]))
            {
                below[i] = true;
                out->affected.push_back(i);
            }
        }
        return nullptr;
    }

    void SceneData::ResolveIK()
    {
        constraints.clear();
        for (auto& c : components)
            if (c.type == "Animator")
                for (auto& k : c.mixer.constraints)
                    if (BindIK(c.owner, k, &constraints.emplace_back()))
                        constraints.pop_back();
    }

    namespace
    {
        constexpr float eps = 1e-6f;
        bool Valid(float3 v) { return std::isfinite(dot(v, v)); }
        float3 Perpendicular(float3 v)
        {
            float3 axis = std::abs(v.x) < .8f ? float3(1, 0, 0) : float3(0, 1, 0);
            return normalize(cross(v, axis));
        }
        quat Swing(float3 from, float3 to)
        {
            auto a = normalize(from), b = normalize(to);
            auto axis = cross(a, b);
            float sine = length(axis);
            float cosine = std::clamp(dot(a, b), -1.f, 1.f);
            if (sine < eps)
                return cosine < 0 ? glm::angleAxis(glm::pi<float>(), Perpendicular(a)) : quat(0, 0, 0, 1);
            return glm::angleAxis(std::atan2(sine, cosine), axis / sine);
        }

        // Work in the root parent's frame. An offset, rotated or scaled character placement
        // therefore does not change the chain lengths used in the law of cosines.
        bool Solve(SceneData& scene, IKConstraint& k)
        {
            auto& node = scene.nodes[k.root];
            auto& a = node.pose;
            auto parent = node.parent < 0 ? mat4(1) : scene.nodes[node.parent].world;
            auto local = inverse(parent);
            auto relative = [&](float3 p) { return float3(local * float4(p, 1)) - a.position; };
            auto goal = relative(k.point);
            if (!Valid(goal))
                return false;
            float distance = length(goal);
            if (k.middle < 0)
            {
                float3 axis = mat3(a.Matrix()) * k.axis;
                if (!Valid(axis) || length(axis) < eps || distance < eps)
                    return false;
                auto rotation = Swing(axis, goal) * a.rotation;
                a.rotation = normalize(slerp(a.rotation, rotation, k.weight));
                k.reachable = true;
                return true;
            }
            auto& b = scene.nodes[k.middle].pose;
            auto& c = scene.nodes[k.tip].pose;
            auto scale = abs(a.scale);
            if (scale.x < eps || std::abs(scale.y - scale.x) > 1e-4f * scale.x ||
                std::abs(scale.z - scale.x) > 1e-4f * scale.x)
                return false; // A non-uniform shoulder scale changes the second link length as the elbow rotates.
            float3 upper = mat3(a.Matrix()) * b.position;
            float3 forearm = mat3(b.Matrix()) * c.position;
            float3 lower = mat3(a.Matrix()) * forearm;
            float l1 = length(upper), l2 = length(lower);
            if (!Valid(upper) || !Valid(lower) || l1 < eps || l2 < eps)
                return false;
            float near = std::abs(l1 - l2), far = l1 + l2;
            float reach = std::clamp(distance, near, far);
            k.reachable = std::abs(distance - reach) <= eps * far;
            float3 dir = distance > eps * far ? goal / distance : upper / l1;
            auto planar = [&](float3 v) { return v - dir * dot(v, dir); };
            auto pole = k.usePole ? relative(k.bend) : upper;
            auto bend = planar(pole);
            if (!Valid(bend) || length(bend) <= eps * far)
                bend = planar(upper);
            bend = length(bend) > eps * far ? normalize(bend) : Perpendicular(dir);
            float3 elbow;
            if (reach <= eps * far)
                elbow = Valid(pole) && length(pole) > eps ? normalize(pole) * l1 : upper;
            else
            {
                float along = std::clamp(.5f * (reach + (l1 - l2) * (l1 + l2) / reach), -l1, l1);
                float height = std::sqrt(std::max(0.f, (l1 - along) * (l1 + along)));
                elbow = dir * along + bend * height;
            }
            auto solved = a;
            solved.rotation = normalize(Swing(upper, elbow) * a.rotation);
            auto lowerGoal = inverse(mat3(solved.Matrix())) * (dir * reach - elbow);
            if (!Valid(lowerGoal) || length(lowerGoal) == 0)
                return false;
            auto midRotation = normalize(Swing(forearm, lowerGoal) * b.rotation);
            a.rotation = normalize(slerp(a.rotation, solved.rotation, k.weight));
            b.rotation = normalize(slerp(b.rotation, midRotation, k.weight));
            return true;
        }
    } // namespace

    void SceneData::SolveIK(Span<const uint8_t> simulated)
    {
        auto fixed = [&](int i) { return size_t(i) < simulated.size() && simulated[i]; };
        auto pos = [&](int i) { return float3(nodes[i].world[3]); };
        // All targets observe the same post-physics input, even when they are on another constrained rig.
        for (auto& k : constraints)
        {
            k.sampled = k.reachable = false;
            if (k.target >= 0)
                k.point = pos(k.target);
            if (k.pole >= 0)
                k.bend = pos(k.pole);
        }
        for (auto& k : constraints)
        {
            if (!k.enabled || k.weight <= 0 || fixed(k.root) || fixed(k.middle) || fixed(k.tip))
                continue;
            k.start = pos(k.root);
            k.beforeMid = k.middle < 0 ? k.start : pos(k.middle);
            auto end = [&]
            {
                if (k.middle >= 0)
                    return pos(k.tip);
                float3 direction = mat3(nodes[k.root].world) * k.axis;
                return length(direction) > eps ? k.start + normalize(direction) * length(k.point - k.start) : k.start;
            };
            k.beforeEnd = end();
            if (!Solve(*this, k))
                continue;
            for (int i : k.affected)
            {
                if (fixed(i))
                    continue;
                auto& n = nodes[i];
                n.world = n.parent < 0 ? n.pose.Matrix() : nodes[n.parent].world * n.pose.Matrix();
            }
            k.sampled = true;
            k.afterMid = k.middle < 0 ? k.start : pos(k.middle);
            k.afterEnd = end();
        }
    }
} // namespace Editor
