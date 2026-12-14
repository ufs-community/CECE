#include "cece/physics/cece_speciation_config.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#include "conf/config.hpp"

namespace cece {

SpeciationConfig SpeciationConfigLoader::Load(const fs::path& mechanism_path, const fs::path& mapping_path, const std::string& dataset) const {
    if (!std::filesystem::exists(mechanism_path)) throw std::runtime_error("Mechanism file not found: " + mechanism_path.native());
    if (!std::filesystem::exists(mapping_path)) throw std::runtime_error("Mapping file not found: " + mapping_path.native());

    // The same mechanism/mapping pair is parsed by both DescribeScheme and
    // Megan3Scheme::Initialize on every runtime creation (including every
    // CCPP evaluate_scheme call). Cache validated configs keyed by path,
    // dataset, size and modification time so on-disk edits still reload.
    static std::mutex cache_mutex;
    static std::unordered_map<std::string, SpeciationConfig> cache;
    const auto stamp = [](const fs::path& path) {
        return std::to_string(std::filesystem::file_size(path)) + "@" +
               std::to_string(std::filesystem::last_write_time(path).time_since_epoch().count());
    };
    const std::string key =
        mechanism_path.native() + "\n" + stamp(mechanism_path) + "\n" + mapping_path.native() + "\n" + stamp(mapping_path) + "\n" + dataset;
    {
        const std::lock_guard<std::mutex> lock(cache_mutex);
        if (const auto it = cache.find(key); it != cache.end()) return it->second;
    }

    conf::Config mechanism = conf::Config::from_file(mechanism_path);
    conf::Config mapping = conf::Config::from_file(mapping_path);
    SpeciationConfig config = ParseMechanism(mechanism.root());
    ParseMapping(mapping.root(), config, dataset);
    Validate(config);

    {
        const std::lock_guard<std::mutex> lock(cache_mutex);
        cache.emplace(key, config);
    }
    return config;
}

SpeciationConfig SpeciationConfigLoader::ParseMechanism(const conf::Value& node) const {
    SpeciationConfig config;
    if (!node["name"]) throw std::invalid_argument("Mechanism file missing required 'name' key");
    config.mechanism_name = node["name"].as_string();

    conf::Value species = node["species"];
    if (!species || species.kind() != conf::Node_Kind::Sequence) throw std::invalid_argument("Mechanism file missing required 'species' list");
    for (std::size_t i = 0; i < species.size(); ++i) {
        conf::Value entry = species[i];
        if (!entry["name"]) throw std::invalid_argument("Mechanism species entry " + std::to_string(i) + " missing required 'name' field");
        if (!entry["molecular weight [kg mol-1]"]) {
            throw std::invalid_argument("Mechanism species entry " + std::to_string(i) + " missing required 'molecular weight [kg mol-1]' field");
        }

        MechanismSpecies sp{entry["name"].as_string(), entry["molecular weight [kg mol-1]"].as_double() * 1000.0};
        if (sp.molecular_weight <= 0.0) throw std::invalid_argument("Mechanism species '" + sp.name + "' has non-positive molecular weight");

        // GEOS-12 addition: aerosol size-bin species declare themselves and carry size properties.
        if (entry["is_aerosol"] && entry["is_aerosol"].as_bool()) {
            sp.is_aerosol = true;
            for (const char* key : {"density [kg m-3]", "lower_radius [um]", "upper_radius [um]"})
                if (!entry[key]) throw std::invalid_argument("Aerosol species '" + sp.name + "' missing required '" + key + "' field");
            sp.density = entry["density [kg m-3]"].as_double();
            sp.lower_radius = entry["lower_radius [um]"].as_double();
            sp.upper_radius = entry["upper_radius [um]"].as_double();
            sp.effective_radius =
                entry["effective_radius [um]"] ? entry["effective_radius [um]"].as_double() : 0.5 * (sp.lower_radius + sp.upper_radius);
            if (sp.density <= 0.0) throw std::invalid_argument("Aerosol species '" + sp.name + "' has non-positive density");
            if (sp.lower_radius <= 0.0 || sp.upper_radius <= 0.0)
                throw std::invalid_argument("Aerosol species '" + sp.name + "' has non-positive radius bounds");
            if (sp.lower_radius >= sp.upper_radius)
                throw std::invalid_argument("Aerosol species '" + sp.name + "' requires lower_radius < upper_radius");
        }

        config.species.push_back(std::move(sp));
    }
    return config;
}

void SpeciationConfigLoader::ParseMapping(const conf::Value& node, SpeciationConfig& config, const std::string& dataset) const {
    if (!node["mechanism"]) throw std::invalid_argument("Mapping file missing required 'mechanism' key");
    conf::Value datasets = node["datasets"];
    if (!datasets || datasets.kind() != conf::Node_Kind::Map) throw std::invalid_argument("Mapping file missing required 'datasets' section");
    conf::Value selected = datasets[dataset];
    if (!selected) throw std::invalid_argument("Requested dataset '" + dataset + "' not found in mapping file");
    if (selected.kind() != conf::Node_Kind::Map) throw std::invalid_argument("Dataset '" + dataset + "' is not a map");
    config.dataset_name = dataset;

    for (const auto& mechanism_species : selected.keys()) {
        conf::Value class_map = selected[mechanism_species];
        if (class_map.kind() != conf::Node_Kind::Map) {
            throw std::invalid_argument("Mechanism species '" + mechanism_species + "' in dataset '" + dataset +
                                        "' is not a map of emission classes");
        }

        // Iterate emission class → scale factor pairs
        for (const auto& class_name : class_map.keys()) {
            EmissionClass emission_class;
            std::string normalized = class_name;
            if (normalized == "false" || normalized == "no") normalized = "NO";
            if (!StringToEmissionClass(normalized, emission_class)) {
                std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                if (!StringToEmissionClass(normalized, emission_class)) {
                    // GEOS-12 addition: allow an aerosol size-bin identity source; the class
                    // names an aerosol species defined in the mechanism, not a gas class.
                    bool is_aerosol_source = false;
                    for (const auto& sp : config.species)
                        if (sp.name == class_name && sp.is_aerosol) {
                            is_aerosol_source = true;
                            break;
                        }
                    if (!is_aerosol_source)
                        throw std::invalid_argument("Invalid emission class '" + class_name + "' for mechanism species '" + mechanism_species + "'");
                    emission_class = EmissionClass::COUNT;  // aerosol-identity sentinel (no gas class)
                }
            }
            double scale_factor = class_map[class_name].as_double();
            if (scale_factor <= 0.0) throw std::invalid_argument("Non-positive scale factor for emission class '" + class_name + "'");
            config.mappings.push_back({mechanism_species, emission_class, scale_factor});
        }
    }
}

void SpeciationConfigLoader::Validate(const SpeciationConfig& config) const {
    std::unordered_set<std::string> species_names;
    for (const auto& species : config.species) species_names.insert(species.name);
    std::vector<std::string> unknown;
    for (const auto& mapping : config.mappings)
        if (!species_names.contains(mapping.mechanism_species)) unknown.push_back(mapping.mechanism_species);
    if (!unknown.empty()) {
        std::sort(unknown.begin(), unknown.end());
        unknown.erase(std::unique(unknown.begin(), unknown.end()), unknown.end());
        std::ostringstream message;
        message << "Mapping references unknown mechanism species not in mechanism file: ";
        for (std::size_t i = 0; i < unknown.size(); ++i) message << (i ? ", " : "") << "'" << unknown[i] << "'";
        throw std::invalid_argument(message.str());
    }
    for (const auto& mapping : config.mappings) {
        // COUNT is the aerosol-identity sentinel (no gas emission class).
        if (mapping.emission_class == EmissionClass::COUNT) continue;
        int index = static_cast<int>(mapping.emission_class);
        if (index < 0 || index >= static_cast<int>(EmissionClass::COUNT)) throw std::invalid_argument("Invalid emission class index");
    }
}

std::string SpeciationConfigLoader::ToYaml(const SpeciationConfig& config) {
    // Direct stream formatting avoids reintroducing yaml-cpp emitter dependency
    std::ostringstream out;
    out << "name: \"" << config.mechanism_name << "\"\nspecies:\n";
    for (const auto& species : config.species) {
        out << "  - name: \"" << species.name << "\"\n";
        out << "    molecular weight [kg mol-1]: " << species.molecular_weight / 1000.0 << "\n";
        // Aerosol size-bin species must round-trip their size properties, else
        // they reload as gas species and their identity mappings fail to parse.
        if (species.is_aerosol) {
            out << "    is_aerosol: true\n";
            out << "    density [kg m-3]: " << species.density << "\n";
            out << "    lower_radius [um]: " << species.lower_radius << "\n";
            out << "    upper_radius [um]: " << species.upper_radius << "\n";
            out << "    effective_radius [um]: " << species.effective_radius << "\n";
        }
    }
    out << "mechanism: \"" << config.mechanism_name << "\"\ndatasets:\n  \"" << config.dataset_name << "\":\n";
    std::unordered_map<std::string, std::vector<const SpeciationMapping*>> grouped;
    for (const auto& mapping : config.mappings) grouped[mapping.mechanism_species].push_back(&mapping);
    for (const auto& [species, mappings] : grouped) {
        out << "    \"" << species << "\":\n";
        for (const auto* mapping : mappings) {
            // COUNT is the aerosol-identity sentinel: the class names the aerosol
            // species itself (not a gas class), so round-trip the species name
            // rather than EmissionClassToString's "UNKNOWN".
            const std::string class_key =
                mapping->emission_class == EmissionClass::COUNT ? mapping->mechanism_species : EmissionClassToString(mapping->emission_class);
            out << "      \"" << class_key << "\": " << mapping->scale_factor << "\n";
        }
    }
    return out.str();
}

}  // namespace cece
