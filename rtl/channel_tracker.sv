module channel_tracker #(
    parameter integer TELEM_W = 12,
    parameter integer TUNE_W = 12,
    parameter integer LOCK_WINDOW = 2
) (
    input  logic signed [TELEM_W-1:0] telemetry_error,
    input  logic telemetry_saturated,
    input  logic channel_active,
    output logic signed [TUNE_W:0] trim_delta,
    output logic locked,
    output logic reallocate_request
);
  logic [TELEM_W:0] error_magnitude;

  always_comb begin
    if (telemetry_error < 0)
      error_magnitude = -$signed({telemetry_error[TELEM_W-1],
                                  telemetry_error});
    else
      error_magnitude = {1'b0, telemetry_error};

    trim_delta = '0;
    locked = 1'b0;
    reallocate_request = 1'b0;

    if (channel_active) begin
      locked = error_magnitude <= (TELEM_W+1)'(LOCK_WINDOW);
      reallocate_request = telemetry_saturated;
      if (!telemetry_saturated && !locked) begin
        if (telemetry_error > 0)
          trim_delta = -1;
        else
          trim_delta = 1;
      end
    end
  end
endmodule
