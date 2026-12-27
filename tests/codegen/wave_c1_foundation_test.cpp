// tests/codegen/wave_c1_foundation_test.cpp — Wave C1 foundation verification tests.

#include <gtest/gtest.h>

#include <numkit/codegen/aot.hpp>
#include <numkit/m_lang/codegen/inference.hpp>
#include <numkit/m_lang/codegen/project_graph.hpp>
#include <numkit/codegen/rt_keel.hpp>

#include <keel/format.h>
#include <keel/fs.h>
#include <keel/string.h>

#include <string>

namespace {

using namespace numkit::m_lang::codegen;

TEST(WaveC1, RtKeelTensorAndGuards)
{
    auto z = numkit::codegen::rt::Tensor<keel::f64>::zeros(2u, 3u);
    EXPECT_EQ(z.rows(), 2u);
    EXPECT_EQ(z.cols(), 3u);
    EXPECT_EQ(z.numel(), 6u);
    EXPECT_DOUBLE_EQ(z.at2(1.0, 1.0), 0.0);

    const keel::f64 vals[6] = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0};
    auto m = numkit::codegen::rt::Tensor<keel::f64>::fromRowMajor(2u, 3u, keel::ArrayRef<keel::f64>(vals, 6u));
    // Column-major check: (row 1, col 2) = 2, (row 2, col 1) = 4
    EXPECT_DOUBLE_EQ(m.at2(1.0, 2.0), 2.0);
    EXPECT_DOUBLE_EQ(m.at2(2.0, 1.0), 4.0);
    EXPECT_DOUBLE_EQ(m.at1(2.0), 4.0);

    m.setGrow2(3.0, 4.0, 42.0);
    EXPECT_EQ(m.rows(), 3u);
    EXPECT_EQ(m.cols(), 4u);
    EXPECT_DOUBLE_EQ(m.at2(3.0, 4.0), 42.0);
    EXPECT_DOUBLE_EQ(m.at2(2.0, 3.0), 6.0);

    auto v = numkit::codegen::rt::linspace(0.0, 10.0, 5u);
    ASSERT_EQ(v.numel(), 5u);
    EXPECT_DOUBLE_EQ(v.at1(1.0), 0.0);
    EXPECT_DOUBLE_EQ(v.at1(3.0), 5.0);
    EXPECT_DOUBLE_EQ(v.at1(5.0), 10.0);

    auto c = numkit::codegen::rt::colonStep(1.0, 0.5, 2.5);
    ASSERT_EQ(c.numel(), 4u);
    EXPECT_DOUBLE_EQ(c.at1(4.0), 2.5);

    auto g = numkit::codegen::rt::Tensor<keel::f64>::rowVec(keel::ArrayRef<keel::f64>(vals, 2u));
    g.setGrow1(5.0, 99.0);
    EXPECT_EQ(g.numel(), 5u);
    EXPECT_DOUBLE_EQ(g.at1(5.0), 99.0);

    EXPECT_EQ(numkit::codegen::rt::toDim(4.0), 4u);
    EXPECT_EQ(numkit::codegen::rt::toDim(-2.0), 0u);
    EXPECT_THROW(numkit::codegen::rt::toDim(1.5), keel::Exception);
    EXPECT_THROW(numkit::codegen::rt::checkIdx1(0.0, 5u), keel::Exception);
    EXPECT_THROW(numkit::codegen::rt::checkIdx1(6.0, 5u), keel::Exception);
    EXPECT_THROW(numkit::codegen::rt::checkIdx1(1.5, 5u), keel::Exception);
    EXPECT_EQ(numkit::codegen::rt::checkIdx1Int(3, 5u), 2u);
    EXPECT_THROW(numkit::codegen::rt::checkIdx1Int(0, 5u), keel::Exception);
    EXPECT_THROW(numkit::codegen::rt::checkIdx1Int(6, 5u), keel::Exception);
}

TEST(WaveC1, ValidateGeneratedKeelGuidelines)
{
    const keel::StringRef clean =
        "// std::vector<double> mentioned in comment\n"
        "#include <keel/core.h>\n"
        "#include <numkit/codegen/rt_keel.hpp>\n"
        "int main() {\n"
        "    keel::f64 x = 3.0;\n"
        "    keel::StringRef msg = \"double int std::string\";\n"
        "    keel::discard(msg);\n"
        "    return x > 0.0 ? 0 : 1;\n"
        "}\n";
    EXPECT_TRUE(numkit::codegen::aot::validateGeneratedKeelGuidelines(clean).empty());

    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("#include <vector>\n").empty());
    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("std::string s;\n").empty());
    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("double x = 1.0;\n").empty());
    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("int x = 1;\n").empty());
    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("size_t n = 0;\n").empty());
    EXPECT_FALSE(numkit::codegen::aot::validateGeneratedKeelGuidelines("auto f() { (void)1; }\n").empty());
}

TEST(WaveC1, AotPureKeelProfileEndToEnd)
{
    if (!numkit::codegen::aot::available()) GTEST_SKIP() << "no external C++ compiler configured";

    const keel::StringRef src =
        "#include <numkit/codegen/rt_keel.hpp>\n"
        "#include <keel/vmath.h>\n"
        "int main() {\n"
        "    auto v = numkit::codegen::rt::linspace(1.0, 4.0, 4u);\n"
        "    keel::f64 acc = 0.0;\n"
        "    for (keel::usize i = 0u; i < v.numel(); ++i) acc += v.raw()[i] * 2.0;\n"
        "    numkit::codegen::rt::disp(acc);\n"
        "    return 0;\n"
        "}\n";
    EXPECT_TRUE(numkit::codegen::aot::validateGeneratedKeelGuidelines(src).empty());

    auto opts = numkit::codegen::aot::defaultKeelCompileOptions();
    ASSERT_FALSE(opts.includeDirs.empty());

    const auto tmp = keel::fs_temp_dir();
    ASSERT_TRUE(tmp.is_ok());
    const keel::String exe = keel::path_join(*tmp, "numkit_wave_c1_pure_keel");
    const auto cr = numkit::codegen::aot::compileToExecutable(src, exe, opts);
    ASSERT_TRUE(cr.ok()) << cr.log.c_str() << "\nCMD: " << cr.command.c_str();

    const auto rr = numkit::codegen::aot::runExecutable(exe);
    EXPECT_EQ(rr.exitCode, 0) << rr.log.c_str();
    EXPECT_NE(rr.log.find("20"), keel::kInvalidIndex) << rr.log.c_str();
}

TEST(WaveC1, AotSdkHybridProfileEndToEnd)
{
    if (!numkit::codegen::aot::available()) GTEST_SKIP() << "no external C++ compiler configured";

    const keel::StringRef src =
        "#include <numkit/m_lang/codegen/rt_sdk.hpp>\n"
        "#include <keel/exception.h>\n"
        "#include <keel/format.h>\n"
        "int main() {\n"
        "    try {\n"
        "        namespace rt = numkit::codegen::rt;\n"
        "        namespace m_rt = numkit::m_lang::codegen::rt;\n"
        "        m_rt::SdkSession sdk;\n"
        "        auto v = rt::linspace(1.0, 4.0, 4u);\n"
        "        auto s = sdk.eval(\"a = [1 2 3 4]; a(1)+a(2)+a(3)+a(4)\");\n"
        "        auto st = rt::makeEmptyStruct();\n"
        "        rt::setDynField(st, rt::box(\"total\"), s);\n"
        "        rt::disp(rt::unboxF64(rt::getDynField(st, rt::box(\"total\"))) + (v.numel() == 4u ? 0.0 : 1.0));\n"
        "        return 0;\n"
        "    } catch (const keel::Exception &ex) {\n"
        "        keel::println(\"EX: {}\", ex.what());\n"
        "        return 2;\n"
        "    }\n"
        "}\n";
    EXPECT_TRUE(numkit::codegen::aot::validateGeneratedKeelGuidelines(src).empty());

    auto opts = numkit::codegen::aot::defaultSdkCompileOptions();
    ASSERT_FALSE(opts.includeDirs.empty());
    ASSERT_FALSE(opts.linkLibs.empty());

    const auto tmp = keel::fs_temp_dir();
    ASSERT_TRUE(tmp.is_ok());
    const keel::String exe = keel::path_join(*tmp, "numkit_wave_c1_sdk_hybrid");
    const auto cr = numkit::codegen::aot::compileToExecutable(src, exe, opts);
    ASSERT_TRUE(cr.ok()) << cr.log.c_str() << "\nCMD: " << cr.command.c_str();

    const auto rr = numkit::codegen::aot::runExecutable(exe);
    EXPECT_EQ(rr.exitCode, 0) << rr.log.c_str();
    EXPECT_NE(rr.log.find("10"), keel::kInvalidIndex) << rr.log.c_str();
}

TEST(WaveC1, ProjectGraphMultiFileDiscoveryAndInference)
{
    const auto tmp = keel::fs_temp_dir();
    ASSERT_TRUE(tmp.is_ok());
    const keel::String root = keel::path_join(*tmp, "numkit_wave_c1_proj");
    const keel::String subDir = keel::path_join(root, "sub");
    const keel::String modDir = keel::path_join(root, "models");
    ASSERT_TRUE(keel::fs_create_dirs(subDir).is_ok());
    ASSERT_TRUE(keel::fs_create_dirs(modDir).is_ok());

    const keel::String mainFile = keel::path_join(root, "main_script.m");
    const keel::String helperFile = keel::path_join(subDir, "scale_vec.m");
    const keel::String classFile = keel::path_join(modDir, "GainBox.m");

    ASSERT_TRUE(keel::fs_write_text(
                    mainFile,
                    "g = GainBox();\n"
                    "y = scale_vec([1 2 3], g.gain);\n").is_ok());
    ASSERT_TRUE(keel::fs_write_text(
                    helperFile,
                    "function out = scale_vec(x, k)\n"
                    "    out = x * k;\n"
                    "end\n").is_ok());
    ASSERT_TRUE(keel::fs_write_text(
                    classFile,
                    "classdef GainBox\n"
                    "    properties\n"
                    "        gain = 2.0;\n"
                    "    end\n"
                    "end\n").is_ok());

    ProjectOptions opts;
    opts.recursive = true;
    ProjectGraph pg = buildProjectGraphFromFile(mainFile, opts);

    EXPECT_EQ(pg.entryKind, EntryKind::Script);
    EXPECT_EQ(pg.entryName, "main_script");
    EXPECT_TRUE(pg.functions.has("scale_vec"));
    EXPECT_TRUE(pg.classes.has("GainBox"));
    EXPECT_GE(pg.units.size(), 3u);

    const ArgInfo args[2] = {
        ArgInfo::of(InferredType::concrete(numkit::ValueType::DOUBLE, Shape::rowVector())),
        ArgInfo::scalarConst(numkit::ValueType::DOUBLE, 2.0),
    };
    const InferredType ret = pg.registry.apply("scale_vec", keel::ArrayRef<ArgInfo>(args, 2u));
    EXPECT_TRUE(ret.isConcrete());
    EXPECT_EQ(ret.dtype, numkit::ValueType::DOUBLE);
}

} // namespace
