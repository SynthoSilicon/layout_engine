// clk drives a buffer, which drives three registers and, through a clock gate
// and a buffer inside `block`, two more.
module block(input ck, input d, output q);
  wire c, m;
  BUF b(.A(ck), .Z(c));
  DFF r0(.D(d), .CK(c), .Q(m));
  DFF r1(.D(m), .CK(c), .Q(q));
endmodule

module top(input clk, input en, input d, output q);
  wire c, gated, n0, n1, n2;
  BUF b(.A(clk), .Z(c));
  GATE g(.CK(c), .EN(en), .Z(gated));
  DFF r0(.D(d), .CK(c), .Q(n0));
  DFF r1(.D(n0), .CK(c), .Q(n1));
  DFF r2(.D(n1), .CK(c), .Q(n2));
  block u(.ck(gated), .d(n2), .q(q));
endmodule
