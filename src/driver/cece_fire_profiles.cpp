// SPDX-License-Identifier: Apache-2.0
#include "cece/physics/cece_fire.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>

#include "cece/cece_fire_runtime.hpp"
#include "cece_fire_file.hpp"
#include "conf/config.hpp"
#include "conf/value.hpp"

namespace cece {

void RegisterFireProfileLoader() {
    static std::once_flag registered;
    std::call_once(registered, [] { RegisterFireTargetProfileLoader(LoadFireTargetProfile); });
}

namespace {

bool IsSha256(std::string_view digest) {
    return digest.size() == 64 &&
           std::all_of(digest.begin(), digest.end(), [](char value) { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); });
}

[[noreturn]] void Invalid(std::string_view field, std::string_view message) {
    throw std::invalid_argument("Fire target profile." + std::string(field) + ": " + std::string(message));
}

void OnlyKeys(const conf::Value& node, const std::set<std::string>& allowed, std::string_view field) {
    if (node.kind() != conf::Node_Kind::Map) Invalid(field, "must be a mapping");
    for (const auto& key : node.keys()) {
        if (!allowed.contains(key)) Invalid(field, "unknown key '" + key + "'");
    }
}

std::string Text(const conf::Value& node, std::string_view field) {
    const auto value = node.try_string();
    if (!value || value->find_first_not_of(" \t\r\n") == std::string::npos) Invalid(field, "must be a nonempty string");
    return *value;
}

double Positive(const conf::Value& node, std::string_view field, bool allow_zero = false) {
    const auto value = node.try_double();
    if (!value || !std::isfinite(*value) || (allow_zero ? *value < 0 : *value <= 0)) {
        Invalid(field, allow_zero ? "must be finite and nonnegative" : "must be finite and positive");
    }
    return *value;
}

void Require(const conf::Value& node, std::string_view key, std::string_view field) {
    if (!node[std::string(key)]) Invalid(field, "missing required key '" + std::string(key) + "'");
}

std::map<std::string, double> PositiveStringMap(const conf::Value& node, std::string_view field) {
    if (node.kind() != conf::Node_Kind::Map) Invalid(field, "must be a mapping");
    std::map<std::string, double> result;
    for (const auto& key : node.keys()) result.emplace(key, Positive(node[key], std::string(field) + "." + key));
    return result;
}

std::map<FireBulkSpecies, double> PositiveBulkMap(const conf::Value& node, std::string_view field) {
    if (node.kind() != conf::Node_Kind::Map) Invalid(field, "must be a mapping");
    std::map<FireBulkSpecies, double> result;
    for (const auto& key : node.keys()) {
        FireBulkSpecies species;
        try {
            species = FireSpeciesFromName(key);
        } catch (const std::invalid_argument&) {
            Invalid(field, "unknown canonical fire species '" + key + "'");
        }
        result.emplace(species, Positive(node[key], std::string(field) + "." + key));
    }
    return result;
}

FireMappingBasis ParseBasis(std::string_view basis) {
    if (basis == "mass") return FireMappingBasis::Mass;
    if (basis == "molar") return FireMappingBasis::Molar;
    if (basis == "carbon_molar") return FireMappingBasis::CarbonMolar;
    if (basis == "number") return FireMappingBasis::Number;
    Invalid("typed_mappings.basis", "must be mass, molar, carbon_molar or number");
}

FireBulkSpecies ParseSpecies(std::string_view text, std::string_view field) {
    try {
        return FireSpeciesFromName(text);
    } catch (const std::invalid_argument&) {
        Invalid(field, "must name a canonical bulk fire species");
    }
}

bool Close(double lhs, double rhs, double tolerance = 1e-12) {
    return std::abs(lhs - rhs) <= tolerance;
}

}  // namespace

FireTargetProfile LoadFireTargetProfile(const std::string& path, const std::string& expected_target_id, const std::string& expected_target_version) {
    if (expected_target_id.empty() || expected_target_version.empty()) Invalid("identity", "expected target id/version are required");
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Fire target profile file not found: " + path);
    const auto profile_path = std::filesystem::canonical(path);
    const auto content = fire_io::ReadTextFile(profile_path.string());
    conf::Config file = conf::Config::from_string(content);
    const auto& root = file.root();
    OnlyKeys(root,
             {"schema_version", "production_eligible", "mapping_factor_semantics", "identity", "assets", "mechanism_species", "typed_mappings",
              "conversion_factors", "nox_partition", "oc_om_policy", "source_disposition", "budgets_tolerances"},
             "root");
    Require(root, "schema_version", "schema_version");
    if (root["schema_version"].try_int() != std::optional<int>{1}) Invalid("schema_version", "only version 1 is supported");
    Require(root, "production_eligible", "production_eligible");
    if (root["production_eligible"].try_bool() != std::optional<bool>{false}) {
        Invalid("production_eligible", "production certification is not available through this loader");
    }

    FireTargetProfile profile{};
    const auto identity = root["identity"];
    OnlyKeys(identity, {"id", "version", "target_id", "target_version"}, "identity");
    for (const auto key : {"id", "version", "target_id", "target_version"}) Require(identity, key, "identity");
    profile.identity.id = Text(identity["id"], "identity.id");
    profile.identity.version = Text(identity["version"], "identity.version");
    profile.target_id = Text(identity["target_id"], "identity.target_id");
    profile.target_version = Text(identity["target_version"], "identity.target_version");
    if (profile.target_id != expected_target_id || profile.target_version != expected_target_version) {
        Invalid("identity", "profile target id/version does not match the requested configuration");
    }
    profile.identity.content_sha256 = FireContentSha256(content);
    profile.production_eligible = false;
    const auto factor_semantics = root["mapping_factor_semantics"].string_or("partition");
    if (factor_semantics == "partition") {
        profile.mapping_factor_semantics = FireMappingFactorSemantics::Partition;
    } else if (factor_semantics == "independent_coefficients") {
        profile.mapping_factor_semantics = FireMappingFactorSemantics::IndependentCoefficients;
    } else {
        Invalid("mapping_factor_semantics", "must be partition or independent_coefficients");
    }

    const auto assets = root["assets"];
    if (assets.kind() != conf::Node_Kind::Sequence || assets.size() == 0) Invalid("assets", "must be a nonempty list of hash-pinned assets");
    for (std::size_t i = 0; i < assets.size(); ++i) {
        const auto asset = assets[i];
        const auto field = "assets[" + std::to_string(i) + "]";
        OnlyKeys(asset, {"name", "path", "sha256"}, field);
        for (const auto key : {"name", "path", "sha256"}) Require(asset, key, field);
        const auto name = Text(asset["name"], field + ".name");
        const auto asset_path = std::filesystem::weakly_canonical(profile_path.parent_path() / Text(asset["path"], field + ".path"));
        const auto expected_hash = Text(asset["sha256"], field + ".sha256");
        if (!IsSha256(expected_hash)) Invalid(field + ".sha256", "must contain lowercase SHA256");
        if (!profile.asset_hashes.emplace(name, expected_hash).second) Invalid(field + ".name", "must be unique");
        if (FireFileSha256(asset_path.string()) != expected_hash) Invalid(field, "asset content SHA256 does not match the declared digest");
    }

    const auto mechanisms = root["mechanism_species"];
    if (mechanisms.kind() != conf::Node_Kind::Sequence || mechanisms.size() == 0) Invalid("mechanism_species", "must be a nonempty list");
    std::set<std::string> mechanism_names;
    for (std::size_t i = 0; i < mechanisms.size(); ++i) {
        const auto species = mechanisms[i];
        const auto field = "mechanism_species[" + std::to_string(i) + "]";
        OnlyKeys(species, {"name", "molecular_weight_g_mol"}, field);
        Require(species, "name", field);
        std::optional<double> molecular_weight;
        if (species["molecular_weight_g_mol"]) {
            molecular_weight = Positive(species["molecular_weight_g_mol"], field + ".molecular_weight_g_mol");
        }
        FireTargetSpecies target{Text(species["name"], field + ".name"), molecular_weight};
        if (!mechanism_names.insert(target.name).second) Invalid(field + ".name", "target species names must be unique");
        profile.mechanism_species.push_back(std::move(target));
    }

    const auto conversions = root["conversion_factors"];
    OnlyKeys(
        conversions,
        {"source_molecular_weights_g_mol", "target_molecular_weights_g_mol", "source_carbon_numbers", "target_carbon_numbers", "aerosol_factors"},
        "conversion_factors");
    for (const auto key :
         {"source_molecular_weights_g_mol", "target_molecular_weights_g_mol", "source_carbon_numbers", "target_carbon_numbers", "aerosol_factors"})
        Require(conversions, key, "conversion_factors");
    profile.conversion_factors.source_molecular_weights_g_mol =
        PositiveBulkMap(conversions["source_molecular_weights_g_mol"], "conversion_factors.source_molecular_weights_g_mol");
    profile.conversion_factors.target_molecular_weights_g_mol =
        PositiveStringMap(conversions["target_molecular_weights_g_mol"], "conversion_factors.target_molecular_weights_g_mol");
    profile.conversion_factors.source_carbon_numbers =
        PositiveBulkMap(conversions["source_carbon_numbers"], "conversion_factors.source_carbon_numbers");
    profile.conversion_factors.target_carbon_numbers =
        PositiveStringMap(conversions["target_carbon_numbers"], "conversion_factors.target_carbon_numbers");
    if (conversions["aerosol_factors"].kind() != conf::Node_Kind::Map) Invalid("conversion_factors.aerosol_factors", "must be a mapping");
    if (conversions["aerosol_factors"].size() != 0) {
        profile.conversion_factors.aerosol_factors = PositiveStringMap(conversions["aerosol_factors"], "conversion_factors.aerosol_factors");
    }
    for (const auto& target : profile.mechanism_species) {
        if (const auto found = profile.conversion_factors.target_molecular_weights_g_mol.find(target.name);
            found != profile.conversion_factors.target_molecular_weights_g_mol.end() && target.molecular_weight_g_mol &&
            !Close(found->second, *target.molecular_weight_g_mol)) {
            Invalid("conversion_factors.target_molecular_weights_g_mol", "must agree with mechanism_species molecular weights");
        }
    }

    const auto mappings = root["typed_mappings"];
    if (mappings.kind() != conf::Node_Kind::Sequence || mappings.size() == 0) Invalid("typed_mappings", "must be a nonempty list");
    for (std::size_t i = 0; i < mappings.size(); ++i) {
        const auto mapping = mappings[i];
        const auto field = "typed_mappings[" + std::to_string(i) + "]";
        OnlyKeys(mapping, {"source_species", "target_species", "basis", "factor", "output_unit", "composition_profile"}, field);
        for (const auto key : {"source_species", "target_species", "basis", "factor", "output_unit"}) Require(mapping, key, field);
        FireTypedMapping typed{ParseSpecies(Text(mapping["source_species"], field + ".source_species"), field + ".source_species"),
                               Text(mapping["target_species"], field + ".target_species"),
                               ParseBasis(Text(mapping["basis"], field + ".basis")),
                               Positive(mapping["factor"], field + ".factor", true),
                               Text(mapping["output_unit"], field + ".output_unit"),
                               std::nullopt};
        if (mapping["composition_profile"]) {
            const auto composition = mapping["composition_profile"];
            OnlyKeys(composition, {"id", "version", "content_sha256"}, field + ".composition_profile");
            for (const auto key : {"id", "version", "content_sha256"}) Require(composition, key, field + ".composition_profile");
            FireProfileIdentity identity{Text(composition["id"], field + ".composition_profile.id"),
                                         Text(composition["version"], field + ".composition_profile.version"),
                                         Text(composition["content_sha256"], field + ".composition_profile.content_sha256")};
            if (!IsSha256(identity.content_sha256)) Invalid(field + ".composition_profile.content_sha256", "must contain lowercase SHA256");
            typed.composition_profile = std::move(identity);
        }
        if (!mechanism_names.contains(typed.target_species)) Invalid(field + ".target_species", "is absent from mechanism_species");
        const auto basis_unit = typed.basis == FireMappingBasis::Mass          ? "kg"
                                : typed.basis == FireMappingBasis::Molar       ? "kmol"
                                : typed.basis == FireMappingBasis::CarbonMolar ? "kmol-C"
                                                                               : "count";
        if (typed.output_unit != basis_unit) Invalid(field + ".output_unit", "does not match the declared mapping basis");
        const auto source = typed.source_species;
        const auto& factors = profile.conversion_factors;
        if (typed.basis == FireMappingBasis::Molar || typed.basis == FireMappingBasis::CarbonMolar) {
            if (!factors.source_molecular_weights_g_mol.contains(source) || !factors.target_molecular_weights_g_mol.contains(typed.target_species)) {
                Invalid(field + ".basis", "requires source and target molecular weights");
            }
        }
        if (typed.basis == FireMappingBasis::CarbonMolar &&
            (!factors.source_carbon_numbers.contains(source) || !factors.target_carbon_numbers.contains(typed.target_species))) {
            Invalid(field + ".basis", "requires source and target carbon numbers");
        }
        if (typed.basis == FireMappingBasis::Number && !factors.aerosol_factors.contains(typed.target_species)) {
            Invalid(field + ".basis", "requires a named target aerosol factor");
        }
        profile.mappings.push_back(std::move(typed));
    }

    const auto nox = root["nox_partition"];
    if (nox) {
        OnlyKeys(nox, {"reference_basis", "no_mass_fraction", "no2_mass_fraction", "no_target_species", "no2_target_species", "partition_basis"},
                 "nox_partition");
        for (const auto key : {"reference_basis", "no_mass_fraction", "no2_mass_fraction", "no_target_species", "no2_target_species"})
            Require(nox, key, "nox_partition");
        const auto basis = Text(nox["reference_basis"], "nox_partition.reference_basis");
        if (basis != "NO" && basis != "NO2") Invalid("nox_partition.reference_basis", "must be NO or NO2");
        FireNoxPartition partition{basis == "NO" ? FireNoxReferenceBasis::NO : FireNoxReferenceBasis::NO2,
                                   Positive(nox["no_mass_fraction"], "nox_partition.no_mass_fraction", true),
                                   Positive(nox["no2_mass_fraction"], "nox_partition.no2_mass_fraction", true),
                                   Text(nox["no_target_species"], "nox_partition.no_target_species"),
                                   Text(nox["no2_target_species"], "nox_partition.no2_target_species")};
        if (!mechanism_names.contains(partition.no_target_species) || !mechanism_names.contains(partition.no2_target_species) ||
            partition.no_target_species == partition.no2_target_species) {
            Invalid("nox_partition", "distinct target species must exist in the mechanism");
        }
        const auto partition_basis = nox["partition_basis"].string_or("mass");
        double total = partition.no_mass_fraction + partition.no2_mass_fraction;
        if (partition_basis == "molar_equivalent") {
            if (partition.reference_basis != FireNoxReferenceBasis::NO2 ||
                !profile.conversion_factors.source_molecular_weights_g_mol.contains(FireBulkSpecies::NOX) ||
                !profile.conversion_factors.target_molecular_weights_g_mol.contains(partition.no_target_species) ||
                !profile.conversion_factors.target_molecular_weights_g_mol.contains(partition.no2_target_species)) {
                Invalid("nox_partition", "molar_equivalent requires NO2 reference and source, NO and NO2 molecular weights");
            }
            const auto reference_weight = profile.conversion_factors.source_molecular_weights_g_mol.at(FireBulkSpecies::NOX);
            const auto no_weight = profile.conversion_factors.target_molecular_weights_g_mol.at(partition.no_target_species);
            const auto no2_weight = profile.conversion_factors.target_molecular_weights_g_mol.at(partition.no2_target_species);
            if (!Close(reference_weight, no2_weight)) {
                Invalid("nox_partition", "NO2 target molecular weight must match the NOX reference weight");
            }
            total = partition.no_mass_fraction * reference_weight / no_weight + partition.no2_mass_fraction * reference_weight / no2_weight;
            partition.partition_basis = FireNoxPartitionBasis::MolarEquivalent;
        } else if (partition_basis != "mass") {
            Invalid("nox_partition.partition_basis", "must be mass or molar_equivalent");
        }
        if (!Close(total, 1)) {
            Invalid("nox_partition", "partition must conserve the declared mass or molar-equivalent basis");
        }
        profile.nox_partition = std::move(partition);
    }

    const auto oc = root["oc_om_policy"];
    OnlyKeys(oc, {"kind", "om_per_oc"}, "oc_om_policy");
    Require(oc, "kind", "oc_om_policy");
    const auto oc_kind = Text(oc["kind"], "oc_om_policy.kind");
    if (oc_kind == "preserve_oc") {
        if (oc["om_per_oc"]) Invalid("oc_om_policy.om_per_oc", "is prohibited with preserve_oc");
        profile.oc_om_policy = FireOcOmPolicy{FireOcOmPolicyKind::PreserveOc, 1};
    } else if (oc_kind == "convert_with_factor") {
        Require(oc, "om_per_oc", "oc_om_policy");
        profile.oc_om_policy = FireOcOmPolicy{FireOcOmPolicyKind::ConvertWithFactor, Positive(oc["om_per_oc"], "oc_om_policy.om_per_oc")};
    } else {
        Invalid("oc_om_policy.kind", "must be preserve_oc or convert_with_factor");
    }

    const auto dispositions = root["source_disposition"];
    OnlyKeys(dispositions, {"CO2", "CO", "CH4", "PM25", "TPM", "SO2", "OC", "BC", "NOX", "NH3", "VOC"}, "source_disposition");
    std::map<FireBulkSpecies, std::size_t> mapping_counts;
    std::map<FireBulkSpecies, FireMappingBasis> mapping_basis;
    std::map<FireBulkSpecies, double> factor_totals;
    std::map<std::pair<FireBulkSpecies, std::string>, double> component_factor_totals;
    std::map<FireBulkSpecies, std::size_t> invariant_mapping_counts;
    std::map<FireBulkSpecies, std::set<std::string>> invariant_targets;
    std::map<FireBulkSpecies, std::set<std::string>> component_targets;
    for (const auto& mapping : profile.mappings) {
        ++mapping_counts[mapping.source_species];
        if (mapping.composition_profile) {
            component_factor_totals[{mapping.source_species, mapping.composition_profile->id + "\n" + mapping.composition_profile->version + "\n" +
                                                                 mapping.composition_profile->content_sha256}] += mapping.factor;
            component_targets[mapping.source_species].insert(mapping.target_species);
        } else {
            ++invariant_mapping_counts[mapping.source_species];
            invariant_targets[mapping.source_species].insert(mapping.target_species);
        }
    }
    for (const auto& mapping : profile.mappings) {
        const auto [it, inserted] = mapping_basis.emplace(mapping.source_species, mapping.basis);
        if (!inserted && it->second != mapping.basis) {
            Invalid("typed_mappings", "one bulk source cannot mix quantity bases");
        }
        if (!mapping.composition_profile) factor_totals[mapping.source_species] += mapping.factor;
    }
    for (const auto& [key, total] : component_factor_totals) {
        const auto species = key.first;
        if (invariant_mapping_counts[species] != 0 && profile.mapping_factor_semantics != FireMappingFactorSemantics::IndependentCoefficients) {
            Invalid("typed_mappings", "mixed invariant and composition-specific mappings require independent coefficients");
        }
        if (profile.mapping_factor_semantics == FireMappingFactorSemantics::Partition && !Close(total, 1)) {
            Invalid("typed_mappings", "composition-specific mapping factors must form a unit-sum partition for each composition profile");
        }
    }
    for (const auto& [species, targets] : component_targets) {
        for (const auto& target : targets) {
            if (invariant_targets[species].contains(target)) {
                Invalid("typed_mappings", "invariant and composition-specific mappings for a source must use distinct targets");
            }
        }
    }
    for (const auto species_name : {"CO2", "CO", "CH4", "PM25", "TPM", "SO2", "OC", "BC", "NOX", "NH3", "VOC"}) {
        const auto species = FireSpeciesFromName(species_name);
        if (!dispositions[species_name]) Invalid("source_disposition", "must declare every canonical bulk species");
        const auto entry = dispositions[species_name];
        const auto field = "source_disposition." + std::string(species_name);
        OnlyKeys(entry, {"kind", "reason"}, field);
        Require(entry, "kind", field);
        const auto kind = Text(entry["kind"], field + ".kind");
        FireSourceDisposition disposition;
        if (kind == "mapped")
            disposition.kind = FireSourceDispositionKind::Mapped;
        else if (kind == "diagnostic_only")
            disposition.kind = FireSourceDispositionKind::DiagnosticOnly;
        else if (kind == "excluded")
            disposition.kind = FireSourceDispositionKind::Excluded;
        else
            Invalid(field + ".kind", "must be mapped, diagnostic_only or excluded");
        if (entry["reason"]) disposition.reason = Text(entry["reason"], field + ".reason");
        if (disposition.kind == FireSourceDispositionKind::Mapped && mapping_counts[species] == 0) {
            Invalid(field, "mapped sources require at least one typed mapping");
        }
        if (profile.mapping_factor_semantics == FireMappingFactorSemantics::Partition && disposition.kind == FireSourceDispositionKind::Mapped &&
            invariant_mapping_counts[species] > 0 &&
            !(species == FireBulkSpecies::NOX && profile.nox_partition &&
              profile.nox_partition->partition_basis == FireNoxPartitionBasis::MolarEquivalent) &&
            !Close(factor_totals[species], 1)) {
            Invalid(field, "mapping factors for each source must form an explicit unit-sum partition");
        }
        if (disposition.kind != FireSourceDispositionKind::Mapped && mapping_counts[species] != 0) {
            Invalid(field, "diagnostic-only/excluded sources cannot have target mappings");
        }
        if (disposition.kind != FireSourceDispositionKind::Mapped && disposition.reason.empty()) {
            Invalid(field + ".reason", "non-mapped disposition requires an explicit reason");
        }
        profile.dispositions.emplace(species, std::move(disposition));
    }
    for (const auto& mapping : profile.mappings) {
        if (profile.dispositions.at(mapping.source_species).kind != FireSourceDispositionKind::Mapped) {
            Invalid("typed_mappings", "source species disposition must be mapped");
        }
    }
    if (mapping_counts[FireBulkSpecies::NOX] > 0) {
        if (!profile.nox_partition) Invalid("nox_partition", "is required when NOX is mapped");
        double mapped_no = 0, mapped_no2 = 0;
        for (const auto& mapping : profile.mappings) {
            if (mapping.source_species != FireBulkSpecies::NOX) continue;
            if (mapping.basis != FireMappingBasis::Mass) Invalid("typed_mappings", "NOX partition mappings must retain a mass basis");
            if (mapping.target_species == profile.nox_partition->no_target_species)
                mapped_no += mapping.factor;
            else if (mapping.target_species == profile.nox_partition->no2_target_species)
                mapped_no2 += mapping.factor;
            else
                Invalid("typed_mappings", "NOX mappings must use the declared NO/NO2 partition targets");
        }
        if (!Close(mapped_no, profile.nox_partition->no_mass_fraction) || !Close(mapped_no2, profile.nox_partition->no2_mass_fraction)) {
            Invalid("nox_partition", "fractions must agree with the explicit NOX mass mappings");
        }
    }

    const auto tolerances = root["budgets_tolerances"];
    OnlyKeys(tolerances, {"relative", "absolute"}, "budgets_tolerances");
    Require(tolerances, "relative", "budgets_tolerances");
    Require(tolerances, "absolute", "budgets_tolerances");
    profile.budget_tolerances = FireBudgetTolerances{Positive(tolerances["relative"], "budgets_tolerances.relative"),
                                                     Positive(tolerances["absolute"], "budgets_tolerances.absolute", true)};
    if (profile.budget_tolerances.relative > 1) Invalid("budgets_tolerances.relative", "must not exceed 1");
    return profile;
}

FireTemporalAllocationProfile LoadFireTemporalAllocationProfile(const std::string& path) {
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Fire temporal profile file not found: " + path);
    const auto content = fire_io::ReadTextFile(std::filesystem::canonical(path).string());
    conf::Config file = conf::Config::from_string(content);
    const auto& root = file.root();
    const auto invalid = [](std::string_view field, std::string_view reason) {
        throw std::invalid_argument("Fire temporal profile." + std::string(field) + ": " + std::string(reason));
    };
    const std::set<std::string> allowed{"schema_version", "profile_id", "version", "time_basis", "supported_source_cadence_seconds", "weights"};
    if (root.kind() != conf::Node_Kind::Map) invalid("root", "must be a mapping");
    for (const auto& key : root.keys()) {
        if (!allowed.contains(key)) invalid("root", "unknown key '" + key + "'");
    }
    if (root["schema_version"].try_int() != std::optional<int>{1}) invalid("schema_version", "only version 1 is supported");
    const auto nonempty = [&](const conf::Value& node, std::string_view field) {
        const auto text = node.try_string();
        if (!text || text->find_first_not_of(" \t\r\n") == std::string::npos) invalid(field, "must be a nonempty string");
        return *text;
    };
    const auto cadence_value = root["supported_source_cadence_seconds"].try_int();
    const auto cadence = cadence_value.value_or(0);
    if (!cadence_value || cadence <= 0) invalid("supported_source_cadence_seconds", "must be a positive integer");
    const auto time_basis = nonempty(root["time_basis"], "time_basis");
    FireTemporalProfileTimeBasis basis;
    if (time_basis == "UTC") {
        basis = FireTemporalProfileTimeBasis::Utc;
    } else if (time_basis == "local_solar_time") {
        basis = FireTemporalProfileTimeBasis::LocalSolar;
    } else {
        invalid("time_basis", "must be UTC or local_solar_time");
    }
    const auto weights = root["weights"];
    if (weights.kind() != conf::Node_Kind::Sequence || weights.size() == 0) invalid("weights", "must be a nonempty sequence");
    std::vector<FireTemporalWeightSegment> segments;
    segments.reserve(weights.size());
    std::int64_t cursor = 0;
    double integral = 0;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        const auto weight = weights[i];
        const auto field = "weights[" + std::to_string(i) + "]";
        if (weight.kind() != conf::Node_Kind::Map) invalid(field, "must be a mapping");
        const std::set<std::string> weight_keys{"offset_seconds", "duration_seconds", "weight_per_second"};
        for (const auto& key : weight.keys()) {
            if (!weight_keys.contains(key)) invalid(field, "unknown key '" + key + "'");
        }
        const auto offset = weight["offset_seconds"].try_int();
        const auto duration = weight["duration_seconds"].try_int();
        const auto rate = weight["weight_per_second"].try_double();
        const auto offset_seconds = offset.value_or(-1);
        const auto duration_seconds = duration.value_or(0);
        const auto weight_per_second = rate.value_or(std::numeric_limits<double>::quiet_NaN());
        if (!offset || !duration || !rate || offset_seconds != cursor || duration_seconds <= 0 || !std::isfinite(weight_per_second) ||
            weight_per_second < 0 || offset_seconds > cadence || duration_seconds > cadence - offset_seconds) {
            invalid(field, "weights must be finite, nonnegative, contiguous, positive-duration and within the supported cadence");
        }
        const auto end = offset_seconds + duration_seconds;
        segments.push_back({offset_seconds, end, weight_per_second});
        integral += static_cast<double>(duration_seconds) * weight_per_second;
        cursor = end;
    }
    if (cursor != cadence || !std::isfinite(integral) || std::abs(integral - 1.0) > 1e-12) {
        invalid("weights", "segments must cover the supported cadence and integrate to one");
    }
    const auto profile_id = nonempty(root["profile_id"], "profile_id");
    const auto version = nonempty(root["version"], "version");
    return {{profile_id, version, FireContentSha256(content)}, basis, cadence, std::move(segments)};
}

}  // namespace cece
