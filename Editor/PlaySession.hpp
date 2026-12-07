#pragma once
#include "Document.hpp"
#include "TimelineEvaluator.hpp"
#include <Physics/JoltPhysicsWorld.hpp>
#include <optional>

namespace Editor
{
    // The host supplies an empty world, elapsed time and input edges.
    class PlaySession
    {
    public:
        explicit PlaySession(SceneData& world) : world(world) {}
        // Lua closures retain this host address for the session's lifetime.
        PlaySession(PlaySession const&) = delete;
        PlaySession& operator=(PlaySession const&) = delete;
        static constexpr double tickSeconds = 1.0 / 60.0;
        struct Action
        {
            std::string name, key, label;
            bool pressed{}, down{};
        };
        SceneData& world;
        TimelinePlayers players;
        int SampledClip() const { return soloClip; }
        float SampleTime() const { return lastSample; }
        bool paused{}, needsPublish{true};
        uint64_t ticks{};
        std::string status;
        std::span<const Action> Actions() const { return actions; }
        void SetInput(size_t action, bool down, bool pressed);
        void ClearInput();
        bool Start(DocumentImage const& snapshot, const std::vector<std::filesystem::path>& runtimeEntries,
                   std::string& error, std::filesystem::path const& packageRoot = {},
                   ProjectLibrary* library = nullptr);
        bool Advance(double elapsed, bool step, std::string& error);
        bool HasBody(int node) const { return size_t(node) < bodies.size() && bodies[node].has_value(); }
        bool SetLocalPose(int node, Transform const& pose, std::string& error);
        bool SetBodyPose(int node, Foundation::Physics::PhysicsBodyPose const& pose, std::string& error);

    private:
        std::vector<Action> actions;
        struct Body
        {
            Foundation::Physics::PhysicsBodyHandle handle;
            Foundation::Physics::PhysicsShapeHandle shape;
            Foundation::Physics::PhysicsBodyPose spawn;
            float3 scale;
            bool dynamic;
        };
        std::unique_ptr<Foundation::Physics::JoltPhysicsWorld> physics;
        // Indexed by scene node. Empty slots inherit the evaluated hierarchy.
        std::vector<std::optional<Body>> bodies;
        int soloClip{-1};
        float clipStart{}, clipEnd{}, lastSample{-1};
        double remainder{};
        bool started{};
        // Close Lua (including finalizers) while the bound world and action table are still alive.
        struct Runtime
        {
            int tick{LUA_NOREF};
            Foundation::Scripting::Package vm;
        };
        Runtime* loadingRuntime{};
        static int Install(lua_State* L);
        static PlaySession& Host(lua_State* L);
        static int BindAction(lua_State* L);
        static int Pressed(lua_State* L);
        static int Down(lua_State* L);
        static int ReadAction(lua_State* L, bool held);
        static int SetStatus(lua_State* L);
        static int OnTick(lua_State* L);
        static int BoundLights(lua_State* L);
        static int GetPower(lua_State* L);
        static int SetPower(lua_State* L);
        static void InstallPhysics(lua_State* L);
        static int CreateBodies(lua_State* L);
        static int Position(lua_State* L);
        static int Velocity(lua_State* L);
        static int SetVelocity(lua_State* L);
        static int ResetBody(lua_State* L);
        Body& CheckBody(lua_State* L, bool dynamicOnly = false);
        bool AddBody(int index, bool sphere, Foundation::Physics::PhysicsMotionType motion, bool sensor, float3 size,
                     std::string& error);
        static int NodeBody(lua_State* L);
        static int NodeTimeline(lua_State* L);
        static int ControlTimeline(lua_State* L);
        struct Instance
        {
            size_t component;
            int node, ref, prototype;
        };
        std::vector<Instance> instances;
        std::unordered_map<uint64_t, int> nodeIndices;
        std::vector<int> bodyNodes;
        std::vector<std::vector<size_t>> contactReceivers;
        bool startingBehaviours{};
        std::vector<std::unique_ptr<Runtime>> runtimes;
        Foundation::Scripting::Package gameplay;
        bool StartBehaviours(ProjectLibrary* library, std::string& error);
        bool Callback(Instance const& instance, char const* method, std::string& error, double dt = 0,
                      Foundation::Physics::PhysicsContact const* contact = nullptr, int other = -1,
                      bool reverse = false);
        bool DeliverContacts(std::string& error);
        bool AddBodies(std::string_view tag, bool sphere, bool dynamic, std::string& error);
        bool PublishTransforms(std::string& error);
        TimelineEvaluator timeline;
        Foundation::Scripting::Package timelineVM;
        bool Evaluate(std::string& error, double dt = 0);
    };
} // namespace Editor
