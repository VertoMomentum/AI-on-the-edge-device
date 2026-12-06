# Parameter `MaxRateType`
Default Value: `AdaptiveChange`

Defines how the **Change Rate** limit is evaluated:

- `AdaptiveChange`: Uses the causal time-aware physical flow envelope (`stepFloor + MaxRateValue * dt`) for immediate readings (up to 15 min) and requires consecutive confirming reads for larger post-gap advances, bounded by `MaxConfirmedJump`.
- `AbsoluteChange`: Uses the raw difference between the last two readings without considering elapsed time.
- `RateChange`: Normalizes the difference by the elapsed time in minutes (`difference / minutes`).

!!! Note
    If you edit the config file manually, you must prefix this parameter with `<NUMBER>` followed by a dot (eg. `main.MaxRateType`). The reason is that this parameter is specific for each `<NUMBER>` (`<NUMBER>` is the name of the number sequence defined in the ROI's).
