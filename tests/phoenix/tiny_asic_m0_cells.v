// Redistributable functional standard-cell Verilog models matching tiny_asic_m0.lib
// License: ISC (same as Yosys) — BAS-08 & VAL-05 non-vacuous formal equivalence models.

module TIELO (output Y);
  assign Y = 1'b0;
endmodule

module TIEHI (output Y);
  assign Y = 1'b1;
endmodule

module INVX1 (input A, output Y);
  assign Y = ~A;
endmodule

module BUFX1 (input A, output Y);
  assign Y = A;
endmodule

module BUFX2 (input A, output Y);
  assign Y = A;
endmodule

module NAND2X1 (input A, input B, output Y);
  assign Y = ~(A & B);
endmodule

module NOR2X1 (input A, input B, output Y);
  assign Y = ~(A | B);
endmodule

module AND2X1 (input A, input B, output Y);
  assign Y = A & B;
endmodule

module OR2X1 (input A, input B, output Y);
  assign Y = A | B;
endmodule

module XOR2X1 (input A, input B, output Y);
  assign Y = A ^ B;
endmodule

module XNOR2X1 (input A, input B, output Y);
  assign Y = ~(A ^ B);
endmodule

module AOI21X1 (input A0, input A1, input B0, output Y);
  assign Y = ~((A0 & A1) | B0);
endmodule

module OAI21X1 (input A0, input A1, input B0, output Y);
  assign Y = ~((A0 | A1) & B0);
endmodule

module MUX2X1 (input A, input B, input S, output Y);
  assign Y = S ? B : A;
endmodule

module DFFQX1 (input CK, input D, output reg Q);
  always @(posedge CK) Q <= D;
endmodule

module DFFRQX1 (input CK, input D, input RN, output reg Q);
  always @(posedge CK or negedge RN) begin
    if (!RN) Q <= 1'b0;
    else     Q <= D;
  end
endmodule

module DFFSQX1 (input CK, input D, input SN, output reg Q);
  always @(posedge CK or negedge SN) begin
    if (!SN) Q <= 1'b1;
    else     Q <= D;
  end
endmodule
