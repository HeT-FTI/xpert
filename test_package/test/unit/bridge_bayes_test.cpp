#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "xpert/api/xpert_api.h"

// 贝叶斯 C ABI 测试：覆盖 xpert_bayes_load_model/infer/adapt/export/import/free 及所有错误分支。

namespace {

void write_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

void append_floats(std::vector<std::uint8_t>& out, const std::vector<float>& v) {
    for (float f : v) {
        std::uint8_t b[4];
        std::memcpy(b, &f, 4);
        out.insert(out.end(), b, b + 4);
    }
}

std::string write_toy_model() {
    const std::string header =
        R"({"schema_version":"washing-model-v1","model_version":"washing-training-v1",)"
        R"("topology_order":["prewash"],)"
        R"("shared":{"vocabularies":{"material":["棉"]},"condition_binning":{"weight_kg":[0.0,100.0]}},)"
        R"("attributes":[{"target_attribute":"prewash","model_kind":"global_bernoulli",)"
        R"("condition_schema":[],)"
        R"("support":{"categories":[0,1]},)"
        R"("arrays":[{"name":"alpha","dtype":"float32","shape":[2],"offset_bytes":0}]}]})";

    std::vector<std::uint8_t> out;
    write_u32(out, static_cast<std::uint32_t>(header.size()));
    out.insert(out.end(), header.begin(), header.end());
    append_floats(out, {3.0f, 1.0f});

    const std::string path = "/tmp/xpert_cabi_model.bin";
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return path;
}

}  // namespace

TEST(BayesCAbi, LoadModelNullPathReturnsNull) {
    xpert_err_t err = XPERT_OK;
    EXPECT_EQ(xpert_bayes_load_model(nullptr, &err), nullptr);
    EXPECT_EQ(err, XPERT_ERR_NULL);
}

TEST(BayesCAbi, LoadModelMissingFileReturnsNull) {
    xpert_err_t err = XPERT_OK;
    EXPECT_EQ(xpert_bayes_load_model("/nonexistent/model.bin", &err), nullptr);
    EXPECT_EQ(err, XPERT_ERR_MODEL_SCHEMA);
}

TEST(BayesCAbi, LoadModelAndInferRoundTrip) {
    const std::string path = write_toy_model();
    xpert_err_t err = XPERT_ERR_STATE;
    xpert_bayes_model_t* model = xpert_bayes_load_model(path.c_str(), &err);
    ASSERT_NE(model, nullptr);
    ASSERT_EQ(err, XPERT_OK);

    char buf[256];
    const xpert_err_t infer_err =
        xpert_bayes_infer(model, R"({"weight_kg":2.0,"material":{"value":"棉","available":1}})", buf, sizeof(buf));
    ASSERT_EQ(infer_err, XPERT_OK);
    EXPECT_NE(std::string(buf).find("prewash"), std::string::npos);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, InferNullArgsReturnsNull) {
    EXPECT_EQ(xpert_bayes_infer(nullptr, "{}", nullptr, 0), XPERT_ERR_NULL);
}

TEST(BayesCAbi, InferBadJsonReturnsRange) {
    const std::string path = write_toy_model();
    xpert_err_t err = XPERT_OK;
    xpert_bayes_model_t* model = xpert_bayes_load_model(path.c_str(), &err);
    ASSERT_NE(model, nullptr);

    char buf[256];
    EXPECT_EQ(xpert_bayes_infer(model, "{bad json", buf, sizeof(buf)), XPERT_ERR_FEEDBACK_RANGE);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, AdaptNullArgsReturnsNull) {
    EXPECT_EQ(xpert_bayes_adapt(nullptr, nullptr), XPERT_ERR_NULL);
}

TEST(BayesCAbi, AdaptBadJsonReturnsRange) {
    const std::string path = write_toy_model();
    xpert_err_t err = XPERT_OK;
    xpert_bayes_model_t* model = xpert_bayes_load_model(path.c_str(), &err);
    ASSERT_NE(model, nullptr);

    EXPECT_EQ(xpert_bayes_adapt(model, "{bad"), XPERT_ERR_FEEDBACK_RANGE);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, FreeNullIsSafe) {
    xpert_bayes_free(nullptr);  // 不应崩溃
    SUCCEED();
}

namespace {

const char* const kObserved = R"({"weight_kg":2.0,"material":{"value":"棉","available":1}})";

xpert_bayes_model_t* load_toy_model() {
    const std::string path = write_toy_model();
    xpert_err_t err = XPERT_ERR_STATE;
    xpert_bayes_model_t* model = xpert_bayes_load_model(path.c_str(), &err);
    EXPECT_EQ(err, XPERT_OK);
    return model;
}

std::string infer_toy_model(xpert_bayes_model_t* model) {
    char buf[1024] = {};
    EXPECT_EQ(xpert_bayes_infer(model, kObserved, buf, sizeof(buf)), XPERT_OK);
    return std::string(buf);
}

}  // namespace

TEST(BayesCAbi, ExportImportCarriesTheAdaptedPosteriorToAnotherModel) {
    xpert_bayes_model_t* source = load_toy_model();
    xpert_bayes_model_t* target = load_toy_model();
    ASSERT_NE(source, nullptr);
    ASSERT_NE(target, nullptr);
    const std::string before = infer_toy_model(target);

    // 每次反馈把 alpha[1] 加 1.0：初始 {3, 1}，加三次后 {3, 4}，argmax 从 0 翻到 1
    for (int i = 0; i < 3; ++i) {
        ASSERT_EQ(xpert_bayes_adapt(source, R"({"observed":{"weight_kg":2.0,"material":{"value":"棉","available":1}},)"
                                            R"("selections":{"prewash":1}})"),
                  XPERT_OK);
    }
    const std::string adapted = infer_toy_model(source);
    ASSERT_NE(adapted, before);  // 否则这条用例证明不了导入真的改了目标模型

    char buf[4096];
    uint32_t len = 0;
    ASSERT_EQ(xpert_bayes_export(source, buf, sizeof(buf), &len), XPERT_OK);
    ASSERT_GT(len, 4U);
    ASSERT_LE(len, sizeof(buf));

    ASSERT_EQ(xpert_bayes_import(target, buf, len), XPERT_OK);
    EXPECT_EQ(infer_toy_model(target), adapted);

    xpert_bayes_free(source);
    xpert_bayes_free(target);
}

TEST(BayesCAbi, ExportNullArgsReturnNull) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    char buf[64];
    uint32_t len = 0;

    EXPECT_EQ(xpert_bayes_export(nullptr, buf, sizeof(buf), &len), XPERT_ERR_NULL);
    EXPECT_EQ(xpert_bayes_export(model, nullptr, sizeof(buf), &len), XPERT_ERR_NULL);
    EXPECT_EQ(xpert_bayes_export(model, buf, sizeof(buf), nullptr), XPERT_ERR_NULL);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, ExportIntoATooSmallBufferReturnsRangeAndLeavesLenAlone) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    char buf[1] = {};
    uint32_t len = 777;

    EXPECT_EQ(xpert_bayes_export(model, buf, sizeof(buf), &len), XPERT_ERR_RANGE);
    EXPECT_EQ(len, 777U);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, ImportNullArgsReturnNull) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    const char bytes[4] = {};

    EXPECT_EQ(xpert_bayes_import(nullptr, bytes, sizeof(bytes)), XPERT_ERR_NULL);
    EXPECT_EQ(xpert_bayes_import(model, nullptr, sizeof(bytes)), XPERT_ERR_NULL);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, ImportOfMalformedBytesIsRefusedAndKeepsTheModel) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    const std::string before = infer_toy_model(model);

    const char too_short[2] = {'a', 'b'};
    EXPECT_EQ(xpert_bayes_import(model, too_short, sizeof(too_short)), XPERT_ERR_MODEL_SCHEMA);

    const char header_past_the_end[8] = {'\x40', '\0', '\0', '\0', 'x', 'x', 'x', 'x'};  // 头长度 64 > 剩余 4 字节
    EXPECT_EQ(xpert_bayes_import(model, header_past_the_end, sizeof(header_past_the_end)), XPERT_ERR_MODEL_SCHEMA);

    EXPECT_EQ(infer_toy_model(model), before);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, InferFullReturnsTheDistributionOfEachAttribute) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);

    char buf[1024] = {};
    ASSERT_EQ(xpert_bayes_infer_full(model, kObserved, buf, sizeof(buf)), XPERT_OK);
    const std::string out(buf);
    EXPECT_NE(out.find("prewash"), std::string::npos);
    EXPECT_NE(out.find("\"values\""), std::string::npos);
    EXPECT_NE(out.find("\"probs\""), std::string::npos);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, InferFullNullArgsReturnNull) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    char buf[64];

    EXPECT_EQ(xpert_bayes_infer_full(nullptr, kObserved, buf, sizeof(buf)), XPERT_ERR_NULL);
    EXPECT_EQ(xpert_bayes_infer_full(model, nullptr, buf, sizeof(buf)), XPERT_ERR_NULL);
    EXPECT_EQ(xpert_bayes_infer_full(model, kObserved, nullptr, sizeof(buf)), XPERT_ERR_NULL);

    xpert_bayes_free(model);
}

TEST(BayesCAbi, InferFullRefusesBadJsonAndATooSmallBuffer) {
    xpert_bayes_model_t* model = load_toy_model();
    ASSERT_NE(model, nullptr);
    char buf[1024] = {};

    EXPECT_EQ(xpert_bayes_infer_full(model, "{bad json", buf, sizeof(buf)), XPERT_ERR_FEEDBACK_RANGE);
    EXPECT_EQ(xpert_bayes_infer_full(model, kObserved, buf, 1), XPERT_ERR_RANGE);

    xpert_bayes_free(model);
}
