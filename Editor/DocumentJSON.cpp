#include <SDL3/SDL.h>
#include <fstream>
#include <Core/Hash.hpp>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <utility>
#include "DocumentTransfer.hpp"
#include "ProjectLibrary.hpp"

namespace Editor
{
    using namespace DocumentIO;
    namespace
    {
        using Json = nlohmann::ordered_json;
        constexpr char const* sections[] = {"settings", "order",  "nodes",     "skins",     "materials",
                                            "textures", "meshes", "instances", "volumes",   "cameras",
                                            "lights",   "clips",  "tracks",    "components"};
        static_assert(std::size(sections) == size_t(Section::Count));

        std::string Hex(std::vector<uint8_t> const& bytes);
        void Unhex(Json const& j, Writer& w);

        template <bool reading>
        struct Archive
        {
            static constexpr bool loading = reading;
            Json* current;
            int sourceIndex{};
            template <class T, size_t N>
            void value(Json& j, std::array<T, N>& v)
            {
                if constexpr (reading)
                {
                    if (!j.is_array() || j.size() != N)
                        throw std::runtime_error("invalid array size");
                }
                else
                    j = Json::array();
                for (size_t i = 0; i < N; ++i)
                    value(j[i], v[i]);
            }
            template <class T>
            void value(Json& j, T& v)
            {
                if constexpr (std::is_same_v<T, String>)
                {
                    if constexpr (reading)
                    {
                        auto& str = j.get_ref<std::string const&>();
                        if (str.find('\0') != str.npos)
                            throw std::runtime_error("NUL in scene string");
                        v.assign(str.data(), str.size());
                    }
                    else
                        j = v.c_str();
                }
                else if constexpr (std::is_same_v<T, ScriptFieldType>)
                {
                    if constexpr (reading)
                    {
                        auto it = std::ranges::find(scriptFieldTypes, j.get<std::string>());
                        if (it == std::end(scriptFieldTypes))
                            throw std::runtime_error("unknown component field type");
                        v = ScriptFieldType(it - scriptFieldTypes);
                    }
                    else
                        j = scriptFieldTypes[size_t(v)];
                }
                else if constexpr (std::is_enum_v<T>)
                {
                    auto n = static_cast<std::underlying_type_t<T>>(v);
                    value(j, n);
                    if constexpr (reading)
                        v = T(n);
                }
                else if constexpr (std::is_arithmetic_v<T>)
                {
                    if constexpr (reading)
                    {
                        if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
                        {
                            if (!j.is_number_integer() ||
                                !(j.is_number_unsigned() ? std::in_range<T>(j.get<uint64_t>())
                                                         : std::in_range<T>(j.get<int64_t>())))
                                throw std::runtime_error("integer out of range");
                        }
                        v = j.get<T>();
                        if constexpr (std::is_floating_point_v<T>)
                            if (!std::isfinite(v))
                                throw std::runtime_error("non-finite scene value");
                    }
                    else
                        j = v;
                }
                else
                {
                    if constexpr (reading)
                    {
                        if (!j.is_array() || j.size() != size_t(v.length()))
                            throw std::runtime_error("invalid vector size");
                    }
                    else
                        j = Json::array();
                    for (int i = 0; i < v.length(); ++i)
                        value(j[i], v[i]);
                }
            }
            template <class T>
            void operator()(T& v)
            {
                value(*current, v);
            }
            // Keep embedded binary data compact, like mesh and image resources.
            void array(std::vector<uint8_t>& bytes)
            {
                if constexpr (reading)
                {
                    bytes.clear();
                    Writer w{bytes};
                    Unhex(*current, w);
                }
                else
                    *current = Hex(bytes);
            }
            template <class T>
            void array(T& v)
            {
                if constexpr (reading)
                {
                    if (!current->is_array())
                        throw std::runtime_error("expected an array");
                    v.resize(current->size());
                }
                else
                    *current = Json::array();
                for (size_t i = 0; i < v.size(); ++i)
                    value((*current)[i], v[i]);
            }
            template <class T, class F>
            void list(T& v, F fn)
            {
                auto* parent = current;
                if constexpr (reading)
                {
                    if (!parent->is_array())
                        throw std::runtime_error("expected a list");
                    v.resize(parent->size());
                }
                else
                    *parent = Json::array();
                for (size_t i = 0; i < v.size(); ++i)
                {
                    current = &(*parent)[i];
                    fn(v[i]);
                }
                current = parent;
            }
            template <class F>
            void group(StringView key, F fn)
            {
                auto* parent = current;
                std::string name(key);
                if constexpr (reading)
                    if (!parent->contains(name))
                        return;
                current = &(*parent)[name];
                fn();
                current = parent;
            }
            template <class... T>
            void named(StringView names, T&... values)
            {
                auto one = [&](auto& v)
                {
                    auto comma = names.find(',');
                    auto key = names.substr(0, comma);
                    if (comma != names.npos)
                        names.remove_prefix(comma + 1);
                    key.remove_prefix(key.find_first_not_of(' '));
                    key.remove_prefix(key.rfind('.') == key.npos ? 0 : key.rfind('.') + 1);
                    group(key, [&] { value(*current, v); });
                };
                (one(values), ...);
            }
            template <class... T>
            void source(String& id, T&... extra)
            {
                auto key = sourceIndex++ ? "part" : "asset";
                if constexpr (!reading)
                    if (id.empty())
                        return;
                group(key, [&] { value(*current, id); });
                // Resource metadata stays editable alongside the asset reference.
                if constexpr (sizeof...(extra) == 2)
                    named("part,revision", extra...);
                if constexpr (sizeof...(extra) == 1)
                    named("revision", extra...);
            }
        };

        std::string Hex(std::vector<uint8_t> const& bytes)
        {
            constexpr char digits[] = "0123456789abcdef";
            std::string s(bytes.size() * 2, '0');
            for (size_t i = 0; i < bytes.size(); ++i)
            {
                s[2 * i] = digits[bytes[i] >> 4];
                s[2 * i + 1] = digits[bytes[i] & 15];
            }
            return s;
        }
        void Unhex(Json const& j, Writer& w)
        {
            auto const& s = j.get_ref<std::string const&>();
            if (s.size() % 2)
                throw std::runtime_error("incomplete resource payload");
            auto digit = [](char c)
            {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                throw std::runtime_error("invalid resource payload");
            };
            for (size_t i = 0; i < s.size(); i += 2)
                w.field(uint8_t(digit(s[i]) * 16 + digit(s[i + 1])));
        }
        // Scratch storage for transferring a single JSON record through the history codec.
        SceneData Scratch(Section section)
        {
            SceneData s;
            switch (section)
            {
            case Section::Nodes:
                s.nodes.resize(1);
                break;
            case Section::Skins:
                s.skins.resize(1);
                break;
            case Section::Materials:
                s.materials.resize(1);
                s.materialNames.resize(1);
                break;
            case Section::Textures:
                s.textures.resize(1);
                break;
            case Section::Meshes:
                s.meshes.resize(1);
                break;
            case Section::Instances:
                s.instances.resize(1);
                break;
            case Section::Volumes:
                s.volumes.resize(1);
                break;
            case Section::Cameras:
                s.cameras.resize(1);
                break;
            case Section::Lights:
                s.lights.resize(1);
                break;
            case Section::Clips:
                s.clips.resize(1);
                break;
            case Section::Tracks:
                s.tracks.resize(1);
                break;
            case Section::Components:
                s.components.resize(1);
                break;
            default:
                break;
            }
            return s;
        }
    } // namespace

    std::shared_ptr<ProjectLibrary> OpenBatchProject(char const* path, String& error)
    {
        // Batch import needs only the source directory; a scene may reference assets being repaired.
        try
        {
            MappedInputStream file(path);
            if (!file)
                throw std::runtime_error("cannot open project");
            String folder;
            if (file.peek() == 'F')
            {
                constexpr char magic[] = "Foundation document";
                char signature[sizeof(magic)]{};
                uint32_t version{};
                uint64_t length{};
                if (!file.read(signature, sizeof(signature)) || std::memcmp(signature, magic, sizeof(magic)) ||
                    !file.read(reinterpret_cast<char*>(&version), sizeof(version)) || version != 5 ||
                    !file.read(reinterpret_cast<char*>(&length), sizeof(length)) || length > 32768)
                    throw std::runtime_error("expected a project document with an asset folder");
                folder.resize(size_t(length));
                if (!file.read(folder.data(), folder.size()))
                    throw std::runtime_error("truncated project header");
            }
            else
            {
                auto doc = Json::parse(file,
                                       [](int depth, Json::parse_event_t event, Json& value)
                                       {
                                           return event != Json::parse_event_t::key ||
                                               (depth == 1 &&
                                                (value == "format" || value == "version" || value == "assetFolder"));
                                       });
                if (doc.at("format") != "Foundation Scene" || doc.at("version") != 1)
                    throw std::runtime_error("unsupported Foundation Scene JSON format");
                auto value = doc.value("assetFolder", std::string{});
                folder.assign(value.data(), value.size());
            }
            if (folder.empty() || folder.find('\0') != String::npos)
                throw std::runtime_error("project requires an assetFolder");
            return ProjectLibrary::Open(path, folder, false, error);
        }
        catch (std::exception const& e)
        {
            error = e.what();
            return {};
        }
    }

    bool SaveJSONDocument(char const* path, DocumentImage const& image, String& error, String const& folder)
    {
        try
        {
            SceneData scene;
            if (!DecodeDocument(image, scene))
                throw std::runtime_error("invalid scene snapshot");
            if (folder.empty() && !scene.BakeTimelineSlots(error)) return false;
            // Linked project clips store the binding and channel IDs. Portable documents embed their keys.
            auto empty = std::make_shared<ChannelKeys>();
            for (auto& clip : scene.clips)
            {
                if (clip.assetID.empty()) continue;
                if (folder.empty() || !clip.targetRoot)
                {
                    if (!clip.issue.empty()) throw std::runtime_error(clip.issue.c_str());
                    // Keep the take UUID for portable Animator bindings.
                    clip.assetID.clear();
                }
                else
                    for (auto& ch : clip.channels) ch.keys = empty;
            }
            Json doc = {{"format", "Foundation Scene"}, {"version", 1}};
            for (auto const& region : scene.probeRegions)
            {
                auto& g = region.grid;
                Json item = {{"name", scene.ProbeName(region).c_str()},
                             {"priority", region.priority},
                             {"blend", region.blend},
                             {"lower", {g.lower.x, g.lower.y, g.lower.z}},
                             {"upper", {g.upper.x, g.upper.y, g.upper.z}},
                             {"counts", {g.counts.x, g.counts.y, g.counts.z}},
                             {"spacing", region.spacing},
                             {"minimumSpacing", region.minimumSpacing},
                             {"levels", region.levels},
                             {"samples", region.samples},
                             {"adaptiveGather", region.adaptiveGather},
                             {"targetGatherRSE", region.targetGatherRSE},
                             {"maxGatherSamples", region.maxGatherSamples},
                             {"trainingSamples", region.trainingSamples},
                             {"adaptiveTraining", region.adaptiveTraining},
                             {"stopAtCacheRSE", region.stopAtCacheRSE},
                             {"perProbeRSE", region.perProbeRSE},
                             {"requiredConvergence", region.requiredConvergence},
                             {"initialTrainingSamples", region.initialTrainingSamples},
                             {"maxCellSamples", region.maxCellSamples},
                             {"targetCacheRSE", region.targetCacheRSE},
                             {"absoluteTrainingTolerance", region.absoluteTrainingTolerance},
                             {"bounces", region.bounces},
                             {"maxProbes", region.maxProbes},
                             {"visibility", region.visibility},
                             {"adaptiveSampling", region.adaptiveSampling},
                             {"filter", region.filter},
                             {"precomputeRadianceTransfer", region.precomputeRadianceTransfer},
                             {"surfaceCache", region.surfaceCache},
                             {"lightSampler", region.lightSamplerMode == LightSampler::BVH ? "bvh" : "uniform"},
                             {"sunHalfArc", region.sunHalfArc}};
                if (g.axes != mat3(1))
                    for (int i = 0; i < 3; ++i)
                        item["axes"].push_back({g.axes[i].x, g.axes[i].y, g.axes[i].z});
                if (region.node >= 0)
                    item["nodeID"] = scene.nodes[region.node].documentID;
                if (region.field)
                {
                    // Content-addressed siblings preserve the previous document on an interrupted save.
                    Vector<unsigned char> payload(GLOBAL_ALLOC);
                    if (!EncodeProbeVolume(*region.field, payload))
                        throw std::runtime_error("invalid probe field");
                    auto hash = FNV1a64CombineBytes(kFNV1a64OffsetBasis, payload.data(), payload.size());
                    auto name = Format("probes-{:016x}.fapv", hash);
                    auto filename = ProjectLibrary::Text(std::filesystem::u8path(path).parent_path() / name.c_str());
                    if (!SaveProbeVolume(filename.c_str(), *region.field))
                        throw std::runtime_error("could not save probe field");
                    item["file"] = name.c_str();
                }
                doc["diffuseProbes"].push_back(std::move(item));
            }
            if (!folder.empty())
                doc["assetFolder"] = folder.c_str();
            std::vector<bool> active(scene.nodes.size());
            for (int i : scene.order)
                active.at(i) = true;
            std::unordered_map<void const*, size_t> meshIDs, imageIDs;
            auto resource = [&](Json& row, auto const& ptr, auto& ids, char const* key, auto encode)
            {
                if (!ptr)
                    return;
                auto [it, added] = ids.emplace(ptr.get(), ids.size());
                row["resource"] = it->second;
                if (added)
                    doc[key].push_back(encode());
            };
            for (size_t k = 0; k < image.size(); ++k)
            {
                auto section = Section(k);
                doc[sections[k]] = Json::array();
                for (size_t i = 0; i < image[k].size(); ++i)
                {
                    auto const& record = *image[k][i];
                    Json row = Json::object();
                    if (k >= size_t(Section::Nodes))
                        row["id"] = record.id;
                    Archive<false> a{&row};
                    Transfer(a, section, scene, i, section == Section::Nodes && !active[i]);
                    // Persist animation references by document ID even when the arrays are reordered.
                    if (section == Section::Clips && !scene.clips[i].assetID.empty())
                        for (auto& ch : row.at("channels"))
                        {
                            ch["nodeID"] = scene.nodes.at(ch.at("node").get<size_t>()).documentID;
                            ch.erase("node");
                            ch.erase("times");
                            ch.erase("values");
                        }
                    if (section == Section::Tracks)
                        for (auto& strip : row.at("strips"))
                        {
                            strip["clipID"] = scene.clips.at(strip.at("clip").get<size_t>()).documentID;
                            strip.erase("clip");
                        }
                    resource(row, record.mesh, meshIDs, "meshResources",
                             [&]() -> Json
                             {
                                 auto& m = scene.meshes[i];
                                 if (!folder.empty() && !m.assetID.empty())
                                     return {{"asset", m.assetID.c_str()}, {"part", m.part.c_str()}};
                                 auto& mesh = *record.mesh;
                                 std::vector<uint8_t> bytes;
                                 Writer w{bytes};
                                 w.array(mesh.vertices);
                                 w.array(mesh.indices);
                                 w.array(mesh.joints);
                                 w.array(mesh.weights);
                                 w(bool(mesh.curve));
                                 if (mesh.curve)
                                 {
                                     w(mesh.curve->bounds);
                                     w.array(mesh.curve->leaves);
                                 }
                                 return {{"data", Hex(bytes)}};
                             });
                    resource(row, record.image, imageIDs, "imageResources",
                             [&]() -> Json
                             {
                                 auto& t = *record.image;
                                 if (!folder.empty() && section == Section::Settings && !scene.environmentAsset.empty())
                                     return {{"asset", scene.environmentAsset.c_str()}};
                                 if (!folder.empty() && section == Section::Textures &&
                                     !scene.textures[i].assetID.empty())
                                 {
                                     auto& src = scene.textures[i];
                                     Json j = {{"asset", src.assetID.c_str()},
                                               {"srgb", t.GetFormat() == RHIResourceFormat::R8G8B8A8Srgb}};
                                     if (!src.part.empty())
                                         j["part"] = src.part.c_str();
                                     return j;
                                 }
                                 std::vector<uint8_t> bytes;
                                 Writer w{bytes};
                                 w(t.magic, t.header, t.header10);
                                 w.array(t.bytes);
                                 return {{"data", Hex(bytes)}};
                             });
                    // ordered_json may relocate root members when a resource table is first inserted.
                    doc[sections[k]].push_back(std::move(row));
                }
                if (section == Section::Settings || section == Section::Order)
                {
                    auto single = std::move(doc[sections[k]][0]);
                    if (section == Section::Order)
                    {
                        auto order = std::move(single["order"]);
                        single = std::move(order);
                    }
                    doc[sections[k]] = std::move(single);
                }
            }
            auto temp = Format("{}.{}-{}.tmp", path, SDL_GetTicksNS(), SDL_rand_bits());
            auto contents = doc.dump(2) + "\n";
            if (!SDL_SaveFile(temp.c_str(), contents.data(), contents.size()))
            {
                error = SDL_GetError();
                SDL_RemovePath(temp.c_str());
                return false;
            }
            if (auto ec = Platform::ReplaceFileGeneration(temp, path))
            {
                error = Format("Cannot replace {}: {}", path, ec.message());
                SDL_RemovePath(temp.c_str());
                return false;
            }
            error.clear();
            return true;
        }
        catch (std::exception const& e)
        {
            error = Format("Cannot save {}: {}", path, e.what());
            return false;
        }
    }

    bool DecodeJSONDocument(Span<const uint8_t> input, std::vector<uint8_t>& bytes, String& error,
                            std::vector<ProbeReference>& probeFiles)
    {
        try
        {
            Json doc = Json::parse(input.begin(), input.end());
            if (doc.at("format") != "Foundation Scene" || doc.at("version") != 1)
                throw std::runtime_error("unsupported Foundation Scene JSON format");
            String folder = doc.value("assetFolder", std::string{}).c_str();
            if (doc.contains("diffuseProbes"))
            {
                auto& items = doc.at("diffuseProbes");
                if (items.is_string())
                    items = Json::array({items}); // Legacy single sidecar.
                if (!items.is_array() || items.size() > 64)
                    throw std::runtime_error("invalid diffuse probe volumes");
                for (auto& item : items)
                {
                    auto& ref = probeFiles.emplace_back();
                    auto& a = ref.region;
                    std::string name;
                    if (item.is_string())
                        name = item.get<std::string>();
                    else
                    {
                        ref.owner = item.value("nodeID", uint64_t(0));
                        a.name = item.at("name").get<std::string>().c_str();
                        for (int i = 0; i < 3; ++i)
                        {
                            a.grid.lower[i] = item.at("lower").at(i);
                            a.grid.upper[i] = item.at("upper").at(i);
                            a.grid.counts[i] = item.at("counts").at(i);
                            if (item.contains("axes"))
                                for (int j = 0; j < 3; ++j)
                                    a.grid.axes[i][j] = item.at("axes").at(i).at(j);
                        }
                        if (!a.grid.ValidAxes())
                            throw std::runtime_error("invalid probe axes");
                        a.priority = item.at("priority");
                        a.blend = item.at("blend");
                        a.spacing = item.at("spacing");
                        a.minimumSpacing = item.at("minimumSpacing");
                        a.levels = item.at("levels");
                        a.samples = item.at("samples");
                        a.adaptiveGather = item.value("adaptiveGather", false);
                        a.targetGatherRSE = item.value("targetGatherRSE", a.targetGatherRSE);
                        a.maxGatherSamples = item.value("maxGatherSamples", a.maxGatherSamples);
                        a.trainingSamples = item.value("trainingSamples", 0u);
                        a.adaptiveTraining = item.value("adaptiveTraining", false);
                        a.stopAtCacheRSE = item.value("stopAtCacheRSE", false);
                        a.perProbeRSE = item.value("perProbeRSE", false);
                        a.requiredConvergence = item.value("requiredConvergence", a.requiredConvergence);
                        a.initialTrainingSamples = item.value("initialTrainingSamples", ProbePresets::Open.initialTraining);
                        a.maxCellSamples = item.value("maxCellSamples", 16384u);
                        a.targetCacheRSE = item.value("targetCacheRSE", ProbePresets::Open.targetRSE);
                        a.absoluteTrainingTolerance = item.value("absoluteTrainingTolerance", ProbePresets::Open.absoluteTolerance);
                        a.bounces = item.at("bounces");
                        a.maxProbes = item.at("maxProbes");
                        a.visibility = item.at("visibility");
                        a.adaptiveSampling = item.at("adaptiveSampling");
                        a.filter = item.at("filter");
                        a.surfaceCache = item.value("surfaceCache", a.surfaceCache);
                        auto sampler = item.value("lightSampler", "bvh");
                        if (sampler != "bvh" && sampler != "uniform")
                            throw std::runtime_error("invalid probe light sampler");
                        a.lightSamplerMode = sampler == "bvh" ? LightSampler::BVH : LightSampler::Uniform;
                        a.precomputeRadianceTransfer =
                            item.value("precomputeRadianceTransfer", a.precomputeRadianceTransfer);
                        a.sunHalfArc = item.at("sunHalfArc");
                        if (!(std::isfinite(a.blend) && a.blend >= 0 && std::isfinite(a.spacing) && a.spacing >= 0 &&
                              std::isfinite(a.minimumSpacing) && a.minimumSpacing > 0 && a.levels >= 0 &&
                              a.levels <= 2 && a.samples && a.samples <= (1u << 20) &&
                              a.targetGatherRSE > 0 && a.targetGatherRSE <= 1 &&
                              a.maxGatherSamples && a.maxGatherSamples <= (1u << 20) &&
                              (!a.adaptiveGather || a.maxGatherSamples >= a.samples) &&
                              a.trainingSamples <= (1u << 20) && a.bounces <= 16 &&
                              a.initialTrainingSamples && a.initialTrainingSamples <= (1u << 20) &&
                              a.maxCellSamples <= (1u << 20) &&
                              a.requiredConvergence && a.requiredConvergence <= 100 &&
                              a.targetCacheRSE > 0 && a.targetCacheRSE <= 1 &&
                              std::isfinite(a.absoluteTrainingTolerance) && a.absoluteTrainingTolerance >= 0 &&
                              a.maxProbes <= (1u << 20) && a.sunHalfArc >= 0 && a.sunHalfArc < 180))
                            throw std::runtime_error("invalid probe settings");
                        a.UpdateGrid();
                        if (!item.contains("file"))
                            continue;
                        name = item.at("file").get<std::string>();
                    }
                    if (name.size() != 28 || !name.starts_with("probes-") || !name.ends_with(".fapv") ||
                        name.substr(7, 16).find_first_not_of("0123456789abcdef") != std::string::npos)
                        throw std::runtime_error("invalid diffuse probe reference");
                    ref.file = name.c_str();
                }
            }
            Writer w{bytes};
            constexpr char magic[] = "Foundation document";
            w.raw(magic, sizeof(magic));
            w(uint32_t(folder.empty() ? 4 : 5));
            if (!folder.empty())
                w(folder);
            auto indices = [&](const char* name)
            {
                std::unordered_map<uint64_t, size_t> result;
                if (doc.contains(name))
                    for (auto const& row : doc.at(name))
                        result.emplace(row.at("id").get<uint64_t>(), result.size());
                return result;
            };
            auto nodes = indices("nodes"), clips = indices("clips");
            // Only the container differs. Feed the same typed records and resource tables to the
            // existing project resolver and legacy reader so references are validated in one place.
            for (size_t k = 0; k < std::size(sections); ++k)
            {
                auto section = Section(k);
                Json rows;
                if (section == Section::Settings)
                    rows = Json::array({doc.value("settings", Json::object())});
                else if (section == Section::Order)
                {
                    auto order = doc.value("order", Json::array());
                    if (!doc.contains("order") && doc.contains("nodes"))
                        for (size_t i = 0; i < doc.at("nodes").size(); ++i)
                            order.push_back(i);
                    rows = Json::array({Json{{"order", std::move(order)}}});
                }
                else
                    rows = doc.value(sections[k], Json::array());
                if (!rows.is_array())
                    throw std::runtime_error(sections[k]);
                w(uint64_t(rows.size()));
                for (auto& row : rows)
                {
                    if (!row.is_object())
                        throw std::runtime_error("invalid scene row");
                    if (section == Section::Clips && row.contains("channels"))
                        for (auto& ch : row.at("channels"))
                            if (ch.contains("nodeID"))
                                ch["node"] = nodes.at(ch.at("nodeID").get<uint64_t>());
                    if (section == Section::Tracks && row.contains("strips"))
                        for (auto& strip : row.at("strips"))
                            if (strip.contains("clipID"))
                                strip["clip"] = clips.at(strip.at("clipID").get<uint64_t>());
                    auto scratch = Scratch(section);
                    Archive<true> reader{&row};
                    Transfer(reader, section, scratch, 0);
                    std::vector<uint8_t> data;
                    Writer values{data};
                    Transfer(values, section, scratch, 0, row.value("frozen", false));
                    uint64_t id = 0;
                    uint32_t index = UINT32_MAX;
                    reader.named("id,resource", id, index);
                    w(id, section == Section::Meshes ? index : UINT32_MAX,
                      section == Section::Meshes ? UINT32_MAX : index);
                    w.array(data);
                }
            }
            for (bool mesh : {true, false})
            {
                auto key = mesh ? "meshResources" : "imageResources";
                if (!doc.contains(key))
                {
                    w(uint64_t(0));
                    continue;
                }
                auto& resources = doc.at(key);
                if (!resources.is_array())
                    throw std::runtime_error("invalid resource table");
                w(uint64_t(resources.size()));
                for (auto& r : resources)
                {
                    bool linked = r.contains("asset");
                    if (!folder.empty())
                        w(uint8_t(!linked ? 0 : !mesh && r.contains("part") ? 2 : 1));
                    if (linked)
                    {
                        if (folder.empty())
                            throw std::runtime_error("asset reference needs assetFolder");
                        w(String(r.at("asset").get_ref<std::string const&>().c_str()));
                        if (!mesh)
                            w(r.value("srgb", false));
                        if (mesh || r.contains("part"))
                            w(String(r.at("part").get_ref<std::string const&>().c_str()));
                    }
                    else
                        Unhex(r.at("data"), w);
                }
            }
            return true;
        }
        catch (std::exception const& e)
        {
            error = Format("Invalid Foundation Scene JSON: {}", e.what());
            return false;
        }
    }
} // namespace Editor
