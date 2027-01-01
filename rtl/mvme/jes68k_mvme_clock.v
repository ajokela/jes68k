// ============================================================================
// JES-68K: the clock in the MVME147's MK48T02, the last eight bytes of its NVRAM
//
//   0: bit 7 = setting, bit 6 = reading: the other bytes stand still meanwhile
//   1 to 7: seconds, minutes, hours, day of the week, day, month, year (BCD)
//
// What has been written while bit 7 was set becomes the time when that bit is cleared.
// It has no battery of its own: the start-up program sets it to the date that the boot menu has taken from the clock chip.
// ============================================================================
`timescale 1ns/1ps

module jes68k_mvme_clock #(parameter [25:0] SECOND = 26'd50000000) (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        cs,
    input  wire        we,
    input  wire        addr,                 // number of the long word
    input  wire [3:0]  be,
    input  wire [31:0] wdata,
    output wire [31:0] rdata
);
    reg  [7:0]  ctl;
    reg  [55:0] now, seen;                   // {seconds, minutes, hours, weekday, day, month, year}
    reg  [25:0] part;
    assign rdata = addr ? seen[31:0] : {ctl, seen[55:32]};

    function [7:0] up(input [7:0] v);        // BCD
        up = v[3:0] == 4'd9 ? {v[7:4] + 4'd1, 4'd0} : v + 8'd1;
    endfunction
    wire        leap  = now[1:0] == {now[4], 1'b0};                  // years 2000 to 2099
    wire [7:0]  days  = now[15:8] == 8'h02 ? (leap ? 8'h29 : 8'h28)
                      : now[15:8] == 8'h04 || now[15:8] == 8'h06 || now[15:8] == 8'h09 || now[15:8] == 8'h11 ? 8'h30 : 8'h31;
    wire        minute = now[55:48] == 8'h59, hour = minute && now[47:40] == 8'h59, day = hour && now[39:32] == 8'h23,
                month  = day && now[23:16] == days, year = month && now[15:8] == 8'h12;
    wire        setting_ends = cs && we && !addr && be[3] && ctl[7] && !wdata[31];

    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            ctl <= 8'd0; part <= 26'd0; now <= 56'h00_00_00_05_01_01_26; seen <= 56'h00_00_00_05_01_01_26;
        end else begin
            part <= part + 26'd1;
            if (part == SECOND - 26'd1) begin
                part <= 26'd0;
                now[55:48] <= minute ? 8'h00 : up(now[55:48]);
                if (minute) now[47:40] <= hour ? 8'h00 : up(now[47:40]);
                if (hour)   now[39:32] <= day ? 8'h00 : up(now[39:32]);
                if (day) begin
                    now[31:24] <= now[31:24] == 8'h07 ? 8'h01 : up(now[31:24]);
                    now[23:16] <= month ? 8'h01 : up(now[23:16]);
                end
                if (month)  now[15:8] <= year ? 8'h01 : up(now[15:8]);
                if (year)   now[7:0]  <= now[7:0] == 8'h99 ? 8'h00 : up(now[7:0]);
            end
            if (setting_ends) begin now <= seen; part <= 26'd0; end
            else if (ctl[7:6] == 2'b00) seen <= now;
            if (cs && we && !addr) begin
                if (be[3]) ctl <= wdata[31:24];
                if (be[2]) seen[55:48] <= wdata[23:16];
                if (be[1]) seen[47:40] <= wdata[15:8];
                if (be[0]) seen[39:32] <= wdata[7:0];
            end
            if (cs && we && addr) begin
                if (be[3]) seen[31:24] <= wdata[31:24];
                if (be[2]) seen[23:16] <= wdata[23:16];
                if (be[1]) seen[15:8]  <= wdata[15:8];
                if (be[0]) seen[7:0]   <= wdata[7:0];
            end
        end
endmodule
