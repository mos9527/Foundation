#include <SDL3/SDL_main.h>
#include <cstdio>
#include "Document.hpp"
#include "ProjectLibrary.hpp"

int main(int argc, char** argv)
{
    using namespace Editor;
    if (argc != 3 || !IsDocumentPath(argv[1]) || !IsCookedScenePath(argv[2]))
    {
        std::fprintf(stderr, "Usage: SceneCooker input.fndoc output.fscn\n");
        return 2;
    }
    SceneData scene;
    String error;
    std::shared_ptr<ProjectLibrary> library;
    if (!LoadProjectDocument(argv[1], scene, error, library, nullptr, std::atomic_bool{}))
    {
        std::fprintf(stderr, "%s: %s\n", argv[1], error.c_str());
        return 1;
    }
    DocumentImage image;
    uint64_t nextID = 1;
    CaptureDocument(scene, nextID, image, allFields);
    if (!CookDesktopScene(argv[2], image, error, library.get()))
    {
        std::fprintf(stderr, "%s: %s\n", argv[2], error.c_str());
        return 1;
    }
    std::printf("Cooked %s (%zu meshes, %zu textures)\n", argv[2], scene.meshes.size(), scene.textures.size());
    std::fflush(stdout);
    return 0;
}
