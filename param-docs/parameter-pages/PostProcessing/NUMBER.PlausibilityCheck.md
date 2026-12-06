# Parameter `PlausibilityCheck`
Default Value: `true`

Enables the causal physical flow-envelope and multi-read confirmation filter to prevent unplausible multi-unit meter spikes (e.g. CNN digit misreads of `+1`, `+10`, `+100` or `+1000 m³`).

Normal consumption within the instantaneous flow envelope is accepted immediately. Larger jumps are only accepted if they occurred across a genuine offline/blind time gap whose duration physically permits the volume at [`MaxFlowRate`](NUMBER.MaxFlowRate) (up to [`MaxConfirmedJump`](NUMBER.MaxConfirmedJump)) AND are confirmed by [`ConfirmationsRequired`](NUMBER.ConfirmationsRequired) consecutive consistent readings. Static misreads during normal intervals are permanently rejected even if they repeat across many cycles.

!!! Note
    If you edit the config file manually, you must prefix this parameter with `<NUMBER>` followed by a dot (eg. `main.PlausibilityCheck`). The reason is that this parameter is specific for each `<NUMBER>` (`<NUMBER>` is the name of the number sequence defined in the ROI's).
