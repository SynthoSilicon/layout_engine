// parse_spef: name maps, units, triplets, *R_NET, names in other files'
// characters, errors with their lines, and parallel == serial. The SPEF
// texts are written for these tests.

#include "../spef_reader.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>
#include <oneapi/tbb/task_arena.h>

#include <string>
#include <vector>

namespace
{
    const std::string header = "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"x\"\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n"; // four lines

    le::SpefFile parsed(const std::string &text)
    {
        auto file = le::parse_spef(text, "t.spef");
        EXPECT_TRUE(file.has_value()) << file.error();
        return file.value_or(le::SpefFile{});
    }

    std::string error_of(const std::string &text)
    {
        const auto file = le::parse_spef(text, "bad.spef");
        return file ? "no error" : file.error();
    }

    using Names = std::vector<std::string>;
}

TEST(SpefReader, NameMapUnitsAndTriplets)
{
    const le::SpefFile file = parsed(R"(*SPEF "IEEE 1481-1998"
*DESIGN "chain"
*DATE "today"
*VENDOR "tests"
*PROGRAM "by hand"
*VERSION "1"
*DESIGN_FLOW "EXTERNAL_LOADS" "PIN_CAP NONE"
*DIVIDER /
*DELIMITER :
*BUS_DELIMITER [ ]
*T_UNIT 1 NS
*C_UNIT 10 PF
*R_UNIT 2 KOHM
*L_UNIT 1 HENRY
// Names used below.
*NAME_MAP
*1 n1
*20 u1
*PORTS
in I *C 1 2
*D_NET *1 0.1:0.2:0.3 *V 1
*CONN
*I *20:Z O *C 1.5 2.5 *L 0.1 *S 1 2 0.5 *D INV_X1
*I u2:A I *C 3 4
*N *1:2 *C 5 6
*N *1:10 *C 7 8
*CAP
1 *1:2 0.1:0.2:0.4
2 *1:2 n2:1 0.3
3 n2:1 *1:2 0.1
4 *1:10 1
*RES
1 *20:Z *1:2 1:2:3
2 *1:2 u2:A 4
3 *1:10 u2:A 4
*INDUC
1 *20:Z *1:2 1e-9
*END
)");
    ASSERT_EQ(file.nets.size(), 1u);
    const le::SpefNet &net = file.nets[0];
    EXPECT_EQ(net.name, "n1");
    EXPECT_EQ(net.line, 21u);
    // *CONN in file order, then the others in name order.
    EXPECT_EQ(net.nodes, (Names{"u1:Z", "u2:A", "n1:10", "n1:2"}));
    ASSERT_EQ(net.conns.size(), 2u);
    EXPECT_FALSE(net.conns[0].port);
    ASSERT_EQ(net.locations.size(), 4u);
    EXPECT_DOUBLE_EQ(net.locations[0].x, 1.5);
    EXPECT_DOUBLE_EQ(net.locations[2].y, 8);
    ASSERT_EQ(net.capacitors.size(), 2u);
    EXPECT_EQ(net.capacitors[0].node, 3u);
    EXPECT_DOUBLE_EQ(net.capacitors[0].farads, 2e-12);
    // Two between the same nodes, written either way round, add up.
    ASSERT_EQ(net.couplings.size(), 1u);
    EXPECT_EQ(net.couplings[0].node, 3u);
    EXPECT_EQ(net.couplings[0].other, "n2:1");
    EXPECT_DOUBLE_EQ(net.couplings[0].farads, 4e-12);
    ASSERT_EQ(net.resistors.size(), 3u);
    EXPECT_EQ(net.resistors[0].a, 0u);
    EXPECT_EQ(net.resistors[0].b, 3u);
    EXPECT_DOUBLE_EQ(net.resistors[0].ohms, 4000);
    EXPECT_EQ(file.inductors, 1u);
    EXPECT_EQ(file.ignored_sections, 0u);
}

TEST(SpefReader, ReducedNets)
{
    const le::SpefFile file = parsed(header + R"(*R_NET a 3
*DRIVER u1:Z
*CELL INV
*C2_R1_C1 2 50 1
*LOADS
*RC u2:A 1.0
*RC u3:A 2.0 *Q 1 0.5 *K 1 0.5
*END
*R_NET b 3
*CONN
*P b O
*I u1:Y O
*DRIVER u1:Y
*C2_R1_C1 4 5 6
*DRIVER u9:Y
*C2_R1_C1 7 8 9
*END
)");
    ASSERT_EQ(file.nets.size(), 2u);
    EXPECT_EQ(file.nets[0].nodes, Names{"u1:Z"});
    ASSERT_EQ(file.nets[0].conns.size(), 1u);
    ASSERT_TRUE(file.nets[0].reduced);
    // SPEF's C2 is the capacitance at the driver.
    EXPECT_DOUBLE_EQ(file.nets[0].reduced->near, 2e-15);
    EXPECT_DOUBLE_EQ(file.nets[0].reduced->r, 50);
    EXPECT_DOUBLE_EQ(file.nets[0].reduced->far, 1e-15);
    // *CONN wins over *DRIVER, and the first driver's model is kept.
    EXPECT_EQ(file.nets[1].nodes, (Names{"b", "u1:Y"}));
    EXPECT_TRUE(file.nets[1].conns[0].port);
    EXPECT_DOUBLE_EQ(file.nets[1].reduced->r, 5);
}

TEST(SpefReader, AReducedNetsDriverMayBeAPortOrANodeOfItsOwn)
{
    const le::SpefFile file = parsed(header + "*R_NET in 1\n*DRIVER in\n*C2_R1_C1 1 2 3\n*END\n"
                                              "*R_NET a 1\n*DRIVER a:1\n*C2_R1_C1 1 2 3\n*END\n");
    ASSERT_EQ(file.nets.size(), 2u);
    ASSERT_EQ(file.nets[0].conns.size(), 1u);
    EXPECT_TRUE(file.nets[0].conns[0].port);
    EXPECT_TRUE(file.nets[1].conns.empty());
    EXPECT_TRUE(file.nets[1].nodes.empty());
}

TEST(SpefReader, OneCharacterMayBeBothDividerAndDelimiter)
{
    const le::SpefFile file = parsed(R"(*SPEF "x"
*DIVIDER /
*DELIMITER /
*NAME_MAP
*1 u1/u2
*D_NET u1/n 1
*CONN
*P in I
*I *1/A I
*I u3\/x/A I
*CAP
1 u1/n/1 1
2 u1/n/1 m/2 1
*RES
1 in u1/n/1 1
*END
)");
    ASSERT_EQ(file.nets.size(), 1u);
    EXPECT_EQ(file.nets[0].name, "u1/n");
    EXPECT_EQ(file.nets[0].nodes, (Names{"in", "u1/u2:A", "u3\\/x:A", "u1/n:1"}));
    EXPECT_EQ(file.nets[0].couplings.at(0).other, "m:2");
}

TEST(SpefReader, ANetMayStartOnTheLastOnesEndLine)
{
    const le::SpefFile file = parsed(header + "*D_NET a 1\n*END *D_NET b 1\n*END\n");
    ASSERT_EQ(file.nets.size(), 2u);
    EXPECT_EQ(file.nets[1].name, "b");
    EXPECT_EQ(file.nets[1].line, 6u);
}

TEST(SpefReader, NamesAreWrittenOneWay)
{
    // The map comes before the characters it is read with.
    const le::SpefFile file = parsed(R"(*SPEF "x"
*NAME_MAP
*1 u_mid.u1
*DIVIDER .
*DELIMITER |
*BUS_DELIMITER < >
*D_NET *1.d<3> 1
*CONN
*I *1|A<0> I
*I a\[1\]|a/b I
*I w\.x|a$c I
*RES
1 *1|A<0> *1.d<3>|7 1
*END
)");
    ASSERT_EQ(file.nets.size(), 1u);
    EXPECT_EQ(file.nets[0].name, "u_mid/u1/d[3]");
    EXPECT_EQ(file.nets[0].nodes, (Names{"u_mid/u1:A[0]", "a[1]:a\\/b", "w\\.x:a\\$c", "u_mid/u1/d[3]:7"}));

    // A bus prefix with no closing character.
    EXPECT_EQ(parsed("*SPEF \"x\"\n*BUS_DELIMITER -\n*D_NET u/d-12 1\n*END\n").nets[0].name, "u/d[12]");
}

TEST(SpefReader, OtherSectionsAreIgnoredAndCounted)
{
    const le::SpefFile file = parsed(header + R"(*DEFINE u1 "block"
*D_PNET p 1
*CONN
*END
/* Not a net:
*D_NET hidden 1
*/
*D_NET a 1
*END
)");
    ASSERT_EQ(file.nets.size(), 1u);
    EXPECT_EQ(file.nets[0].line, 12u);
    EXPECT_EQ(file.ignored_sections, 2u);
}

TEST(SpefReader, ErrorsNameTheirLine)
{
    struct Case
    {
        std::string text;
        int line;
        std::string what;
    };
    for (const Case &c : std::vector<Case>{
             {header + "*D_NET a 1\n*CAP\n1 a:1 b:1 x\n*END\n", 7, "expected a value, found 'x'"},
             {header + "*D_NET a 1\n*RES\n1 a:1 a:2 y\n*END\n", 7, "expected a value, found 'y'"},
             {header + "*D_NET a 1\n*RES\n1 a:1 a:2 -3\n*END\n", 7, "negative value"},
             {header + "*D_NET a 1\n*CAP\n1 b:1 c:1 1\n*END\n", 7, "neither on net a"},
             {header + "*D_NET a 1\n*CAP\n1 a:1 1\n", 8, "expected *END before the next section or the end of the file"},
             {header + "*D_NET a 1\n*CONN\n*I u1:A I *C 1e300 0\n*END\n", 7, "coordinate is out of range"},
             {header + "*D_NET a 1\n*WIRES\n*END\n", 6, "'*WIRES' isn't allowed in *D_NET"},
             {header + "*D_NET a 1\n*CONN\n*I u1:A X\n*END\n", 7, "isn't a direction"},
             {header + "*D_NET a 1\n*END\nextra\n", 7, "'extra' after the net's *END"},
             {header + "*D_NET *7 1\n*END\n", 5, "'*7' isn't in the *NAME_MAP"},
             {header + "*NOT_A_KEYWORD 1\n", 5, "'*NOT_A_KEYWORD' isn't a SPEF header keyword"},
             {header + "/* never closed\n", 5, "a comment isn't closed"},
             {header + "*T_UNIT 1 PARSEC\n", 5, "'PARSEC' isn't a *T_UNIT unit"},
             {header + "*C_UNIT 0 PF\n", 5, "must be positive"},
             {header + "*DIVIDER ab\n", 5, "must be one character, not 'ab'"},
             {"*D_NET a 1\n*END\n", 1, "starts with *SPEF"},
             {"", 1, "starts with *SPEF"},
         })
    {
        const std::string error = error_of(c.text);
        EXPECT_TRUE(error.starts_with(fmt::format("bad.spef:{}: ", c.line))) << c.text << "\n" << error;
        EXPECT_NE(error.find(c.what), std::string::npos) << error;
    }
}

TEST(SpefReader, AParallelParseIsASerialOne)
{
    constexpr int kNets = 2000;
    std::string text = header;
    for (int i = 0; i < kNets; ++i)
        text += fmt::format("*D_NET n{0} 1\n*CONN\n*I u{0}:Z O\n*I u{1}:A I\n*CAP\n1 n{0}:1 {2}\n2 n{0}:1 n{3}:1 0.5\n*RES\n1 u{0}:Z n{0}:1 3\n2 n{0}:1 u{1}:A 7\n*END\n",
                            i, i + 1, i * 0.25, (i + 1) % kNets);
    const auto parse_with = [](const std::string &spef, int threads) {
        oneapi::tbb::task_arena arena(threads);
        return arena.execute([&] { return le::parse_spef(spef, "big.spef"); });
    };
    const auto serial = parse_with(text, 1), parallel = parse_with(text, 4);
    ASSERT_TRUE(serial && parallel);
    ASSERT_EQ(serial->nets.size(), static_cast<size_t>(kNets));
    ASSERT_EQ(parallel->nets.size(), serial->nets.size());
    for (size_t i = 0; i < serial->nets.size(); ++i)
    {
        const le::SpefNet &a = serial->nets[i], &b = parallel->nets[i];
        ASSERT_EQ(a.name, b.name);
        ASSERT_EQ(a.line, b.line);
        ASSERT_EQ(a.nodes, b.nodes);
        ASSERT_EQ(a.capacitors.at(0).farads, b.capacitors.at(0).farads);
        ASSERT_EQ(a.couplings.at(0).other, b.couplings.at(0).other);
        ASSERT_EQ(a.resistors.at(1).b, b.resistors.at(1).b);
    }
    EXPECT_EQ(serial->nets.back().line, 5u + (kNets - 1) * 11u);

    // Of two errors, the first in the file.
    for (const int net : {1500, 700})
        text.replace(text.find(fmt::format("2 n{}:1 u{}:A 7", net, net + 1)), 1, "x");
    const auto bad_serial = parse_with(text, 1), bad_parallel = parse_with(text, 4);
    ASSERT_FALSE(bad_serial || bad_parallel);
    EXPECT_EQ(bad_serial.error(), bad_parallel.error());
    EXPECT_TRUE(bad_serial.error().starts_with(fmt::format("big.spef:{}:", 5 + 700 * 11 + 9))) << bad_serial.error();
}
