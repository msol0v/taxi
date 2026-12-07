`timescale 1ns / 1ps
module fpga_core_tb #(
    parameter SIM=1, parameter VENDOR="XILINX", parameter FAMILY="zynquplus",
    parameter CFG_LOW_LATENCY=1, parameter COMBINED_MAC_PCS=1, parameter MAC_DATA_W=32
)(
    input logic clk, rst, s_clk_fifo_tx, s_rst_fifo_tx, m_clk_fifo_rx, m_rst_fifo_rx,
    input logic sfp_mgt_refclk_p,
    input logic [MAC_DATA_W-1:0] s_axis_fifo_tx_tdata,
    input logic [MAC_DATA_W/8-1:0] s_axis_fifo_tx_tkeep,
    input logic s_axis_fifo_tx_tlast, s_axis_fifo_tx_tvalid, s_axis_fifo_tx_tuser,
    output wire s_axis_fifo_tx_tready,
    output wire [MAC_DATA_W-1:0] m_axis_fifo_rx_tdata,
    output wire [MAC_DATA_W/8-1:0] m_axis_fifo_rx_tkeep,
    output wire m_axis_fifo_rx_tlast, m_axis_fifo_rx_tvalid, m_axis_fifo_rx_tuser,
    input logic m_axis_fifo_rx_tready,
    output wire [2:0] sfp_status
);
    taxi_axis_if #(.DATA_W(MAC_DATA_W), .USER_EN(1), .USER_W(1)) tx();
    taxi_axis_if #(.DATA_W(MAC_DATA_W), .USER_EN(1), .USER_W(1)) rx();
    assign tx.tdata=s_axis_fifo_tx_tdata;
    assign tx.tkeep=s_axis_fifo_tx_tkeep;
    assign tx.tstrb=s_axis_fifo_tx_tkeep;
    assign tx.tlast=s_axis_fifo_tx_tlast;
    assign tx.tvalid=s_axis_fifo_tx_tvalid;
    assign tx.tuser=s_axis_fifo_tx_tuser;
    assign tx.tid='0;
    assign tx.tdest='0;
    assign s_axis_fifo_tx_tready=tx.tready;
    assign m_axis_fifo_rx_tdata=rx.tdata;
    assign m_axis_fifo_rx_tkeep=rx.tkeep;
    assign m_axis_fifo_rx_tlast=rx.tlast;
    assign m_axis_fifo_rx_tvalid=rx.tvalid;
    assign m_axis_fifo_rx_tuser=rx.tuser;
    assign rx.tready=m_axis_fifo_rx_tready;
    fpga_core #(.SIM(SIM), .VENDOR(VENDOR), .FAMILY(FAMILY),
        .CFG_LOW_LATENCY(CFG_LOW_LATENCY), .COMBINED_MAC_PCS(COMBINED_MAC_PCS),
        .MAC_DATA_W(MAC_DATA_W)) core_inst (
        .clk(clk), .rst(rst), .led(), .sfp_led(), .sfp_status(sfp_status),
        .sfp_rx_p(1'b0), .sfp_rx_n(1'b1), .sfp_tx_p(), .sfp_tx_n(),
        .sfp_mgt_refclk_p(sfp_mgt_refclk_p), .sfp_mgt_refclk_n(~sfp_mgt_refclk_p),
        .sfp_tx_disable(), .sfp_tx_fault(1'b0), .sfp_rx_los(1'b0), .sfp_mod_abs(1'b0),
        .sfp_i2c_scl_i(1'b1), .sfp_i2c_scl_o(), .sfp_i2c_scl_t(),
        .sfp_i2c_sda_i(1'b1), .sfp_i2c_sda_o(), .sfp_i2c_sda_t(),
        .s_clk_fifo_tx(s_clk_fifo_tx), .s_rst_fifo_tx(s_rst_fifo_tx), .s_axis_fifo_tx(tx),
        .m_clk_fifo_rx(m_clk_fifo_rx), .m_rst_fifo_rx(m_rst_fifo_rx), .m_axis_fifo_rx(rx)
    );
endmodule
