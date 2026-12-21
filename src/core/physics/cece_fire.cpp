// SPDX-License-Identifier: Apache-2.0
#include "cece/physics/cece_fire.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

#include "cece/cece_physics_factory.hpp"
#include "cece/cece_fire_runtime.hpp"
#include "conf/value.hpp"

namespace cece {
namespace {

}  // namespace

static PhysicsRegistration<FireScheme> register_fire_scheme("fire");

void FireScheme::Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) {
    BasePhysicsScheme::Initialize(config, diag_manager);
    runtime_adapter_ = nullptr;
    cutoff_mode_.reset();
    availability_cutoff_.reset();
    last_committed_elapsed_seconds_ = 0;
    pending_elapsed_seconds_ = 0;
    interval_pending_ = false;
    staged_bulk_.reset();
    staged_target_specific_.reset();
    staged_bulk_view_ = nullptr;
    staged_target_specific_view_ = nullptr;
    profile_.reset();
    requested_species_.clear();
    native_diagnostic_species_.clear();
    target_id_ = config["target_id"].string_or("");
    target_version_ = config["target_version"].string_or("");
    if (target_id_.empty() || target_version_.empty()) {
        throw std::invalid_argument("Fire scheme requires nonempty target_id and target_version");
    }

    const auto chemistry_state = config["chemistry_state"].string_or("bulk");
    if (chemistry_state == "bulk") {
        const auto mapping_file = config["fire_mapping_file"].string_or("");
        if (mapping_file.empty()) throw std::invalid_argument("Fire bulk chemistry requires fire_mapping_file");
        const auto requested = config["requested_species"];
        if (!requested) {
            requested_species_.assign(kFireBulkSpecies.begin(), kFireBulkSpecies.end());
        } else if (requested.kind() != conf::Node_Kind::Sequence || requested.size() == 0) {
            throw std::invalid_argument("Fire bulk chemistry requires a nonempty requested_species list");
        } else {
            for (const auto& species_name : requested.as_string_list()) {
                requested_species_.push_back(FireSpeciesFromName(species_name));
            }
        }
        if (config["native_diagnostic_species"]) {
            for (const auto& species_name : config["native_diagnostic_species"].as_string_list()) {
                native_diagnostic_species_.push_back(FireSpeciesFromName(species_name));
            }
        }
        profile_ = LoadRegisteredFireTargetProfile(mapping_file, target_id_, target_version_);
    } else if (chemistry_state == "target_specific") {
        if (config["fire_mapping_file"]) {
            throw std::invalid_argument("Fire target_specific chemistry must bypass fire_mapping_file");
        }
    } else {
        throw std::invalid_argument("Fire chemistry_state must be bulk or target_specific");
    }
}

void FireScheme::ConfigureRuntime(FireRuntimeAdapter& adapter, const FireConfig& config) {
    if (runtime_adapter_) throw std::logic_error("Fire runtime adapter is already configured");
    runtime_adapter_ = &adapter;
    cutoff_mode_ = config.cutoff_mode;
    availability_cutoff_ = config.availability_cutoff;
}

void FireScheme::PrepareStep(const PhysicsStepContext& context) {
    if (!runtime_adapter_ || !cutoff_mode_) throw std::runtime_error("Fire runtime adapter is unavailable or not initialized");
    if (interval_pending_) throw std::logic_error("Fire scheme has an uncommitted interval");
    if (context.elapsed_seconds <= last_committed_elapsed_seconds_) {
        throw std::invalid_argument("Fire clock interval must advance beyond the last committed interval");
    }

    const FireRuntimeIntervalRequest request{
        FireUtcTime::FromEpochSeconds(context.start_epoch_seconds + last_committed_elapsed_seconds_),
        FireUtcTime::FromEpochSeconds(context.start_epoch_seconds + context.elapsed_seconds),
        *cutoff_mode_ == FireCutoffMode::Fixed ? availability_cutoff_ : std::nullopt, context.elapsed_seconds};
    try {
        const auto inventory = runtime_adapter_->PrepareInterval(request);
        if (const auto* bulk = std::get_if<std::reference_wrapper<const FireBulkInventory>>(&inventory)) {
            StageBorrowedBulkInventory(bulk->get());
        } else {
            StageBorrowedTargetSpecificInventory(std::get<std::reference_wrapper<const FireTargetSpecificInventory>>(inventory).get());
        }
        pending_elapsed_seconds_ = context.elapsed_seconds;
        interval_pending_ = true;
    } catch (...) {
        DiscardStagedInventory();
        runtime_adapter_->AbortInterval();
        throw;
    }
}

void FireScheme::CommitStep() {
    if (!interval_pending_) return;
    try {
        runtime_adapter_->CommitInterval();
        last_committed_elapsed_seconds_ = pending_elapsed_seconds_;
        interval_pending_ = false;
    } catch (...) {
        AbortStep();
        throw;
    }
}

void FireScheme::AbortStep() noexcept {
    if (!interval_pending_) return;
    DiscardStagedInventory();
    runtime_adapter_->AbortInterval();
    interval_pending_ = false;
}

void FireScheme::Finalize() {
    AbortStep();
    DiscardStagedInventory();
    runtime_adapter_ = nullptr;
    cutoff_mode_.reset();
    availability_cutoff_.reset();
}

std::vector<std::string> FireScheme::ExportFieldNames() const {
    std::vector<std::string> names;
    if (!profile_) return names;
    std::set<FireBulkSpecies> requested(requested_species_.begin(), requested_species_.end());
    std::map<std::string, std::string> targets;
    for (const auto& mapping : profile_->mappings) {
        if (!requested.contains(mapping.source_species)) continue;
        if (mapping.output_unit != "kg") {
            throw std::invalid_argument("FireScheme currently exports only mass-based target fields in kg");
        }
        targets.emplace(mapping.target_species, mapping.output_unit);
    }
    if (targets.empty()) throw std::invalid_argument("Fire target profile produces no requested target fields");
    std::set<std::string> output_names;
    for (const auto& target : profile_->mechanism_species) {
        if (!targets.contains(target.name)) continue;
        const auto name = target.name.starts_with("FIRE_") ? target.name : "FIRE_" + target.name;
        auto output_name = MapOutput(name);
        if (!output_names.insert(output_name).second) {
            throw std::invalid_argument("Fire target fields map to duplicate output '" + output_name + "'");
        }
        names.push_back(std::move(output_name));
    }
    for (const auto species : native_diagnostic_species_) {
        auto name = MapOutput("FIRE_NATIVE_" + std::string(FireSpeciesName(species)));
        if (!output_names.insert(name).second) {
            throw std::invalid_argument("Fire diagnostic fields map to duplicate output '" + name + "'");
        }
        names.push_back(std::move(name));
    }
    return names;
}

void FireScheme::StageBulkInventory(FireBulkInventory inventory) {
    if (!profile_) throw std::logic_error("Fire bulk inventory cannot be staged unless bulk chemistry is configured");
    if (staged_bulk_view_ || staged_target_specific_view_) throw std::logic_error("Fire scheme already has an unconsumed interval staged");
    staged_bulk_.emplace(std::move(inventory));
    staged_bulk_view_ = &*staged_bulk_;
}

void FireScheme::StageTargetSpecificInventory(FireTargetSpecificInventory inventory) {
    if (profile_) throw std::logic_error("Fire target-specific inventory cannot be staged when bulk chemistry is configured");
    if (staged_bulk_view_ || staged_target_specific_view_) throw std::logic_error("Fire scheme already has an unconsumed interval staged");
    if (inventory.target_id != target_id_ || inventory.target_version != target_version_) {
        throw std::invalid_argument("Fire target-specific inventory target id/version does not match the configured target");
    }
    staged_target_specific_.emplace(std::move(inventory));
    staged_target_specific_view_ = &*staged_target_specific_;
}

void FireScheme::StageBorrowedBulkInventory(const FireBulkInventory& inventory) {
    if (!profile_) throw std::logic_error("Fire bulk inventory cannot be staged unless bulk chemistry is configured");
    if (staged_bulk_view_ || staged_target_specific_view_) throw std::logic_error("Fire scheme already has an unconsumed interval staged");
    staged_bulk_view_ = &inventory;
}

void FireScheme::StageBorrowedTargetSpecificInventory(const FireTargetSpecificInventory& inventory) {
    if (profile_) throw std::logic_error("Fire target-specific inventory cannot be staged when bulk chemistry is configured");
    if (staged_bulk_view_ || staged_target_specific_view_) throw std::logic_error("Fire scheme already has an unconsumed interval staged");
    if (inventory.target_id != target_id_ || inventory.target_version != target_version_) {
        throw std::invalid_argument("Fire target-specific inventory target id/version does not match the configured target");
    }
    staged_target_specific_view_ = &inventory;
}

void FireScheme::DiscardStagedInventory() noexcept {
    staged_bulk_view_ = nullptr;
    staged_target_specific_view_ = nullptr;
    staged_bulk_.reset();
    staged_target_specific_.reset();
}

void FireScheme::ExportMassFlux(const FireInputIdentity& identity, const std::vector<FireMappedField>& fields, const std::vector<double>& mass_kg,
                                CeceExportState& export_state) {
    const auto& metadata = identity.Metadata();
    if (!metadata.grid_definition) throw std::invalid_argument("Fire output identity has no grid definition");
    const auto& grid = metadata.grid_definition->Definition();
    const auto cells = metadata.grid_definition->CellCount();
    const auto duration_seconds = identity.DurationSeconds();
    if (duration_seconds <= 0 || grid.area_m2.size() != cells) throw std::invalid_argument("Fire output grid/time dimensions are invalid");
    if (fields.empty() || cells > std::numeric_limits<std::size_t>::max() / fields.size() || mass_kg.size() != fields.size() * cells) {
        throw std::invalid_argument("Fire output mass dimensions do not match fields and grid");
    }
    for (std::size_t cell = 0; cell < cells; ++cell) {
        if (!std::isfinite(grid.area_m2[cell]) || grid.area_m2[cell] <= 0) {
            throw std::invalid_argument("Fire output cell area must be finite and positive");
        }
    }
    for (const auto mass : mass_kg) {
        if (!std::isfinite(mass) || mass < 0) throw std::invalid_argument("Fire output mass must be finite and nonnegative");
    }

    std::vector<std::pair<std::string, std::unordered_map<std::string, DualView3D>::iterator>> outputs;
    std::set<std::string> output_names;
    for (std::size_t field = 0; field < fields.size(); ++field) {
        if (fields[field].unit != "kg") throw std::invalid_argument("FireScheme currently exports only mass-based target fields in kg");
        const auto name = fields[field].target_species.starts_with("FIRE_") ? fields[field].target_species : "FIRE_" + fields[field].target_species;
        const auto mapped_name = MapOutput(name);
        if (!output_names.insert(mapped_name).second) throw std::invalid_argument("Fire target fields map to duplicate output '" + mapped_name + "'");
        const auto output = export_state.fields.find(mapped_name);
        if (output == export_state.fields.end()) throw std::runtime_error("Fire export state is missing required field '" + mapped_name + "'");
        const auto ny_local = export_state.ny_local >= 0 ? static_cast<std::size_t>(export_state.ny_local) : output->second.extent(1);
        if (output->second.extent(0) != grid.nx || output->second.extent(1) != ny_local || output->second.extent(2) < 1) {
            throw std::invalid_argument("Fire export field '" + mapped_name + "' dimensions do not match the surface fire grid");
        }
        if (export_state.j0 < 0 || static_cast<std::size_t>(export_state.j0) + ny_local > grid.ny) {
            throw std::invalid_argument("Fire export band geometry exceeds the global fire grid");
        }
        outputs.emplace_back(mapped_name, output);
    }

    for (std::size_t field = 0; field < fields.size(); ++field) {
        auto& output = outputs[field].second->second;
        output.sync_host();
        auto host = output.view_host();
        for (std::size_t cell = 0; cell < cells; ++cell) {
            const auto mass = mass_kg[field * cells + cell];
            const auto area = grid.area_m2[cell];
            const auto i = cell % grid.nx;
            const auto j = cell / grid.nx;
            if (j < static_cast<std::size_t>(export_state.j0) ||
                j >= static_cast<std::size_t>(export_state.j0) + host.extent(1)) {
                continue;
            }
            const auto j_local = j - static_cast<std::size_t>(export_state.j0);
            host(i, j_local, 0) = mass / (area * static_cast<double>(duration_seconds));
            for (std::size_t k = 1; k < host.extent(2); ++k) host(i, j_local, k) = 0.0;
        }
        output.modify_host();
        output.sync_device();
    }
}

void FireScheme::Run(CeceImportState& import_state, CeceExportState& export_state) {
    (void)import_state;
    if (staged_bulk_view_) {
        if (!profile_) throw std::logic_error("Fire scheme has no initialized target profile");
        const auto mapped = MapFireBulkInventory(*staged_bulk_view_, profile_.value(), requested_species_);
        const auto cells = mapped.source_identity.Metadata().grid_definition->CellCount();
        const auto component_count = mapped.component_ids.size();
        std::vector<double> mass_kg(mapped.fields.size() * cells, 0);
        for (std::size_t component = 0; component < component_count; ++component) {
            for (std::size_t field = 0; field < mapped.fields.size(); ++field) {
                for (std::size_t cell = 0; cell < cells; ++cell) {
                    mass_kg[field * cells + cell] += mapped.values[(component * mapped.fields.size() + field) * cells + cell];
                }
            }
        }
        auto fields = mapped.fields;
        for (const auto species : native_diagnostic_species_) {
            const auto& diagnostics = staged_bulk_view_->Data().native_diagnostic_species;
            if (std::find(diagnostics.begin(), diagnostics.end(), species) == diagnostics.end()) {
                throw std::invalid_argument("Fire inventory lacks requested native diagnostic '" + std::string(FireSpeciesName(species)) + "'");
            }
            fields.push_back({"FIRE_NATIVE_" + std::string(FireSpeciesName(species)), "kg"});
            for (std::size_t cell = 0; cell < cells; ++cell) {
                mass_kg.push_back(staged_bulk_view_->BulkMassKg(species, cell));
            }
        }
        ExportMassFlux(mapped.source_identity, fields, mass_kg, export_state);
        staged_bulk_view_ = nullptr;
        staged_bulk_.reset();
        return;
    }
    if (staged_target_specific_view_) {
        ExportMassFlux(staged_target_specific_view_->source_identity, staged_target_specific_view_->fields, staged_target_specific_view_->mass_kg,
                       export_state);
        staged_target_specific_view_ = nullptr;
        staged_target_specific_.reset();
        return;
    }
    throw std::runtime_error("Fire scheme has no staged interval inventory; a clocked runtime step is required");
}

FireMappedInventory MapFireBulkInventory(const FireBulkInventory& inventory, const FireTargetProfile& profile,
                                         const std::vector<FireBulkSpecies>& required_species) {
    if (profile.production_eligible) {
        throw std::invalid_argument("Fire mapper cannot consume production-eligible profiles without registry certification");
    }
    if (required_species.empty()) throw std::invalid_argument("Fire mapping requires an explicit nonempty source species set");
    std::set<FireBulkSpecies> required;
    for (const auto species : required_species) {
        if (!required.insert(species).second) throw std::invalid_argument("Fire mapping source species requests must be unique");
        if (std::find(inventory.Data().native_diagnostic_species.begin(), inventory.Data().native_diagnostic_species.end(), species) !=
            inventory.Data().native_diagnostic_species.end()) {
            throw std::invalid_argument("Fire native diagnostics cannot be used as mapped chemistry inputs");
        }
        if (std::find(inventory.Data().species.begin(), inventory.Data().species.end(), species) == inventory.Data().species.end()) {
            throw std::invalid_argument("Fire mapping input lacks requested bulk species '" + std::string(FireSpeciesName(species)) + "'");
        }
        const auto disposition = profile.dispositions.find(species);
        if (disposition == profile.dispositions.end() || disposition->second.kind != FireSourceDispositionKind::Mapped) {
            throw std::invalid_argument("Fire target profile does not map requested species '" + std::string(FireSpeciesName(species)) + "'");
        }
    }
    if (required.contains(FireBulkSpecies::NOX) && (!inventory.Data().nox_reference_basis || !profile.nox_partition ||
                                                    *inventory.Data().nox_reference_basis != profile.nox_partition->reference_basis)) {
        throw std::invalid_argument("Fire NOX input reference mass does not match the target profile partition");
    }

    if (profile.mapping_factor_semantics == FireMappingFactorSemantics::Partition) {
        for (const auto species : required) {
            if (species == FireBulkSpecies::NOX && profile.nox_partition &&
                profile.nox_partition->partition_basis == FireNoxPartitionBasis::MolarEquivalent) {
                continue;
            }
            std::map<std::string, double> factor_totals;
            for (const auto& mapping : profile.mappings) {
                if (mapping.source_species == species) {
                    const std::string composition_key =
                        mapping.composition_profile ? mapping.composition_profile->id : "__invariant__";
                    factor_totals[composition_key] += mapping.factor;
                }
            }
            for (const auto& [composition, total] : factor_totals) {
                (void)composition;
                if (!std::isfinite(total) ||
                    std::abs(total - 1) >
                        profile.budget_tolerances.absolute + profile.budget_tolerances.relative * 1.0) {
                    throw std::runtime_error("Fire partition factor fails budget tolerance for '" +
                                             std::string(FireSpeciesName(species)) + "'");
                }
            }
        }
    }

    for (const auto species : required) {
        const bool composition_specific = std::any_of(profile.mappings.begin(), profile.mappings.end(), [&](const auto& mapping) {
            return mapping.source_species == species && mapping.composition_profile.has_value();
        });
        if (!composition_specific) continue;
        for (const auto& component_id : inventory.Data().component_ids) {
            const auto component_profile = inventory.Data().component_profiles.find(component_id);
            if (component_profile == inventory.Data().component_profiles.end()) {
                throw std::invalid_argument("Fire target profile requires composition identity for source species '" +
                                            std::string(FireSpeciesName(species)) + "' but component '" + component_id +
                                            "' has no biome/composition profile");
            }
            const auto& composition = component_profile->second.composition;
            const bool found = std::any_of(profile.mappings.begin(), profile.mappings.end(), [&](const auto& mapping) {
                return mapping.source_species == species && mapping.composition_profile == composition;
            });
            if (!found) {
                throw std::invalid_argument("Fire target profile has no composition-specific mapping for source species '" +
                                            std::string(FireSpeciesName(species)) + "' and component '" + component_id + "'");
            }
        }
    }

    std::map<std::string, std::string> target_units;
    for (const auto& mapping : profile.mappings) {
        if (!required.contains(mapping.source_species)) continue;
        const auto [found, inserted] = target_units.emplace(mapping.target_species, mapping.output_unit);
        if (!inserted && found->second != mapping.output_unit) {
            throw std::invalid_argument("Fire target species '" + mapping.target_species + "' is mapped in incompatible units");
        }
    }
    FireMappedInventory result{inventory.Data().identity,
                               profile.identity,
                               inventory.Data().component_ids,
                               inventory.Data().component_profiles,
                               {},
                               {},
                               {},
                               inventory.Data().unprofiled_component_ids};
    for (const auto& target : profile.mechanism_species) {
        const auto found = target_units.find(target.name);
        if (found != target_units.end()) result.fields.push_back({target.name, found->second});
    }
    if (result.fields.empty()) throw std::invalid_argument("Fire target profile produces no requested target fields");
    const auto cells = inventory.Data().identity.Metadata().grid_definition->CellCount();
    const auto component_count = result.component_ids.size();
    if (result.fields.size() > std::numeric_limits<std::size_t>::max() / component_count ||
        result.fields.size() * component_count > std::numeric_limits<std::size_t>::max() / cells) {
        throw std::invalid_argument("Fire mapped output dimensions overflow");
    }
    result.values.assign(component_count * result.fields.size() * cells, 0);
    std::map<std::string, std::size_t> target_indexes;
    for (std::size_t index = 0; index < result.fields.size(); ++index) target_indexes.emplace(result.fields[index].target_species, index);
    std::map<std::pair<std::string, std::string>, double> budgets;
    const auto& conversions = profile.conversion_factors;
    for (std::size_t component = 0; component < component_count; ++component) {
        std::map<FireBulkSpecies, double> partition_output;
        for (const auto& mapping : profile.mappings) {
            if (!required.contains(mapping.source_species)) continue;
            if (mapping.composition_profile) {
                const auto component_profile = inventory.Data().component_profiles.find(result.component_ids[component]);
                if (component_profile == inventory.Data().component_profiles.end()) continue;
                if (*mapping.composition_profile != component_profile->second.composition) continue;
            }
            const auto target_index = target_indexes.at(mapping.target_species);
            for (std::size_t cell = 0; cell < cells; ++cell) {
                double source_mass = inventory.ComponentMassKg(component, mapping.source_species, cell);
                if (mapping.source_species == FireBulkSpecies::OC &&
                    profile.oc_om_policy.kind == FireOcOmPolicyKind::ConvertWithFactor) {
                    source_mass *= profile.oc_om_policy.om_per_oc;
                }
                double quantity = 0;
                switch (mapping.basis) {
                    case FireMappingBasis::Mass:
                        quantity = source_mass * mapping.factor;
                        break;
                    case FireMappingBasis::Molar:
                        quantity = source_mass / conversions.source_molecular_weights_g_mol.at(mapping.source_species) * mapping.factor;
                        break;
                    case FireMappingBasis::CarbonMolar:
                        quantity = source_mass / conversions.source_molecular_weights_g_mol.at(mapping.source_species) *
                                   conversions.source_carbon_numbers.at(mapping.source_species) * mapping.factor;
                        break;
                    case FireMappingBasis::Number:
                        quantity = source_mass * conversions.aerosol_factors.at(mapping.target_species) * mapping.factor;
                        break;
                }
                if (!std::isfinite(quantity) || quantity < 0) {
                    throw std::runtime_error("Fire mapping generated nonfinite or negative target quantity");
                }
                result.values[(component * result.fields.size() + target_index) * cells + cell] += quantity;
                budgets[{mapping.target_species, mapping.output_unit}] += quantity;
                if (profile.mapping_factor_semantics == FireMappingFactorSemantics::Partition) {
                    double equivalent_output = quantity;
                    if (mapping.basis == FireMappingBasis::Mass && mapping.source_species == FireBulkSpecies::NOX &&
                        profile.nox_partition && profile.nox_partition->partition_basis == FireNoxPartitionBasis::MolarEquivalent) {
                        equivalent_output *= conversions.source_molecular_weights_g_mol.at(FireBulkSpecies::NOX) /
                                             conversions.target_molecular_weights_g_mol.at(mapping.target_species);
                    }
                    if (mapping.basis == FireMappingBasis::Mass) partition_output[mapping.source_species] += equivalent_output;
                }
            }
        }
        for (const auto& [species, output] : partition_output) {
            double input = 0;
            for (std::size_t cell = 0; cell < cells; ++cell) input += inventory.ComponentMassKg(component, species, cell);
            if (species == FireBulkSpecies::OC && profile.oc_om_policy.kind == FireOcOmPolicyKind::ConvertWithFactor) {
                input *= profile.oc_om_policy.om_per_oc;
            }
            if (!std::isfinite(input) || !std::isfinite(output) ||
                std::abs(output - input) > profile.budget_tolerances.absolute + profile.budget_tolerances.relative * std::abs(input)) {
                throw std::runtime_error("Fire partition fails budget tolerance for '" + std::string(FireSpeciesName(species)) + "'");
            }
        }
    }
    for (const auto& field : result.fields) result.budgets.push_back({field.target_species, field.unit, budgets[{field.target_species, field.unit}]});
    return result;
}

FireTargetSpecificInventory FireProductEmissionsInterval::ToTargetSpecificInventory(std::string_view target_id,
                                                                                    std::string_view target_version) const {
    const auto& data = Data();
    if (data.chemistry_state != FireProductChemistryState::TargetSpecific || !data.target_identity) {
        throw std::invalid_argument("Bulk fire products cannot be converted to a target-specific inventory");
    }
    if (data.target_identity->id != target_id || data.target_identity->version != target_version) {
        throw std::invalid_argument("Fire product target identity does not match the requested target id/version");
    }
    std::vector<FireMappedField> fields;
    fields.reserve(data.target_fields.size());
    for (const auto& field : data.target_fields) fields.push_back({field.target_species, field.unit});
    return {data.product_identity.common_identity, data.target_identity->id, data.target_identity->version, std::move(fields), data.target_mass_kg};
}

}  // namespace cece
