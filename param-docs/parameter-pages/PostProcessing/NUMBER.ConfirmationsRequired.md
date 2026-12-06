# Parameter `ConfirmationsRequired`
Default Value: `3`

!!! Warning
    This is an **Expert Parameter**! Only change it if you understand what it does!

Number of consecutive consistent readings required before [`PlausibilityCheck`](NUMBER.PlausibilityCheck) accepts a post-gap meter advance that exceeds the single-step instantaneous flow envelope.

!!! Note
    If you edit the config file manually, you must prefix this parameter with `<NUMBER>` followed by a dot (eg. `main.ConfirmationsRequired`). The reason is that this parameter is specific for each `<NUMBER>` (`<NUMBER>` is the name of the number sequence defined in the ROI's).
