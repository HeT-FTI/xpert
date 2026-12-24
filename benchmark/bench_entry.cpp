/**
 * xpert benchmark cases. The benchmark framework supplies timing and output.
 * Bare-metal builds run the rule cases by default. Define XPERT_BENCH_BAYES
 * to attempt the allocation-using Bayesian cases on a suitable target.
 */
#include "core/het_bench_core.h"

#include <cstddef>
#include <cstdint>
#include <new>

#include "xpert/examples/dishwasher.hpp"
#include "xpert/examples/dryer.hpp"
#include "xpert/examples/ev_charging.hpp"
#include "xpert/examples/hvac_mode.hpp"
#include "xpert/examples/irrigation.hpp"
#include "xpert/examples/maintenance.hpp"
#include "xpert/examples/refrigerator.hpp"
#include "xpert/examples/triage.hpp"
#include "xpert/examples/washing_machine/rule_pack.hpp"
#include "xpert/examples/water_heater.hpp"

#if defined(__linux__) || defined(XPERT_BENCH_BAYES)
#include <map>
#include <string>

#include "xpert/engine/bayes/infer.hpp"
#include "xpert/engine/bayes/model.hpp"
#include "xpert/engine/bayes/update.hpp"
#endif

using namespace xpert::examples::washing_machine;

namespace {

constexpr const char* kModuleName = "xpert";
// Raw storage, filled by bench_prepare_input(): WashRequest's non-zero member defaults would otherwise put both
// fixtures in .data, so each takes sizeof(WashRequest) of flash for a value that is overwritten before use.
alignas(WashRequest) unsigned char g_one_storage[sizeof(WashRequest)];
alignas(WashRequest) unsigned char g_eight_storage[sizeof(WashRequest)];
DerivedGarment g_derived[8]{};
volatile std::int32_t g_result = 0;

template <typename Pack> struct RuleCase {
    typename Pack::Input input{};
    const char* expected = nullptr;
};

using namespace xpert::examples;
RuleCase<dryer::DryerRulePack> g_dryer{};
RuleCase<dishwasher::DishwasherRulePack> g_dishwasher{};
RuleCase<refrigerator::RefrigeratorRulePack> g_refrigerator{};
RuleCase<hvac_mode::HvacRulePack> g_hvac{};
RuleCase<water_heater::WaterHeaterRulePack> g_water_heater{};
RuleCase<irrigation::IrrigationRulePack> g_irrigation{};
RuleCase<ev_charging::EvChargingRulePack> g_ev_charging{};
RuleCase<maintenance::MaintenanceRulePack> g_maintenance{};
RuleCase<triage::TriageRulePack> g_triage{};

template <typename Pack> void prepare_rule(RuleCase<Pack>& test, const char* expected) {
    test.input = Pack::input_case(0);
    test.expected = expected;
}

template <typename Pack> int bench_domain_rule(const void* context) {
    const auto& test = *static_cast<const RuleCase<Pack>*>(context);
    const auto result = Pack::evaluate(test.input);
    const auto label = Pack::output_label(result);
    g_result = static_cast<std::int32_t>(label.size());
    return label == test.expected;
}

WashRequest make_request(std::uint8_t item_count) {
    WashRequest request{};
    request.item_count = item_count;
    for (std::uint8_t i = 0; i < item_count; ++i) {
        auto& item = request.items[i];
        item.materials = kCotton;
        item.category = GarmentCategory::Top;
        item.dry_weight_g = 100.0F * static_cast<float>(i + 1U);
        item.soil_level = SoilLevel::Light;
        item.lint_giver = TriState::No;
        item.lint_taker = TriState::No;
        item.constructions = kOrdinary;
        item.bulk_or_fill = BulkOrFill::None;
        item.special_finish = 0;
        item.stain_type = kNoVisibleStain;
    }
    request.color_strategy = ColorStrategy::Mixed;
    return request;
}

#if defined(__linux__) || defined(XPERT_BENCH_BAYES)
using namespace xpert::bayes;

Model g_model{};
BayesFeedback g_feedback{};
std::map<std::string, AttrDist> g_upstream{};
std::map<std::string, std::int64_t> g_observed_indices{};
std::string g_model_bytes{};
bool g_bayes_ready = false;

struct BayesCase {
    const char* field0;
    const char* value0;
    const char* field1;
    const char* value1;
    const char* target;
    const char* initial;
    const char* preferred;
};

constexpr BayesCase kWashingBayes{"material", "cotton", nullptr, nullptr, "prewash", "off", "on"};
constexpr BayesCase kDryerBayes{"fabric", "wool", "load_size", "small", "temperature", "low", "high"};
constexpr BayesCase kDishwasherBayes{"ware", "steel", "soil", "heavy", "program", "glass40", "intensive70"};
constexpr BayesCase kRefrigeratorBayes{"food", "produce", "ambient", "cold", "level", "coldest", "normal"};
constexpr BayesCase kHvacBayes{"mode", "heat", "room_temp", "hot", "mode", "fan", "dry"};
constexpr BayesCase kWaterHeaterBayes{"use", "shower", "inlet", "cold", "heat_level", "safe49", "store60"};
constexpr BayesCase kIrrigationBayes{"soil", "dry", "weather", "clear", "plan", "skip", "long"};
constexpr BayesCase kEvChargingBayes{"soc", "high", "window", "overnight", "plan", "trickle", "defer"};
constexpr BayesCase kMaintenanceBayes{"condition", "nominal",   "criticality", "supporting",
                                      "action",    "immediate", "monitor"};
constexpr BayesCase kTriageBayes{"impact", "single", "blocking", "cosmetic", "priority", "immediate", "deferred"};

Json string_value(const char* value) {
    Json result;
    result.kind = Json::Kind::Str;
    result.as_str = value;
    return result;
}

void add_observation(Json& observed, const char* field, const char* value) {
    Json modality;
    modality.kind = Json::Kind::Object;
    modality.obj["value"] = string_value(value);
    modality.obj["available"].kind = Json::Kind::Int;
    modality.obj["available"].as_int = 1;
    observed.obj[field] = modality;
}

struct WashingBenchBayesPack {
    static Model make_uniform_model() {
        return xpert::pack::UniformModelBuilder("washing-benchmark-v1")
            .add_condition("material", "material", {"cotton"})
            .add_categorical("prewash", {"off", "on"})
            .finish();
    }
};

template <typename Pack> int bench_domain_bayes(const void* context) {
    const auto& test = *static_cast<const BayesCase*>(context);
    auto model = Pack::make_uniform_model();
    BayesFeedback feedback;
    feedback.observed.kind = Json::Kind::Object;
    add_observation(feedback.observed, test.field0, test.value0);
    if (test.field1 != nullptr) {
        add_observation(feedback.observed, test.field1, test.value1);
    }
    feedback.selections.kind = Json::Kind::Object;
    feedback.selections.obj[test.target] = string_value(test.preferred);

    const auto initial = infer(model, feedback.observed);
    if (!initial.has_value()) {
        return 0;
    }
    const auto& initial_values = initial.value().values;
    if (!initial_values.contains(test.target) || initial_values.at(test.target).get_string() != test.initial ||
        apply_feedback(model, feedback) != XPERT_OK) {
        return 0;
    }
    const auto learned = infer(model, feedback.observed);
    if (!learned.has_value()) {
        return 0;
    }
    const auto& learned_values = learned.value().values;
    return learned_values.contains(test.target) && learned_values.at(test.target).get_string() == test.preferred;
}

void prepare_bayes() {
    auto shared = parse_json(R"({"vocabularies":{"material":["cotton"]},"condition_binning":{"weight_kg":[0,100]}})");
    auto support = parse_json(R"({"categories":[0,1]})");
    auto schema = parse_json(R"([{"kind":"upstream","domain":"prewash","value_type":"categorical"}])");
    auto observed = parse_json(R"({"weight_kg":2,"material":{"value":"cotton","available":1}})");
    auto selections = parse_json(R"({"prewash":1})");
    if (!shared.has_value() || !support.has_value() || !schema.has_value() || !observed.has_value() ||
        !selections.has_value()) {
        return;
    }

    g_model.schema_version = "benchmark-v1";
    g_model.model_version = "benchmark-v1";
    g_model.shared = shared.value();
    g_model.topology_order = {"prewash", "downstream"};

    Attribute upstream{};
    upstream.target_attribute = "prewash";
    upstream.model_kind = "global_bernoulli";
    upstream.support = support.value();
    upstream.condition_schema.kind = Json::Kind::Array;
    Array alpha{};
    alpha.dtype = "float32";
    alpha.shape = {2};
    alpha.f32 = {2.0F, 1.0F};
    upstream.arrays["alpha"] = alpha;
    g_model.attributes["prewash"] = upstream;

    Attribute downstream{};
    downstream.target_attribute = "downstream";
    downstream.model_kind = "grouped_categorical";
    downstream.support = support.value();
    downstream.condition_schema = schema.value();
    alpha.shape = {2, 2};
    alpha.f32 = {3.0F, 1.0F, 1.0F, 3.0F};
    downstream.arrays["alpha"] = alpha;
    g_model.attributes["downstream"] = downstream;

    AttrDist distribution{};
    distribution.valid = true;
    distribution.values = support.value().at("categories").arr;
    distribution.probs = {0.5F, 0.5F};
    g_upstream["prewash"] = distribution;
    g_feedback.observed = observed.value();
    g_feedback.selections = selections.value();
    g_model_bytes = serialize_model(g_model);
    g_bayes_ready = !g_model_bytes.empty() && load_model_bytes(g_model_bytes).has_value();
}
#endif

} // namespace

static void bench_prepare_input() {
    new (g_one_storage) WashRequest(make_request(1));
    const auto& eight = *new (g_eight_storage) WashRequest(make_request(8));
    for (std::uint8_t i = 0; i < eight.item_count; ++i) {
        g_derived[i] = WashingRulePack::derive(eight.items[i]);
    }
    prepare_rule(g_dryer, "high");
    prepare_rule(g_dishwasher, "eco50");
    prepare_rule(g_refrigerator, "coldest");
    prepare_rule(g_hvac, "cool");
    prepare_rule(g_water_heater, "safe49");
    prepare_rule(g_irrigation, "long");
    prepare_rule(g_ev_charging, "standard");
    prepare_rule(g_maintenance, "immediate");
    prepare_rule(g_triage, "immediate");
#if defined(__linux__) || defined(XPERT_BENCH_BAYES)
    prepare_bayes();
#endif
}

static int bench_rule_pipeline(const void* context) {
    const auto& request = *static_cast<const WashRequest*>(context);
    const auto result = WashingRulePack::evaluate(request);
    g_result = static_cast<std::int32_t>(result.program);
    return result.status == Status::Recommendable && result.program == ProgramId::Daily;
}

static int bench_rule_derive(const void* context) {
    const auto& item = *static_cast<const Garment*>(context);
    const auto result = WashingRulePack::derive(item);
    g_result = result.care_wash_max_c;
    return result.has_max_c && result.care_wash_max_c == 30;
}

static int bench_rule_route(const void* context) {
    const auto& request = *static_cast<const WashRequest*>(context);
    const auto result = WashingRulePack::select_program(request, g_derived);
    g_result = static_cast<std::int32_t>(result);
    return result == ProgramId::Daily;
}

#if defined(__linux__) || defined(XPERT_BENCH_BAYES)
static int bench_bayes_load_bytes(const void*) {
    if (!g_bayes_ready) {
        return 0;
    }
    auto model = load_model_bytes(g_model_bytes);
    return model.has_value() && model.value().attributes.size() == 2U;
}

static int bench_bayes_normalize(const void*) {
    if (!g_bayes_ready) {
        return 0;
    }
    auto dist = cell_dist(g_model.attributes.at("prewash"), 0);
    return dist.has_value() && dist.value().size() == 2U && argmax_index(dist.value()) == 0;
}

static int bench_bayes_marginalize(const void*) {
    if (!g_bayes_ready) {
        return 0;
    }
    auto dist = marginalize(g_model, g_model.attributes.at("downstream"), g_observed_indices, g_upstream);
    return dist.has_value() && dist.value().size() == 2U && dist.value()[0] > 0.49F && dist.value()[0] < 0.51F;
}

static int bench_bayes_update(const void*) {
    if (!g_bayes_ready) {
        return 0;
    }
    auto& alpha = g_model.attributes.at("prewash").arrays.at("alpha").f32;
    const xpert_err_t status = apply_feedback(g_model, g_feedback);
    const bool updated = status == XPERT_OK && alpha[1] == 2.0F;
    alpha[1] = 1.0F;
    return updated;
}

static int bench_state_export(const void*) {
    if (!g_bayes_ready) {
        return 0;
    }
    const std::string bytes = serialize_model(g_model);
    return bytes.size() == g_model_bytes.size();
}
#endif

static const Case bench_table[] = {
    BENCHMARK_CASE_IMPLEMENTATION("rule_pipeline_1", g_one_storage, bench_rule_pipeline, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("rule_pipeline_8", g_eight_storage, bench_rule_pipeline, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("rule_derive_only", g_eight_storage + offsetof(WashRequest, items), bench_rule_derive, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("rule_route_only", g_eight_storage, bench_rule_route, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("dryer_rule", &g_dryer, bench_domain_rule<dryer::DryerRulePack>,
                                  BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("dishwasher_rule", &g_dishwasher, bench_domain_rule<dishwasher::DishwasherRulePack>,
                                  BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("refrigerator_rule", &g_refrigerator,
                                  bench_domain_rule<refrigerator::RefrigeratorRulePack>, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("hvac_rule", &g_hvac, bench_domain_rule<hvac_mode::HvacRulePack>,
                                  BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("water_heater_rule", &g_water_heater,
                                  bench_domain_rule<water_heater::WaterHeaterRulePack>, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("irrigation_rule", &g_irrigation, bench_domain_rule<irrigation::IrrigationRulePack>,
                                  BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("ev_charging_rule", &g_ev_charging,
                                  bench_domain_rule<ev_charging::EvChargingRulePack>, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("maintenance_rule", &g_maintenance,
                                  bench_domain_rule<maintenance::MaintenanceRulePack>, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("triage_rule", &g_triage, bench_domain_rule<triage::TriageRulePack>,
                                  BENCH_INITIAL_REPEAT),
#if defined(__linux__) || defined(XPERT_BENCH_BAYES)
    BENCHMARK_CASE_IMPLEMENTATION("bayes_load_model_bytes", nullptr, bench_bayes_load_bytes, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("bayes_normalize", nullptr, bench_bayes_normalize, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("bayes_marginalize", nullptr, bench_bayes_marginalize, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("bayes_update_alpha", nullptr, bench_bayes_update, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("state_export", nullptr, bench_state_export, BENCH_INITIAL_REPEAT),
    BENCHMARK_CASE_IMPLEMENTATION("washing_bayes_loop", &kWashingBayes, bench_domain_bayes<WashingBenchBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("dryer_bayes_loop", &kDryerBayes, bench_domain_bayes<dryer::DryerBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("dishwasher_bayes_loop", &kDishwasherBayes,
                                  bench_domain_bayes<dishwasher::DishwasherBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("refrigerator_bayes_loop", &kRefrigeratorBayes,
                                  bench_domain_bayes<refrigerator::RefrigeratorBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("hvac_bayes_loop", &kHvacBayes, bench_domain_bayes<hvac_mode::HvacBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("water_heater_bayes_loop", &kWaterHeaterBayes,
                                  bench_domain_bayes<water_heater::WaterHeaterBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("irrigation_bayes_loop", &kIrrigationBayes,
                                  bench_domain_bayes<irrigation::IrrigationBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("ev_charging_bayes_loop", &kEvChargingBayes,
                                  bench_domain_bayes<ev_charging::EvChargingBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("maintenance_bayes_loop", &kMaintenanceBayes,
                                  bench_domain_bayes<maintenance::MaintenanceBayesPack>, 1U),
    BENCHMARK_CASE_IMPLEMENTATION("triage_bayes_loop", &kTriageBayes, bench_domain_bayes<triage::TriageBayesPack>, 1U),
#endif
};

BENCHMARK_IMPLEMENTATION(kModuleName, bench_table);
