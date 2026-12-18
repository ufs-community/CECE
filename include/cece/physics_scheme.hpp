#ifndef CECE_PHYSICS_SCHEME_HPP
#define CECE_PHYSICS_SCHEME_HPP

/**
 * @file physics_scheme.hpp
 * @brief Defines the base classes for physics schemes in CECE.
 */

#include <Kokkos_Core.hpp>
#include <conf/value.hpp>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "cece/cece_diagnostics.hpp"
#include "cece/cece_state.hpp"

namespace cece {

class LocalTimeService;

using SchemeGridCoordinateView = Kokkos::View<const double**, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>;

/**
 * @brief Clock and grid-coordinate inputs for one scheduled physics invocation.
 */
struct SchemeRunContext {
    int dt_seconds = 0;                  ///< Seconds represented by this scheme invocation.
    int elapsed_seconds = 0;             ///< Seconds since the configured simulation start.
    int day_of_year = 0;                 ///< UTC day of year, 1-366.
    std::int64_t utc_epoch_seconds = 0;  ///< Current UTC instant in Unix seconds.
    const LocalTimeService* local_time = nullptr;
    SchemeGridCoordinateView latitude_degrees;
    SchemeGridCoordinateView longitude_degrees;
};

/**
 * @brief Abstract base class for all physics schemes in CECE.
 */
class PhysicsScheme {
   public:
    virtual ~PhysicsScheme() = default;

    /**
     * @brief Initializes the physics scheme with configuration options.
     * @param config Value node containing scheme-specific options.
     * @param diag_manager Pointer to the diagnostic manager for registering
     * variables. May be nullptr in unit/property tests or when diagnostic
     * registration is disabled.
     */
    virtual void Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) = 0;

    /// Declare intrinsic diagnostics using configuration only. The cap may
    /// query these before Kokkos or the simulation grid is initialized.
    virtual std::vector<DiagnosticDeclaration> DeclaredDiagnostics(const conf::Value& /*config*/) const {
        return {};
    }

    /// Bind diagnostics after initialization once the realized grid is known.
    virtual void BindDiagnostics(CeceDiagnosticManager* /*diag_manager*/) {}

    /**
     * @brief Finalizes the physics scheme.
     */
    virtual void Finalize() {}

    /**
     * @brief Executes the physics scheme.
     * @param import_state The input meteorology and base emissions.
     * @param export_state The output emissions to be updated.
     */
    virtual void Run(CeceImportState& import_state, CeceExportState& export_state) = 0;

    /**
     * @brief Executes the scheme with the current scheduler time context.
     * @details Existing schemes may keep implementing the context-free overload.
     */
    virtual void Run(CeceImportState& import_state, CeceExportState& export_state, const SchemeRunContext& context) {
        (void)context;
        Run(import_state, export_state);
    }
};

/**
 * @brief A scientist-friendly base class that provides common helper methods
 * and reduces boilerplate for implementing new physics schemes.
 *
 * This class handles common tasks like resolving fields from the state,
 * simplifying the transition to Kokkos-based compute kernels.
 */
class BasePhysicsScheme : public PhysicsScheme {
   public:
    void BindDiagnostics(CeceDiagnosticManager* diag_manager) override {
        diag_manager_ = diag_manager;
        ClearPhysicsCache();
        if (diag_manager_ == nullptr) {
            return;
        }
        for (const auto& declaration : pending_declarations_) {
            diag_manager_->RegisterDiagnostic(declaration.name, declaration.units, declaration.long_name);
        }
    }

    /**
     * @brief Default implementation of Initialize.
     * Can be overridden by subclasses if they need specific setup.
     */
    void Initialize(const conf::Value& config, CeceDiagnosticManager* diag_manager) override {
        diag_manager_ = diag_manager;
        ClearPhysicsCache();
        input_mapping_.clear();
        output_mapping_.clear();

        conf::Value input_map = config["input_mapping"];
        if (input_map.is_defined()) {
            for (const auto& key : input_map.keys()) {
                input_mapping_[key] = input_map[key].as_string();
            }
        }
        conf::Value output_map = config["output_mapping"];
        if (output_map.is_defined()) {
            for (const auto& key : output_map.keys()) {
                output_mapping_[key] = output_map[key].as_string();
            }
        }

        const auto configured = config["diagnostics"];
        if (configured.is_defined()) {
            for (std::size_t i = 0; i < configured.size(); ++i) {
                const auto name = configured[i].as_string();
                ResolveDiagnostic(name);
                registered_diagnostics_.push_back(name);
            }
        }
        for (const auto& declaration : DeclaredDiagnostics(config)) {
            ResolveDiagnostic(declaration.name, declaration.units, declaration.long_name);
        }
    }

   protected:
    /**
     * @brief Fails with the names of every required field that is unavailable.
     */
    static void RequireFields(const std::string& context, std::initializer_list<std::pair<std::string, bool>> fields) {
        std::string missing_fields;
        for (const auto& [name, available] : fields) {
            if (!available) {
                if (!missing_fields.empty()) {
                    missing_fields += ", ";
                }
                missing_fields += "'" + name + "'";
            }
        }

        if (!missing_fields.empty()) {
            throw std::runtime_error(context + " missing required field(s): " + missing_fields);
        }
    }

    /**
     * @brief Maps an internal input name to an external field name.
     */
    [[nodiscard]] std::string MapInput(const std::string& name) const {
        auto it = input_mapping_.find(name);
        return (it != input_mapping_.end()) ? it->second : name;
    }

    /**
     * @brief Maps an internal output name to an external field name.
     */
    [[nodiscard]] std::string MapOutput(const std::string& name) const {
        auto it = output_mapping_.find(name);
        return (it != output_mapping_.end()) ? it->second : name;
    }

    /**
     * @brief Helper to resolve an import field's device-side View.
     * @details Caches the View to avoid redundant map lookups.
     * @param name Name of the field.
     * @param state The import state.
     * @return A device-side Kokkos::View.
     */
    Kokkos::View<const double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> ResolveImport(const std::string& name, CeceImportState& state) {
        std::string resolved_name = MapInput(name);
        if (auto it = import_cache_.find(resolved_name); it != import_cache_.end()) {
            return it->second;
        }
        auto it = state.fields.find(resolved_name);
        if (it != state.fields.end()) {
            auto view = it->second.view_device();
            import_cache_[resolved_name] = view;
            return view;
        }
        return {};
    }

    /**
     * @brief Helper to resolve an export field's device-side View.
     * @details Caches the View to avoid redundant map lookups.
     * @param name Name of the field.
     * @param state The export state.
     * @return A device-side Kokkos::View.
     */
    Kokkos::View<double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> ResolveExport(const std::string& name, CeceExportState& state) {
        std::string resolved_name = MapOutput(name);
        if (auto it = export_cache_.find(resolved_name); it != export_cache_.end()) {
            return it->second;
        }
        auto it = state.fields.find(resolved_name);
        if (it != state.fields.end()) {
            auto view = it->second.view_device();
            export_cache_[resolved_name] = view;
            return view;
        }
        return {};
    }

    /**
     * @brief Helper to resolve a field from either import or export state.
     * @details Useful for schemes that depend on emissions computed by other
     * schemes. Checks import state first, then export state.
     * @param name Internal name of the field.
     * @param import_state The import state.
     * @param export_state The export state.
     * @return A device-side Kokkos::View (read-only).
     */
    Kokkos::View<const double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace> ResolveInput(const std::string& name,
                                                                                                  CeceImportState& import_state,
                                                                                                  CeceExportState& export_state) {
        std::string resolved_name = MapInput(name);

        // Try import state first
        if (auto it = import_cache_.find(resolved_name); it != import_cache_.end()) {
            return it->second;
        }
        auto it_imp = import_state.fields.find(resolved_name);
        if (it_imp != import_state.fields.end()) {
            auto view = it_imp->second.view_device();
            import_cache_[resolved_name] = view;
            return view;
        }

        // Then try export state (read-only access to previously computed fields)
        // We use import_cache_ for both to keep input resolution consistent
        auto it_exp = export_state.fields.find(resolved_name);
        if (it_exp != export_state.fields.end()) {
            auto view = it_exp->second.view_device();
            import_cache_[resolved_name] = view;
            return view;
        }

        return {};
    }

    /**
     * @brief Clears the cached field handles.
     * @details Call this if the underlying state pointers change.
     */
   public:
    void ClearPhysicsCache() {
        import_cache_.clear();
        export_cache_.clear();
    }

    /// @brief Diagnostics declared while no manager was bound (Phase 1).
    const std::vector<DiagnosticDeclaration>& PendingDeclarations() const {
        return pending_declarations_;
    }

   protected:
    /**
     * @brief Helper to resolve a diagnostic field.
     *
     * With a manager bound, delegates to RegisterDiagnostic (which returns the
     * shared field, or records a pending declaration until the grid is set).
     * Without a manager (Phase 1), records a pending declaration locally so the
     * name/metadata survive to Phase 2 binding and cap advertisement rather
     * than being silently dropped.
     */
    DualView3D ResolveDiagnostic(const std::string& name, const std::string& units = "", const std::string& long_name = "") {
        if (diag_manager_ == nullptr) {
            RecordPendingDeclaration(name, units, long_name);
            return {};
        }
        // Use RegisterDiagnostic which also acts as a getter if already registered
        return diag_manager_->RegisterDiagnostic(name, units, long_name);
    }

    /**
     * @brief Marks an export field as modified on the device.
     * @param name Name of the field.
     * @param state The export state.
     */
    void MarkModified(const std::string& name, CeceExportState& state) {
        std::string resolved_name = MapOutput(name);
        auto it = state.fields.find(resolved_name);
        if (it != state.fields.end()) {
            it->second.modify_device();
        }
    }

   private:
    // Records a diagnostic declaration locally (no manager bound yet), keeping
    // first-seen order and first-non-empty-wins metadata.
    void RecordPendingDeclaration(const std::string& name, const std::string& units, const std::string& long_name) {
        for (auto& decl : pending_declarations_) {
            if (decl.name == name) {
                if (decl.units.empty() && !units.empty()) {
                    decl.units = units;
                }
                if (decl.long_name.empty() && !long_name.empty()) {
                    decl.long_name = long_name;
                }
                return;
            }
        }
        pending_declarations_.push_back(DiagnosticDeclaration{name, units, long_name});
    }

    std::unordered_map<std::string, Kokkos::View<const double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>> import_cache_;
    std::unordered_map<std::string, Kokkos::View<double***, Kokkos::LayoutLeft, Kokkos::DefaultExecutionSpace>> export_cache_;

    std::unordered_map<std::string, std::string> input_mapping_;
    std::unordered_map<std::string, std::string> output_mapping_;

    CeceDiagnosticManager* diag_manager_ = nullptr;
    std::vector<std::string> registered_diagnostics_;
    std::vector<DiagnosticDeclaration> pending_declarations_;
};

}  // namespace cece

#endif  // CECE_PHYSICS_SCHEME_HPP
