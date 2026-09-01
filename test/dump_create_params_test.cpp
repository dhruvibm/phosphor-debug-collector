#include "dump_create_params.hpp"

#include <gtest/gtest.h>

namespace phosphor::dump
{
using Create = sdbusplus::common::xyz::openbmc_project::dump::Create;
using Parameter = Create::CreateParameters;

TEST(CreateDumpParameters, MissingFieldsDifferFromExplicitEmptyValues)
{
    DumpCreateParams params;
    params[Create::convertCreateParametersToString(Parameter::FilePath)] = "";
    const auto result =
        nlohmann::json::parse(serializeCreateDumpParameters(params, "user"));
    EXPECT_EQ(result.at("version"), 1);
    EXPECT_EQ(result.at("requested").size(), 6);
    EXPECT_TRUE(result.at("requested").at("DumpType").is_null());
    EXPECT_EQ(result.at("requested").at("FilePath"), "");
    EXPECT_EQ(result.at("effective").at("collectionProfile"), "user");
}

TEST(CreateDumpParameters, PreservesRawQualifiedTypeAndEscapedValues)
{
    const std::string rawType =
        "xyz.openbmc_project.Dump.Create.DumpType.UserRequested";
    const std::string special = "quotes'\"=\nnext\t$(touch /never); `false`";
    DumpCreateParams params;
    params[Create::convertCreateParametersToString(Parameter::DumpType)] =
        rawType;
    params[Create::convertCreateParametersToString(Parameter::ErrorType)] =
        special;
    params[Create::convertCreateParametersToString(Parameter::EventId)] = "42";
    params[Create::convertCreateParametersToString(Parameter::FilePath)] =
        "/some path";
    params[Create::convertCreateParametersToString(Parameter::OriginatorId)] =
        "a=b";
    params[Create::convertCreateParametersToString(Parameter::OriginatorType)] =
        "external";
    const auto result = nlohmann::json::parse(
        serializeCreateDumpParameters(params, "mapped_error"));
    const auto& requested = result.at("requested");
    EXPECT_EQ(requested.at("DumpType"), rawType);
    EXPECT_EQ(requested.at("ErrorType"), special);
    EXPECT_EQ(requested.at("EventId"), "42");
    EXPECT_EQ(requested.at("FilePath"), "/some path");
    EXPECT_EQ(requested.at("OriginatorId"), "a=b");
    EXPECT_EQ(requested.at("OriginatorType"), "external");
    EXPECT_EQ(result.at("effective").at("collectionProfile"), "mapped_error");
}

TEST(CreateDumpParameters, PreservesNumericVariantWithoutStringCoercion)
{
    DumpCreateParams params;
    params[Create::convertCreateParametersToString(Parameter::EventId)] =
        uint64_t{42};
    const auto result =
        nlohmann::json::parse(serializeCreateDumpParameters(params, "user"));
    EXPECT_TRUE(result.at("requested").at("EventId").is_number_unsigned());
    EXPECT_EQ(result.at("requested").at("EventId"), 42);
}
} // namespace phosphor::dump
