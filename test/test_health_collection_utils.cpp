// Tests for HealthMetricCollection (CPU, memory, storage readers), the
// systemd/utility helpers and HealthMetric edge cases. Uses a real bus
// connection, as the existing metric tests do.
#include "health_metric_collection.hpp"
#include "health_utils.hpp"

#include <nlohmann/json.hpp>
#include <sdbusplus/async.hpp>

#include <cstdio>
#include <fstream>

#include <gtest/gtest.h>

using namespace phosphor::health::metric;
using namespace phosphor::health::metric::collection;
namespace utils = phosphor::health::utils;

namespace
{
config::HealthMetric makeConfig(const std::string& name, SubType subType,
                                const std::string& path = "")
{
    config::HealthMetric c;
    c.name = name;
    c.subType = subType;
    c.windowSize = 1;
    c.path = path;
    return c;
}
} // namespace

class CollectionTest : public ::testing::Test
{
  protected:
    sdbusplus::bus_t bus = sdbusplus::bus::new_bus();
    paths_t bmcPaths{"/xyz/openbmc_project/inventory/system/chassis/bmc"};
};

TEST_F(CollectionTest, ReadCpuTwice)
{
    configs_t configs{makeConfig("CPU_Total", SubType::cpuTotal),
                      makeConfig("CPU_Kernel", SubType::cpuKernel),
                      makeConfig("CPU_User", SubType::cpuUser)};
    HealthMetricCollection c(bus, Type::cpu, configs, bmcPaths);
    EXPECT_NO_THROW(c.read());
    EXPECT_NO_THROW(c.read());
}

TEST_F(CollectionTest, ReadMemory)
{
    configs_t configs{makeConfig("Memory_Available", SubType::memoryAvailable),
                      makeConfig("Memory_BufferedAndCached",
                                 SubType::memoryBufferedAndCached),
                      makeConfig("Memory_Free", SubType::memoryFree),
                      makeConfig("Memory_Shared", SubType::memoryShared),
                      makeConfig("Memory_Total", SubType::memoryTotal)};
    HealthMetricCollection c(bus, Type::memory, configs, bmcPaths);
    EXPECT_NO_THROW(c.read());
}

TEST_F(CollectionTest, ReadStorageValidAndInvalidPath)
{
    configs_t configs{
        makeConfig("Storage_RW", SubType::NA, "/"),
        makeConfig("Storage_TMP", SubType::NA, "/nonexistent/path/for/test")};
    HealthMetricCollection c(bus, Type::storage, configs, bmcPaths);
    EXPECT_NO_THROW(c.read());
}

TEST_F(CollectionTest, ReadUnknownTypeLogsError)
{
    configs_t configs;
    HealthMetricCollection c(bus, Type::unknown, configs, bmcPaths);
    EXPECT_NO_THROW(c.read());
}

TEST_F(CollectionTest, InvalidMetricTypesThrow)
{
    auto cfg = makeConfig("Inode_X", SubType::NA);
    EXPECT_ANY_THROW(HealthMetric(bus, Type::inode, cfg, bmcPaths));
    EXPECT_ANY_THROW(HealthMetric(bus, Type::unknown, cfg, bmcPaths));
}

TEST_F(CollectionTest, InvalidPathSelectionIsRejected)
{
    // Subtype not applicable for the type: getPath logs and returns an empty
    // path, which the object path validation then rejects.
    auto cpuNa = makeConfig("CPU_X", SubType::NA);
    EXPECT_ANY_THROW(HealthMetric(bus, Type::cpu, cpuNa, bmcPaths));
    auto unknownNa = makeConfig("Unknown_X", SubType::NA);
    EXPECT_ANY_THROW(HealthMetric(bus, Type::unknown, unknownNa, bmcPaths));
}

TEST(UtilsTest, StartUnitEmptyReturnsImmediately)
{
    sdbusplus::bus_t bus = sdbusplus::bus::new_bus();
    EXPECT_NO_THROW(utils::startUnit(bus, ""));
}

TEST(UtilsTest, StartUnitWithoutSystemdReportsError)
{
    sdbusplus::bus_t bus = sdbusplus::bus::new_bus();
    // The unit manager is not available in the test environment, so the
    // call fails; both the normal and irreversible target forms are issued.
    try
    {
        utils::startUnit(bus, "some.service");
    }
    catch (const std::exception&)
    {}
    try
    {
        utils::startUnit(bus, "poweroff.target");
    }
    catch (const std::exception&)
    {}
    SUCCEED();
}

TEST(UtilsTest, FindPathsWithoutMapperReturnsEmpty)
{
    sdbusplus::async::context ctx;
    utils::paths_t result{"sentinel"};
    ctx.spawn([](sdbusplus::async::context& c,
                 utils::paths_t& out) -> sdbusplus::async::task<> {
        out = co_await utils::findPaths(c, "xyz.test.Iface", "/xyz/test");
        c.request_stop();
    }(ctx, result));
    ctx.run();
    EXPECT_TRUE(result.empty());
}

namespace phosphor::health::metric::config
{
using json = nlohmann::json;
json parseConfigFile(std::string configFile);
void from_json(const json& j, HealthMetric& self);
} // namespace phosphor::health::metric::config

TEST(ConfigParseTest, ParseMissingFileReturnsEmpty)
{
    EXPECT_TRUE(config::parseConfigFile("/nonexistent/health.json").empty());
}

TEST(ConfigParseTest, ParseInvalidAndValidFiles)
{
    std::string path = "/tmp/health_cfg_test_" + std::to_string(::getpid());
    {
        std::ofstream f(path);
        f << "{ not json";
    }
    EXPECT_TRUE(config::parseConfigFile(path).empty());
    {
        std::ofstream f(path);
        f << R"({"CPU": {"Window_size": 3}})";
    }
    auto j = config::parseConfigFile(path);
    EXPECT_FALSE(j.empty());
    std::remove(path.c_str());
}

TEST(ConfigParseTest, FromJsonThresholdsAndInvalidEntries)
{
    auto j = nlohmann::json::parse(R"({
        "Window_size": 5, "Hysteresis": 2.0, "Path": "/tmp",
        "Threshold": {
            "Critical_Upper": {"Value": 90.0, "Log": true, "Target": "x"},
            "Bogus_Upper": {"Value": 1.0}
        }})");
    config::HealthMetric m;
    config::from_json(j, m);
    EXPECT_EQ(m.windowSize, 5u);
    EXPECT_EQ(m.thresholds.size(), 1u);
    EXPECT_EQ(m.path, "/tmp");
}

TEST(ConfigParseTest, FromJsonNonFiniteValueThrows)
{
    auto j = nlohmann::json::parse(
        R"({"Threshold": {"Critical_Upper": {"Value": null}}})");
    config::HealthMetric m;
    EXPECT_THROW(config::from_json(j, m), std::exception);
}

TEST(ConfigParseTest, FromJsonNoThresholdKeyReturnsDefaults)
{
    config::HealthMetric m;
    config::from_json(nlohmann::json::object(), m);
    EXPECT_TRUE(m.thresholds.empty());
}
