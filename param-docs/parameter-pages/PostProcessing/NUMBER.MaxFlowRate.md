# Parameter `MaxFlowRate`
Default Value: `0.05`

Maximum physically plausible continuous flow rate in meter units per minute (for a `m³` water meter, `0.05` corresponds to `3.0 m³/h` or `50 L/min`).

Used by [`PlausibilityCheck`](NUMBER.PlausibilityCheck) to compute the maximum physically possible meter advance over the elapsed time since the last valid reading.

!!! Note
    If you edit the config file manually, you must prefix this parameter with `<NUMBER>` followed by a dot (eg. `main.MaxFlowRate`). The reason is that this parameter is specific for each `<NUMBER>` (`<NUMBER>` is the name of the number sequence defined in the ROI's).
