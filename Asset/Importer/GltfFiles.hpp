#pragma once
#include <Core/MemoryMapped.hpp>
#include <cgltf.h>

namespace Asset
{
    // cgltf retains the GLB container and external buffers until cgltf_free.
    struct GltfFiles
    {
        Foundation::Core::Vector<Foundation::Core::AssetBytes> mappings{GLOBAL_ALLOC};
        explicit GltfFiles(cgltf_options& options)
        {
            options.file.user_data = this;
            options.file.read = [](const cgltf_memory_options*, const cgltf_file_options* io, char const* path,
                                   cgltf_size* size, void** data)
            {
                auto file = Foundation::Core::AssetBytes::Open(path);
                if (!file)
                    return cgltf_result_file_not_found;
                if (file.empty() || (*size && *size > file.size()))
                    return cgltf_result_data_too_short;
                if (!*size)
                    *size = file.size();
                *data = const_cast<uint8_t*>(file.data());
                static_cast<GltfFiles*>(io->user_data)->mappings.push_back(std::move(file));
                return cgltf_result_success;
            };
            options.file.release = [](const cgltf_memory_options*, const cgltf_file_options*, void*) {};
        }
    };
} // namespace Asset
