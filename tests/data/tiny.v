// in -> BUF -> DFF.D ; DFF.Q -> sub(INV) -> out
module sub (a, y);
  input a;
  output y;
  INV u_inv (.A(a), .Y(y));
endmodule

module tiny (clk, in, out);
  input clk, in;
  output out;
  wire n1, \q$reg ;
  BUF u1 (.A(in), .Y(n1));
  DFF \r1[0]  (.CLK(clk), .D(n1), .Q(\q$reg ));
  sub u_sub (.a(\q$reg ), .y(out));
endmodule
