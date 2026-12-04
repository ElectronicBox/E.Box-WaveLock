module thermal_arbiter #(
    parameter integer NUM_CH = 8,
    parameter integer TUNE_W = 12,
    parameter integer MAX_STEP = 2,
    parameter integer TILE_SIZE = 4,
    parameter integer TILE_BUDGET = TILE_SIZE * ((1 << TUNE_W) / 2),
    parameter integer GLOBAL_BUDGET = NUM_CH * ((1 << TUNE_W) / 2)
) (
    input  logic [NUM_CH*TUNE_W-1:0] current_trim,
    input  logic [NUM_CH*(TUNE_W+1)-1:0] requested_delta,
    input  logic [NUM_CH-1:0] tracker_reallocate,
    output logic [NUM_CH*TUNE_W-1:0] next_trim,
    output logic [NUM_CH-1:0] reallocate_request
);
  integer channel;
  integer tile_index;
  integer tile_start;
  integer tile_power;
  integer total_power;
  integer old_value;
  integer delta_value;
  integer proposed_value;
  integer proposed_total;

  always_comb begin
    next_trim = current_trim;
    reallocate_request = tracker_reallocate;
    total_power = 0;
    for (channel = 0; channel < NUM_CH; channel = channel + 1) begin
      old_value = int'(current_trim[channel*TUNE_W +: TUNE_W]);
      total_power = total_power + old_value;
    end

    for (channel = 0; channel < NUM_CH; channel = channel + 1) begin
      old_value = int'(current_trim[channel*TUNE_W +: TUNE_W]);
      delta_value =
          int'($signed(requested_delta[channel*(TUNE_W+1) +: (TUNE_W+1)]));
      if (delta_value > MAX_STEP)
        delta_value = MAX_STEP;
      else if (delta_value < -MAX_STEP)
        delta_value = -MAX_STEP;

      proposed_value = old_value + delta_value;
      if (proposed_value < 0)
        proposed_value = 0;
      else if (proposed_value > ((1 << TUNE_W) - 1))
        proposed_value = (1 << TUNE_W) - 1;

      proposed_total = total_power - old_value + proposed_value;
      tile_start = (channel / TILE_SIZE) * TILE_SIZE;
      tile_power = 0;
      for (tile_index = 0; tile_index < NUM_CH; tile_index = tile_index + 1) begin
        if ((tile_index >= tile_start) &&
            (tile_index < tile_start + TILE_SIZE)) begin
          if (tile_index == channel)
            tile_power = tile_power + proposed_value;
          else
            tile_power = tile_power +
                         int'(next_trim[tile_index*TUNE_W +: TUNE_W]);
        end
      end

      if (!tracker_reallocate[channel] &&
          proposed_total <= GLOBAL_BUDGET &&
          tile_power <= TILE_BUDGET) begin
        next_trim[channel*TUNE_W +: TUNE_W] =
            proposed_value[TUNE_W-1:0];
        total_power = proposed_total;
      end else if (delta_value != 0) begin
        reallocate_request[channel] = 1'b1;
      end
    end
  end
endmodule
