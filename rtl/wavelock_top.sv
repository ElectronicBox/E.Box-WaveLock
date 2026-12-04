module wavelock_top #(
    parameter integer NUM_CH = 8,
    parameter integer TUNE_W = 12,
    parameter integer TELEM_W = 12,
    parameter integer LOCK_WINDOW = 2,
    parameter integer MAX_STEP = 2,
    parameter integer INITIAL_TRIM = (1 << TUNE_W) / 8,
    parameter integer TILE_SIZE = 4,
    parameter integer TILE_BUDGET = TILE_SIZE * ((1 << TUNE_W) / 2),
    parameter integer GLOBAL_BUDGET = NUM_CH * ((1 << TUNE_W) / 2)
) (
    input  logic clk,
    input  logic rst_n,
    input  logic telemetry_valid,
    output logic telemetry_ready,
    input  logic [NUM_CH*TELEM_W-1:0] telemetry_error,
    input  logic [NUM_CH-1:0] telemetry_saturated,
    input  logic [NUM_CH-1:0] channel_active,
    output logic tune_valid,
    input  logic tune_ready,
    output logic [NUM_CH*TUNE_W-1:0] heater_trim,
    output logic [NUM_CH-1:0] locked,
    output logic [NUM_CH-1:0] reallocate_request
);
  logic [NUM_CH*TUNE_W-1:0] trim_state;
  logic [NUM_CH*TUNE_W-1:0] candidate_trim;
  logic [NUM_CH*(TUNE_W+1)-1:0] requested_delta;
  logic [NUM_CH-1:0] tracker_locked;
  logic [NUM_CH-1:0] tracker_reallocate;
  logic [NUM_CH-1:0] candidate_reallocate;
  logic [NUM_CH*TUNE_W-1:0] response_trim;
  logic [NUM_CH-1:0] response_locked;
  logic [NUM_CH-1:0] response_reallocate;
  assign telemetry_ready = !tune_valid || tune_ready;

  genvar channel;
  generate
    for (channel = 0; channel < NUM_CH; channel = channel + 1) begin : g_tracker
      channel_tracker #(
          .TELEM_W(TELEM_W),
          .TUNE_W(TUNE_W),
          .LOCK_WINDOW(LOCK_WINDOW)
      ) tracker (
          .telemetry_error(
              $signed(telemetry_error[channel*TELEM_W +: TELEM_W])),
          .telemetry_saturated(telemetry_saturated[channel]),
          .channel_active(channel_active[channel]),
          .trim_delta(requested_delta[channel*(TUNE_W+1) +: (TUNE_W+1)]),
          .locked(tracker_locked[channel]),
          .reallocate_request(tracker_reallocate[channel])
      );
    end
  endgenerate

  thermal_arbiter #(
      .NUM_CH(NUM_CH),
      .TUNE_W(TUNE_W),
      .MAX_STEP(MAX_STEP),
      .TILE_SIZE(TILE_SIZE),
      .TILE_BUDGET(TILE_BUDGET),
      .GLOBAL_BUDGET(GLOBAL_BUDGET)
  ) arbiter (
      .current_trim(trim_state),
      .requested_delta(requested_delta),
      .tracker_reallocate(tracker_reallocate),
      .next_trim(candidate_trim),
      .reallocate_request(candidate_reallocate)
  );

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      trim_state <= {NUM_CH{INITIAL_TRIM[TUNE_W-1:0]}};
      response_trim <= {NUM_CH{INITIAL_TRIM[TUNE_W-1:0]}};
      response_locked <= '0;
      response_reallocate <= '0;
      tune_valid <= 1'b0;
    end else begin
      if (telemetry_valid && telemetry_ready) begin
        trim_state <= candidate_trim;
        response_trim <= candidate_trim;
        response_locked <= tracker_locked;
        response_reallocate <= candidate_reallocate;
        tune_valid <= 1'b1;
      end else if (tune_valid && tune_ready) begin
        tune_valid <= 1'b0;
      end
    end
  end

  assign heater_trim = response_trim;
  assign locked = response_locked;
  assign reallocate_request = response_reallocate;

`ifdef ASSERT_ON
  logic previous_stall;
  logic [NUM_CH*TUNE_W-1:0] previous_trim;
  logic [NUM_CH-1:0] previous_locked;
  logic [NUM_CH-1:0] previous_reallocate;
  integer assert_channel;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      previous_stall <= 1'b0;
      previous_trim <= '0;
      previous_locked <= '0;
      previous_reallocate <= '0;
    end else begin
      if (previous_stall) begin
        assert (tune_valid);
        assert (heater_trim == previous_trim);
        assert (locked == previous_locked);
        assert (reallocate_request == previous_reallocate);
      end
      previous_stall <= tune_valid && !tune_ready;
      previous_trim <= heater_trim;
      previous_locked <= locked;
      previous_reallocate <= reallocate_request;
      if (telemetry_valid && telemetry_ready) begin
        for (assert_channel = 0; assert_channel < NUM_CH;
             assert_channel = assert_channel + 1) begin
          if (candidate_trim[assert_channel*TUNE_W +: TUNE_W] >=
              trim_state[assert_channel*TUNE_W +: TUNE_W])
            assert ((candidate_trim[assert_channel*TUNE_W +: TUNE_W] -
                     trim_state[assert_channel*TUNE_W +: TUNE_W]) <=
                    (TUNE_W)'(MAX_STEP));
          else
            assert ((trim_state[assert_channel*TUNE_W +: TUNE_W] -
                     candidate_trim[assert_channel*TUNE_W +: TUNE_W]) <=
                    (TUNE_W)'(MAX_STEP));
          if (telemetry_saturated[assert_channel])
            assert (candidate_reallocate[assert_channel]);
        end
      end
    end
  end
`endif
endmodule
