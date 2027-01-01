#include "../units.hpp"

#include <gtest/gtest.h>

using le::liberty::format_unit;
using le::liberty::parse_unit;
using le::liberty::Quantity;

TEST(Units, ParsesLibertyAndSdcForms)
{
    EXPECT_DOUBLE_EQ(parse_unit("1ns", Quantity::time).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("10ps", Quantity::time).value(), 10e-12);
    EXPECT_DOUBLE_EQ(parse_unit("ns", Quantity::time).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("1pf", Quantity::capacitance).value(), 1e-12);
    EXPECT_DOUBLE_EQ(parse_unit("1fF", Quantity::capacitance).value(), 1e-15);
    EXPECT_DOUBLE_EQ(parse_unit("1kohm", Quantity::resistance).value(), 1e3);
    EXPECT_DOUBLE_EQ(parse_unit("1ohm", Quantity::resistance).value(), 1.0);
    EXPECT_DOUBLE_EQ(parse_unit("1mV", Quantity::voltage).value(), 1e-3);
    EXPECT_DOUBLE_EQ(parse_unit("1V", Quantity::voltage).value(), 1.0);
    EXPECT_DOUBLE_EQ(parse_unit("1uA", Quantity::current).value(), 1e-6);
    EXPECT_DOUBLE_EQ(parse_unit("1nW", Quantity::power).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("1MW", Quantity::power).value(), 1e6);
    EXPECT_DOUBLE_EQ(parse_unit(" 1 ns ", Quantity::time).value(), 1e-9);
}

TEST(Units, RejectsWrongOrMalformedUnits)
{
    EXPECT_FALSE(parse_unit("1pf", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("1xs", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("-1ns", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("", Quantity::time).has_value());
    EXPECT_EQ(parse_unit("1q", Quantity::time).error().id, "LIB-020");
}

TEST(Units, FormatsNames)
{
    EXPECT_EQ(format_unit(1e-9, Quantity::time), "ns");
    EXPECT_EQ(format_unit(10e-12, Quantity::time), "10ps");
    EXPECT_EQ(format_unit(1e-12, Quantity::capacitance), "pF");
    EXPECT_EQ(format_unit(1e3, Quantity::resistance), "kohm");
    EXPECT_EQ(format_unit(1.0, Quantity::voltage), "V");
    EXPECT_EQ(format_unit(1e-3, Quantity::current), "mA");
}
