# Parameter `MaxConfirmedJump`
Default Value: `3.0`

!!! Warning
    This is an **Expert Parameter**! Only change it if you understand what it does!

Hard upper bound (in meter units, e.g. `m³`) on the cumulative jump that [`PlausibilityCheck`](NUMBER.PlausibilityCheck) may accept automatically even after a long offline gap. Jumps exceeding this threshold require updating the `PreValue` manually so that multi-decade misreads after a reboot can never corrupt cumulative statistics.

!!! Note
    If you edit the config file manually, you must prefix this parameter with `<NUMBER>` followed by a dot (eg. `main.MaxConfirmedJump`). The reason is that this parameter is specific for each `<NUMBER>` (`<NUMBER>` is the name of the number sequence defined in the ROI's).
