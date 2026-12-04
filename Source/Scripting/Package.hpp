#pragma once
#include <filesystem>
#include <lua.hpp>
#include <string>
#include <string_view>

namespace Foundation::Scripting
{
    // A source package owns its VM and module cache. Hosts install their own native modules.
    class Package
    {
    public:
        Package() = default;
        Package(const Package&) = delete;
        Package& operator=(const Package&) = delete;
        ~Package();
        // A null entry starts an anonymous VM with no package directory or entry script.
        bool Open(const char* entry, lua_CFunction install, void* host, std::string& error);
        // Calls the function below its arguments, consumes it and leaves the stack balanced.
        bool Call(int arguments, std::string& error, int results = 0);
        lua_State* State() const { return state; }
        const std::string& Entry() const { return entryName; }
        const std::string& Name() const { return name; }

    private:
        static int Initialize(lua_State* L);
        static int Search(lua_State* L);
        bool Read(const std::filesystem::path& path);
        bool ReadModule(std::string_view name);
        lua_State* state{};
        std::filesystem::path root;
        std::string entryName, chunkName, source, readError;
        std::string name{"Anonymous"};
    };
} // namespace Foundation::Scripting
