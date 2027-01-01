// ============================================================================
// JES-68K: keyboard and mouse for the Mac
//
// The RP2350B sends events of one word each, numbered as Linux does it (see jes68k_video_input.v):
// {type[3:0], code[11:0], value[15:0]}, type 1 = key or button, 2 = movement. This turns them into what
// jes68k_mac_adb.v sends over the desktop bus: the key's number on Apple's extended keyboard, bit 7 = released.
//
// Alt is Option, the Windows key is Command, and the three keys above Insert are F13 to F15. The left and the
// right Shift are one key for the Mac, as are Control, Option and Command. Apple's Caps Lock locks: it stays
// down until it is pressed again.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mac_keys (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        evt_valid,
    input  wire [31:0] evt_data,
    output reg         key_valid,
    output reg  [7:0]  key,
    output reg         move_valid,
    output reg  [15:0] move_x,
    output reg  [15:0] move_y,
    output reg         button_valid,
    output reg         button
);
    wire [3:0]  kind  = evt_data[31:28];
    wire [11:0] code  = evt_data[27:16];
    wire [15:0] value = evt_data[15:0];
    localparam [11:0] CAPS_LOCK = 12'd58, BUTTON = 12'd272;
    reg locked;

    reg [7:0] apple;                                // bit 7: no such key
    always @(*) case (code)
        12'd30: apple = 8'h00; 12'd31: apple = 8'h01; 12'd32: apple = 8'h02; 12'd33: apple = 8'h03; 12'd35: apple = 8'h04; 12'd34: apple = 8'h05;     // A S D F H G
        12'd44: apple = 8'h06; 12'd45: apple = 8'h07; 12'd46: apple = 8'h08; 12'd47: apple = 8'h09; 12'd86: apple = 8'h0A; 12'd48: apple = 8'h0B;     // Z X C V < B
        12'd16: apple = 8'h0C; 12'd17: apple = 8'h0D; 12'd18: apple = 8'h0E; 12'd19: apple = 8'h0F; 12'd21: apple = 8'h10; 12'd20: apple = 8'h11;     // Q W E R Y T
        12'd2:  apple = 8'h12; 12'd3:  apple = 8'h13; 12'd4:  apple = 8'h14; 12'd5:  apple = 8'h15; 12'd7:  apple = 8'h16; 12'd6:  apple = 8'h17;     // 1 2 3 4 6 5
        12'd13: apple = 8'h18; 12'd10: apple = 8'h19; 12'd8:  apple = 8'h1A; 12'd12: apple = 8'h1B; 12'd9:  apple = 8'h1C; 12'd11: apple = 8'h1D;     // = 9 7 - 8 0
        12'd27: apple = 8'h1E; 12'd24: apple = 8'h1F; 12'd22: apple = 8'h20; 12'd26: apple = 8'h21; 12'd23: apple = 8'h22; 12'd25: apple = 8'h23;     // ] O U [ I P
        12'd28: apple = 8'h24; 12'd38: apple = 8'h25; 12'd36: apple = 8'h26; 12'd40: apple = 8'h27; 12'd37: apple = 8'h28; 12'd39: apple = 8'h29;     // Return L J ' K ;
        12'd43: apple = 8'h2A; 12'd51: apple = 8'h2B; 12'd53: apple = 8'h2C; 12'd49: apple = 8'h2D; 12'd50: apple = 8'h2E; 12'd52: apple = 8'h2F;     // \ , / N M .
        12'd15: apple = 8'h30; 12'd57: apple = 8'h31; 12'd41: apple = 8'h32; 12'd14: apple = 8'h33; 12'd1:  apple = 8'h35;                             // Tab Space ` Backspace Escape
        12'd29, 12'd97: apple = 8'h36; 12'd125, 12'd126: apple = 8'h37; 12'd42, 12'd54: apple = 8'h38; 12'd56, 12'd100: apple = 8'h3A;                 // Control Command Shift Option
        CAPS_LOCK: apple = 8'h39;
        12'd105: apple = 8'h3B; 12'd106: apple = 8'h3C; 12'd108: apple = 8'h3D; 12'd103: apple = 8'h3E;                                                // left right down up
        12'd83: apple = 8'h41; 12'd55: apple = 8'h43; 12'd78: apple = 8'h45; 12'd69: apple = 8'h47; 12'd98: apple = 8'h4B; 12'd96: apple = 8'h4C;     // keypad: . * + Clear / Enter
        12'd74: apple = 8'h4E; 12'd117: apple = 8'h51; 12'd82: apple = 8'h52; 12'd79: apple = 8'h53; 12'd80: apple = 8'h54; 12'd81: apple = 8'h55;    // - = 0 1 2 3
        12'd75: apple = 8'h56; 12'd76: apple = 8'h57; 12'd77: apple = 8'h58; 12'd71: apple = 8'h59; 12'd72: apple = 8'h5B; 12'd73: apple = 8'h5C;     // 4 5 6 7 8 9
        12'd59: apple = 8'h7A; 12'd60: apple = 8'h78; 12'd61: apple = 8'h63; 12'd62: apple = 8'h76; 12'd63: apple = 8'h60; 12'd64: apple = 8'h61;     // F1 to F6
        12'd65: apple = 8'h62; 12'd66: apple = 8'h64; 12'd67: apple = 8'h65; 12'd68: apple = 8'h6D; 12'd87: apple = 8'h67; 12'd88: apple = 8'h6F;     // F7 to F12
        12'd99: apple = 8'h69; 12'd70: apple = 8'h6B; 12'd119: apple = 8'h71;                                                                          // F13 to F15
        12'd110: apple = 8'h72; 12'd102: apple = 8'h73; 12'd104: apple = 8'h74; 12'd111: apple = 8'h75; 12'd107: apple = 8'h77; 12'd109: apple = 8'h79; // Help Home PgUp Del End PgDn
        default: apple = 8'h80;
    endcase

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin key_valid <= 1'b0; key <= 8'd0; move_valid <= 1'b0; move_x <= 16'd0; move_y <= 16'd0; button_valid <= 1'b0; button <= 1'b0; locked <= 1'b0; end
        else begin
            key_valid <= 1'b0; move_valid <= 1'b0; button_valid <= 1'b0;
            if (evt_valid && kind == 4'd1 && value[15:1] == 15'd0) begin        // 2 would be a repetition: the Mac repeats keys itself
                if (code == BUTTON) begin button_valid <= 1'b1; button <= value[0]; end
                else if (code == CAPS_LOCK) begin if (value[0]) begin key_valid <= 1'b1; key <= {locked, apple[6:0]}; locked <= !locked; end end
                else if (!apple[7]) begin key_valid <= 1'b1; key <= {!value[0], apple[6:0]}; end
            end
            if (evt_valid && kind == 4'd2 && code[11:1] == 11'd0) begin
                move_valid <= 1'b1;
                move_x <= code[0] ? 16'd0 : value;
                move_y <= code[0] ? value : 16'd0;
            end
        end
endmodule
