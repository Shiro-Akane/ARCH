/**
 * @file TabularEOSRegression.cpp
 * @brief Exercise tabular EOS loading with manufactured ideal-gas data.
 *
 * Generate small 3D/4D tables, check thermodynamic queries and inversions, and
 * verify table identity and species-cache handling through the public owners.
 */
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <highfive/H5File.hpp>
#include "core/files/FileFingerprint.h"
#include "core/config/RuntimeParams.h"
#include "physics/eos/sources/TabularLoaderUtils.h"
#include "physics/eos/tabular/Tabular3DEOS.h"
#include "physics/eos/tabular/Tabular4DEOS.h"
#include "physics/eos/eosdispatch.h"
#include "physics/species/Species.h"

namespace {
constexpr double R = 1.0e8;
constexpr double gamma_gas = 5.0/3.0;
constexpr double cv_gas = R/(gamma_gas-1.0);

// Keep the established dispatch callback types, also consumed by CUDA host
// factories. This compile-time check needs no GPU headers or GPU compilation.
int host_policy_type(const IdealGas&) { return 0; }
int host_policy_type(const HelmEos&) { return 1; }
int host_policy_type(const Tabular3DEOSHostView&) { return 2; }
int host_policy_type(const Tabular4DEOSHostView&) { return 3; }

double helmholtz(double rho, double temperature) {
    return R*temperature*std::log(rho) -
           cv_gas*temperature*std::log(temperature);
}
template <typename T>
void scalar(HighFive::File& file, const std::string& name, const T& value) {
    file.createDataSet(name, value);
}
void field(HighFive::File& file, const std::string& name,
           const std::vector<std::size_t>& shape,
           const std::vector<double>& values) {
    auto dataset=file.createDataSet<double>(name, HighFive::DataSpace(shape));
    dataset.write_raw(values.data());
}
std::vector<double> values(int nr, int nt, int nc, double r0, double dr,
                           double t0, double dt) {
    std::vector<double> out(static_cast<std::size_t>(nr)*nt*nc);
    for (int i=0; i<nr; ++i) for (int j=0; j<nt; ++j) for (int c=0; c<nc; ++c)
        out[(static_cast<std::size_t>(i)*nt+j)*nc+c] =
            helmholtz(std::pow(10.0,r0+i*dr), std::pow(10.0,t0+j*dt));
    return out;
}
void common(HighFive::File& file, int rank, int nr, int nt,
            double r0, double r1, double t0, double t1) {
    scalar(file,"arch_eos_version",2); scalar(file,"eos_components",std::string("total"));
    scalar(file,"nuclear_equilibrium",0); scalar(file,"table_rank",rank);
    scalar(file,"thermodynamic_model",std::string("free_energy"));
    scalar(file,"n_rho",nr); scalar(file,"n_T",nt);
    scalar(file,"log_rho_min",r0); scalar(file,"log_rho_max",r1);
    scalar(file,"log_T_min",t0); scalar(file,"log_T_max",t1);
}
void write3(const std::filesystem::path& path,
            const std::string& composition_axis="Ye") {
    constexpr int nr=161, nt=161, nx=3; constexpr double r0=0,r1=2,t0=6,t1=8;
    HighFive::File file(path.string(),HighFive::File::Overwrite);
    common(file,3,nr,nt,r0,r1,t0,t1);
    scalar(file,"composition_axis",composition_axis);
    scalar(file,"n_X",nx); scalar(file,"X_min",composition_axis=="Ye"?0.4:0.0);
    scalar(file,"X_max",composition_axis=="Ye"?0.6:1.0);
    field(file,"free_energy",{nr,nt,nx},
          values(nr,nt,nx,r0,(r1-r0)/(nr-1),t0,(t1-t0)/(nt-1)));
}
void write4(const std::filesystem::path& path) {
    constexpr int nr=161, nt=161, na=2, nz=2; constexpr double r0=0,r1=2,t0=6,t1=8;
    HighFive::File file(path.string(),HighFive::File::Overwrite);
    common(file,4,nr,nt,r0,r1,t0,t1);
    scalar(file,"n_A",na); scalar(file,"n_Z",nz);
    scalar(file,"A_min",1.0); scalar(file,"A_max",3.0);
    scalar(file,"Z_min",0.5); scalar(file,"Z_max",1.5);
    field(file,"free_energy",{nr,nt,na,nz},
          values(nr,nt,na*nz,r0,(r1-r0)/(nr-1),t0,(t1-t0)/(nt-1)));
}
void write_direct3(const std::filesystem::path& path) {
    HighFive::File file(path.string(),HighFive::File::Overwrite);
    scalar(file,"arch_eos_version",2); scalar(file,"table_rank",3);
    scalar(file,"thermodynamic_model",std::string("direct"));
    scalar(file,"eos_components",std::string("total")); scalar(file,"nuclear_equilibrium",0);
}
double rel(double actual,double expected) {
    return std::abs(actual-expected)/std::max(std::abs(expected),1.0e-300);
}
template <typename View>
double analyze(const View& eos,const double* x) {
    double worst=0.0;
    auto check=[&](double lr,double lt) {
        double rho=std::pow(10.0,lr), T=std::pow(10.0,lt);
        double p=rho*R*T, e=cv_gas*T, cs=std::sqrt(gamma_gas*p/rho);
        const double inversion_energy = (lt==6.0 || lt==8.0)
            ? eos.get_eint_from_T(rho,T,x) : e;
        worst=std::max({worst,
            rel(eos.get_pressure_from_rho_T(rho,T,x),p),
            rel(eos.get_eint_from_T(rho,T,x),e),
            rel(eos.get_cv(rho,T,x),cv_gas),
            rel(eos.get_sound_speed_from_rho_T(rho,T,x),cs),
            rel(eos.get_dp_drho_e(rho,inversion_energy,x),R*T),
            rel(eos.get_dp_de_rho(rho,inversion_energy,x),rho*(gamma_gas-1.0)),
            rel(eos.get_temperature(rho,inversion_energy,x),T)});
    };
    for (int s=0;s<100;++s)
        check(0.12+1.75*(s+0.37)/100.0,
              6.12+1.75*((37*s)%100+0.23)/100.0);
    for (int ir=0;ir<2;++ir)
        for (int it=0;it<2;++it) check(2.0*ir,6.0+2.0*it);
    return worst;
}
}
int main(int argc,char** argv) {
    if(argc!=2) throw std::runtime_error("expected output directory");
    std::filesystem::path dir=argv[1]; std::filesystem::create_directories(dir);
    auto p3=dir/"ideal_gas_3d.h5", p4=dir/"ideal_gas_4d.h5";
    auto pd=dir/"ideal_gas_direct_field_3d.h5";
    auto pcache=dir/"species_cache_3d.h5";
    write3(p3); write4(p4); write_direct3(pd);
    write3(pcache,"species:test");
    if(inspect_eos_table_rank(p3.string())!=3 ||
       inspect_eos_table_rank(p4.string())!=4)
        throw std::runtime_error("automatic rank detection failed");
    SpeciesManager species; species.add_species("test",2.0,1.0,gamma_gas,cv_gas);
    const double x[1]{1.0};
    bool rejected = false;
    try { Tabular3DEOS obsolete(pd.string(),&species); }
    catch (const std::runtime_error&) { rejected = true; }
    if (!rejected) throw std::runtime_error("retired normalized-direct representation accepted");
    Tabular3DEOS eos3(p3.string(),&species);
    Tabular4DEOS eos4(p4.string(),&species);
    double e3=analyze(eos3.get_view(),x), e4=analyze(eos4.get_view(),x);
    std::cout<<"ideal-gas free-energy table max relative error: 3D="<<e3
             <<", 4D="<<e4<<std::endl;
    if(e3>1.0e-3 || e4>1.0e-3)
        throw std::runtime_error("tabular EOS error exceeds its regression tolerance");

    SimConfig ideal_config;
    ideal_config.physics.eos_type="ideal";
    ideal_config.physics.eos_table_path=(dir/"does-not-exist").string();
    bool one_argument_callback=false;
    EOSDispatcher::dispatch_eos(
        ideal_config, species,
        [&](auto&& eos) { one_argument_callback=host_policy_type(eos)==0; });
    if(!one_argument_callback)
        throw std::runtime_error("one-argument EOS callback was not invoked");

    SimConfig dispatch_config;
    dispatch_config.physics.eos_type="tabular";
    dispatch_config.numerics.solver_name="HLLC";
    dispatch_config.physics.eos_table_path=pcache.string();
    std::string first_digest;
    EOSDispatcher::dispatch_eos(
        arch::dispatch::EosId::Tabular3D, dispatch_config, species,
        [&](auto&&, std::string_view digest) {
            first_digest=std::string(digest);
        });
    if(first_digest!=tabular_source_fingerprint(pcache.string()))
        throw std::runtime_error("dispatcher did not report the loaded table digest");

    {
        InspectionEosCache cache;
        EOSDispatcher::CacheScope session(cache);
        const auto sample = [&](SpeciesManager& live, const double* fractions) {
            EOSDispatcher::InspectionScope request;
            double value=-1;
            EOSDispatcher::dispatch_eos(arch::dispatch::EosId::Tabular3D, dispatch_config, live,
                [&](auto&& eos) {
                    if (eos.get_species_manager()!=&live)
                        throw std::runtime_error("session view retained a previous request species owner");
                    if constexpr (requires { eos.get_target_X(fractions); }) value=eos.get_target_X(fractions);
                });
            request.validate();
            return value;
        };
        {
            SpeciesManager first=species;
            if(sample(first,x)!=1) throw std::runtime_error("cold session table returned wrong composition");
        } // Destroy the original request owner before the next request.
        SpeciesManager next=species;
        if(sample(next,x)!=1 || cache.loads!=1 || cache.hits!=1)
            throw std::runtime_error("identical ordered species did not reuse the session table");
        next.species_list.insert(next.species_list.begin(),GasProperty{"other",4,2,gamma_gas,cv_gas});
        const double fractions[]{.2,.8};
        if(sample(next,fractions)!=.8 || cache.loads!=2)
            throw std::runtime_error("session species reorder retained a stale target index");
        next.species_list[1].name="missing";
        bool rejected=false;
        try { sample(next,fractions); } catch(const std::exception&) { rejected=true; }
        if(!rejected || cache.resident()) throw std::runtime_error("failed session reload retained stale data");
        next=species;
        sample(next,x);
        const auto loaded=cache.loads;
        { HighFive::File file(pcache.string(),HighFive::File::ReadWrite); scalar(file,"session_generation",1); }
        sample(next,x);
        if(cache.loads!=loaded+1) throw std::runtime_error("session table content change did not reload");
        write4(pcache);
        { EOSDispatcher::InspectionScope request;
          EOSDispatcher::dispatch_eos(dispatch_config,next,
            [&](auto&& eos) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(eos)>,Tabular4DEOSHostView>) {
                    if(analyze(eos,x)>1e-3) throw std::runtime_error("session 4D table changed numerical values");
                } else {
                    throw std::runtime_error("replacement at the same path did not resolve to 4D");
                }
            });
          request.validate(); }
        if(cache.loads!=loaded+2) throw std::runtime_error("session 3D to 4D transition did not replace table");
        cache.clear();
        if(cache.resident()) throw std::runtime_error("session resource reset failed");
        write3(pcache,"species:test");
        first_digest=tabular_source_fingerprint(pcache.string());
    }
    if(EOSDispatcher::inspection_cache) throw std::runtime_error("session cache leaked into normal dispatch");

    {
        EOSDispatcher::InspectionScope inspection;
        std::string request_digest;
        for (int i=0; i<4; ++i)
            EOSDispatcher::dispatch_eos(
                arch::dispatch::EosId::Tabular3D, dispatch_config, species,
                [&](auto&&, std::string_view digest) { request_digest=std::string(digest); });
        inspection.validate();
        if(request_digest!=first_digest)
            throw std::runtime_error("inspection changed the loaded EOS identity");
        {
            HighFive::File file(pcache.string(),HighFive::File::ReadWrite);
            scalar(file,"inspection_generation",1);
        }
        EOSDispatcher::dispatch_eos(
            arch::dispatch::EosId::Tabular3D, dispatch_config, species,
            [&](auto&&, std::string_view digest) {
                if(digest!=request_digest) throw std::runtime_error("inspection mixed source generations");
            });
        bool changed=false;
        try { inspection.validate(); } catch(const std::runtime_error&) { changed=true; }
        if(!changed) throw std::runtime_error("inspection accepted an EOS source changed during the request");
    }
    if(EOSDispatcher::inspection_sources)
        throw std::runtime_error("inspection scope leaked into ordinary dispatch");

    {
        HighFive::File file(pcache.string(),HighFive::File::ReadWrite);
        scalar(file,"cache_generation",1);
    }
    std::string reloaded_digest;
    EOSDispatcher::dispatch_eos(
        arch::dispatch::EosId::Tabular3D, dispatch_config, species,
        [&](auto&&, std::string_view digest) {
            reloaded_digest=std::string(digest);
        });
    if(reloaded_digest==first_digest
       || reloaded_digest!=tabular_source_fingerprint(pcache.string()))
        throw std::runtime_error("changed table content did not invalidate the EOS cache");

    // The cached Host view and the 3D target-species id both depend on the
    // ordered registry values, not merely on the SpeciesManager object's
    // address.  Insert into the same object to exercise reallocation, order,
    // size, and target-id changes together.
    species.species_list.insert(
        species.species_list.begin(),
        GasProperty{"other",4.0,2.0,gamma_gas,cv_gas});
    const double reordered_x[2]{0.2,0.8};
    double target_x=-1.0;
    EOSDispatcher::dispatch_eos(
        arch::dispatch::EosId::Tabular3D, dispatch_config, species,
        [&](auto&& eos, std::string_view) {
            if constexpr (requires { eos.get_target_X(reordered_x); })
                target_x=eos.get_target_X(reordered_x);
        });
    if(target_x!=reordered_x[1])
        throw std::runtime_error(
            "same-object species reorder reused a stale tabular target id");

    // This edit keeps the vector size and allocation unchanged.  A stale
    // pointer-only cache would silently retain the former target id, whereas
    // reloading must reject the now-unregistered axis species.
    species.species_list[1].name="renamed";
    bool in_place_change_rejected=false;
    try {
        EOSDispatcher::dispatch_eos(
            arch::dispatch::EosId::Tabular3D, dispatch_config, species,
            [&](auto&&) {});
    } catch(const std::exception&) {
        in_place_change_rejected=true;
    }
    if(!in_place_change_rejected)
        throw std::runtime_error(
            "same-object species value change reused the stale EOS cache");
    species.species_list[1].name="test";

    {
        std::ofstream damaged(pcache,std::ios::binary|std::ios::trunc);
        damaged<<"not an HDF5 EOS table";
    }
    bool corrupt_rejected=false;
    try {
        EOSDispatcher::dispatch_eos(
            arch::dispatch::EosId::Tabular3D, dispatch_config, species,
            [&](auto&&) {});
    } catch(const std::exception&) {
        corrupt_rejected=true;
    }
    if(!corrupt_rejected)
        throw std::runtime_error("changed invalid table reused the stale EOS cache");

    // Stack-local SpeciesManager lifetime + value-copied SpeciesManager reuse:
    // Simulates SetupChecked copying SpeciesManager by value into PreparedConfiguration
    // after the setup stack frame unwinds. Must hit the scoped cache (loads == 1)
    // and never dereference the destroyed stack SpeciesManager.
    write3(pcache, "species:test");
    {
        InspectionEosCache runtime_cache;
        EOSDispatcher::CacheScope runtime_scope(runtime_cache);
        std::optional<SpeciesManager> prepared_copy;
        double setup_pressure = 0.0;
        {
            SpeciesManager setup_local;
            setup_local.add_species("test", 2.0, 1.0, gamma_gas, cv_gas);
            EOSDispatcher::dispatch_eos(
                arch::dispatch::EosId::Tabular3D, dispatch_config, setup_local,
                [&](auto&& eos) {
                    if (eos.get_species_manager() != &setup_local)
                        throw std::runtime_error("dispatch view did not bind setup_local");
                    setup_pressure = eos.get_pressure_from_rho_T(10.0, 1.0e7, x);
                });
            prepared_copy.emplace(setup_local);
        }
        // Pollute stack space after setup_local destruction, then dispatch with
        // the value-copied registry at a different address.
        volatile double stack_scrub[32]{};
        for (int k = 0; k < 32; ++k) stack_scrub[k] = -999.0 * (k + 1);
        (void)stack_scrub;
        double runtime_pressure = 0.0;
        EOSDispatcher::dispatch_eos(
            arch::dispatch::EosId::Tabular3D, dispatch_config, *prepared_copy,
            [&](auto&& eos) {
                if (eos.get_species_manager() != &*prepared_copy)
                    throw std::runtime_error("dispatch view retained destroyed setup_local pointer");
                runtime_pressure = eos.get_pressure_from_rho_T(10.0, 1.0e7, x);
            });
        if (runtime_cache.loads != 1 || runtime_cache.hits != 1
            || runtime_pressure != setup_pressure) {
            throw std::runtime_error(
                "value-copied SpeciesManager failed to reuse scoped EOS cache safely");
        }
    }

    // Multithreaded concurrent dispatch_eos across independent stack SpeciesManagers:
    // zero shared static cache races across Tabular3D, Tabular4D, and IdealGas.
    {
        SimConfig cfg3 = dispatch_config;
        cfg3.physics.eos_table_path = p3.string();
        SimConfig cfg4 = dispatch_config;
        cfg4.physics.eos_table_path = p4.string();
        std::vector<std::exception_ptr> thread_errors(4);
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t] {
                try {
                    for (int iter = 0; iter < 6; ++iter) {
                        SpeciesManager local_species;
                        local_species.add_species("test", 2.0, 1.0, gamma_gas, cv_gas);
                        const double local_x[1]{1.0};
                        EOSDispatcher::ConditionalCacheScope thread_cache;
                        if ((t + iter) % 3 == 0) {
                            EOSDispatcher::dispatch_eos(
                                arch::dispatch::EosId::Tabular3D, cfg3, local_species,
                                [&](auto&& eos) {
                                    const double p = eos.get_pressure_from_rho_T(10.0, 1.0e7, local_x);
                                    if (rel(p, 10.0 * R * 1.0e7) > 1.0e-3)
                                        throw std::runtime_error("concurrent Tabular3D mismatch");
                                });
                        } else if ((t + iter) % 3 == 1) {
                            EOSDispatcher::dispatch_eos(
                                arch::dispatch::EosId::Tabular4D, cfg4, local_species,
                                [&](auto&& eos) {
                                    const double p = eos.get_pressure_from_rho_T(10.0, 1.0e7, local_x);
                                    if (rel(p, 10.0 * R * 1.0e7) > 1.0e-3)
                                        throw std::runtime_error("concurrent Tabular4D mismatch");
                                });
                        } else {
                            EOSDispatcher::dispatch_eos(
                                ideal_config, local_species,
                                [&](auto&& eos) {
                                    const double p = eos.get_pressure_from_rho_T(10.0, 1.0e7, local_x);
                                    if (rel(p, 10.0 * R * 1.0e7) > 1.0e-12)
                                        throw std::runtime_error("concurrent IdealGas mismatch");
                                });
                        }
                    }
                } catch (...) {
                    thread_errors[static_cast<std::size_t>(t)] = std::current_exception();
                }
            });
        }
        for (auto& worker : workers) worker.join();
        for (const auto& err : thread_errors) {
            if (err) std::rethrow_exception(err);
        }
    }

    // 64-bit table indexing and 4D dimension-product overflow guards (R4-17):
    {
        Tabular3DEOSHostView large3{};
        large3.n_rho = 2048;
        large3.n_T = 2048;
        large3.n_X = 1024;
        const std::size_t idx3 = large3.free_energy_index(1500, 500, 250);
        const std::size_t expected3 =
            1500ULL * 2048ULL * 1024ULL + 500ULL * 1024ULL + 250ULL;
        if (idx3 != expected3 || idx3 <= static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("Tabular3DEOS free_energy_index overflowed 32-bit arithmetic");

        Tabular4DEOSHostView large4{};
        large4.n_rho = 512;
        large4.n_T = 512;
        large4.n_A = 128;
        large4.n_Z = 128;
        const std::size_t idx4 = large4.free_energy_index(300, 200, 100, 50);
        const std::size_t expected4 =
            (300ULL * 512ULL + 200ULL) * (128ULL * 128ULL) + 100ULL * 128ULL + 50ULL;
        if (idx4 != expected4 || idx4 <= static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("Tabular4DEOS free_energy_index overflowed 32-bit arithmetic");

        bool composition_overflow_rejected = false;
        try {
            (void)tabular_eos::loader::checked_composition_product(65536, 65536);
        } catch (const std::runtime_error&) {
            composition_overflow_rejected = true;
        }
        if (!composition_overflow_rejected)
            throw std::runtime_error("checked_composition_product accepted int32 overflow");

        bool table_extent_overflow_rejected = false;
        try {
            (void)tabular_eos::loader::checked_table_element_count(
                {static_cast<std::size_t>(1) << 32, static_cast<std::size_t>(1) << 30},
                "free_energy");
        } catch (const std::runtime_error&) {
            table_extent_overflow_rejected = true;
        }
        if (!table_extent_overflow_rejected)
            throw std::runtime_error("checked_table_element_count accepted size_t overflow");
    }
}
